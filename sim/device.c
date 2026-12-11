#define _POSIX_C_SOURCE 200809L
#include "litewebrtc_p2p.h"
#include "litewebrtc_rtp.h"
#include "media_h264.h"
#include "media_h265.h"
#include "media_opus.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define LINE_CAP (LITEWEBRTC_P2P_MAX_SDP * 2 + 128)
typedef struct { uint64_t bytes, packets, frames; } counter;
typedef struct { uint32_t ssrc; uint16_t last; int seen; unsigned gaps; } sequence;
typedef struct {
    litewebrtc_p2p_peer *peer;
    litewebrtc_p2p_media_info media;
    litewebrtc_rtp_sender video, audio;
    litewebrtc_rtp_receiver *video_input, *audio_input;
    counter rx_video, rx_audio, tx_video, tx_audio;
    sequence video_sequence, audio_sequence;
    uint32_t video_ts, audio_ts;
    uint32_t video_packets, audio_packets, video_octets, audio_octets;
    uint64_t video_clock_ms, audio_clock_ms;
    uint64_t next_video, next_audio, next_report;
    uint8_t retry[LITEWEBRTC_P2P_MAX_PACKET];
    size_t retry_size;
    int retry_video;
    unsigned tone, rtcp, video_index;
    int video_on, audio_on, ready, done, failed;
    const char *id;
} sim;

static volatile sig_atomic_t interrupted;
static void interrupt(int sig) { (void)sig; interrupted = 1; }
static uint64_t millis(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

static void hex_event(const char *name, unsigned id, const void *data, size_t n)
{
    const uint8_t *bytes = data;
    printf("%s %u ", name, id);
    for (size_t i = 0; i < n; ++i) printf("%02x", bytes[i]);
    putchar('\n');
}

static void channel(litewebrtc_p2p_peer *p, uint16_t id, const char *label, void *u)
{ (void)p; (void)u; hex_event("CHANNEL", id, label, strlen(label)); }
static void message(litewebrtc_p2p_peer *p, uint16_t id, int text, const void *data, size_t n, void *u)
{ (void)p; (void)u; if (text && n <= 4096) hex_event("TEXT", id, data, n); }
static void state(litewebrtc_p2p_peer *p, litewebrtc_p2p_state value, int rc, void *u)
{
    sim *s = u;
    printf("STATE %d %d\n", value, rc);
    if (value == LITEWEBRTC_P2P_FAILED) {
        litewebrtc_p2p_stats stats;
        if (!litewebrtc_p2p_get_stats(p, &stats)) fprintf(stderr, "DTLS error=%d auth_failures=%" PRIu64 "\n", stats.dtls_error, stats.auth_failures);
        s->failed = s->done = 1;
    } else if (value == LITEWEBRTC_P2P_CLOSED) s->done = 1;
    else if (value == LITEWEBRTC_P2P_CONNECTED) {
        if (litewebrtc_p2p_get_media_info(p, &s->media)) { s->failed = s->done = 1; return; }
        s->video.payload_type = s->media.video_payload_type;
        s->audio.payload_type = s->media.audio_payload_type;
        s->ready = 1;
        s->next_audio = s->next_video = millis();
        s->next_report = millis() + 1000;
        fprintf(stderr, "connected: video dir=%u tx_pt=%u rx_pt=%u audio dir=%u pt=%u\n",
                s->media.video_direction, s->video.payload_type, s->media.video_receive_payload_type,
                s->media.audio_direction, s->audio.payload_type);
    }
}

static void counted(const void *data, size_t n, uint32_t timestamp, void *u)
{ (void)data; (void)n; (void)timestamp; ((counter *)u)->frames++; }

static void count_sequence(sequence *s, const uint8_t *packet)
{
    uint32_t ssrc = (uint32_t)packet[8] << 24 | (uint32_t)packet[9] << 16 |
                    (uint32_t)packet[10] << 8 | packet[11];
    uint16_t id = (uint16_t)((unsigned)packet[2] << 8 | packet[3]);
    if (s->seen && s->ssrc == ssrc) {
        unsigned jump = (uint16_t)(id - s->last);
        if (!jump || jump >= 32768) return;
        s->gaps += jump - 1;
    }
    s->last = id; s->ssrc = ssrc; s->seen = 1;
}

static void packet(litewebrtc_p2p_peer *p, int rtcp, const void *data, size_t n, void *u)
{
    (void)p;
    sim *s = u;
    const uint8_t *b = data;
    if (rtcp) { s->rtcp++; return; }
    if (n < 12) return;
    uint8_t pt = b[1] & 127;
    if ((s->media.video_direction & LITEWEBRTC_P2P_RECEIVE) && pt == s->media.video_receive_payload_type) {
        s->rx_video.bytes += n; s->rx_video.packets++;
        count_sequence(&s->video_sequence, b);
        if (s->video_input) (void)litewebrtc_rtp_push(s->video_input, data, n);
    } else if ((s->media.audio_direction & LITEWEBRTC_P2P_RECEIVE) && pt == s->media.audio_payload_type) {
        s->rx_audio.bytes += n; s->rx_audio.packets++;
        count_sequence(&s->audio_sequence, b);
        if (s->audio_input) (void)litewebrtc_rtp_push(s->audio_input, data, n);
    }
}

typedef struct { sim *s; counter *count; } output;
static void sent_packet(sim *s, counter *count, size_t n)
{
    count->bytes += n; count->packets++;
    int video = count == &s->tx_video;
    if (video) { s->video_packets++; s->video_octets += (uint32_t)n - 12; }
    else { s->audio_packets++; s->audio_octets += (uint32_t)n - 12; }
}
static int emit(const void *p, size_t n, void *u)
{
    output *out = u;
    sim *s = out->s;
    int rc = litewebrtc_p2p_send_packet(s->peer, 0, p, n);
    if (rc == LITEWEBRTC_P2P_AGAIN) {
        memcpy(s->retry, p, n); s->retry_size = n;
        s->retry_video = out->count == &s->tx_video;
    } else if (!rc) {
        sent_packet(s, out->count, n);
    }
    return rc;
}

static void report_sender(sim *s, int video, uint64_t now)
{
    uint32_t packets = video ? s->video_packets : s->audio_packets;
    if (!packets || s->retry_size || s->failed || s->done) return;
    struct timespec wall;
    clock_gettime(CLOCK_REALTIME, &wall);
    uint32_t ntp_seconds = (uint32_t)((uint64_t)wall.tv_sec + 2208988800u);
    uint32_t ntp_fraction = (uint32_t)(((uint64_t)wall.tv_nsec << 32) / 1000000000u);
    uint64_t clock = video ? s->video_clock_ms : s->audio_clock_ms;
    uint32_t ts = video ? s->video_ts - 9000 : s->audio_ts - 960;
    ts += (uint32_t)((now - clock) * (video ? 90 : 48));
    uint8_t report[64];
    uint32_t ssrc = video ? s->video.ssrc : s->audio.ssrc;
    int n = litewebrtc_rtcp_sr(report, sizeof(report), ssrc, ntp_seconds, ntp_fraction,
        ts, packets, video ? s->video_octets : s->audio_octets);
    /* Compound SDES CNAME uses the same cname for audio and video clocks. */
    const char name[] = "litewebrtc";
    report[n] = 0x81; report[n+1] = 202; report[n+2] = 0; report[n+3] = 5;
    report[n+4] = (uint8_t)(ssrc >> 24); report[n+5] = (uint8_t)(ssrc >> 16);
    report[n+6] = (uint8_t)(ssrc >> 8); report[n+7] = (uint8_t)ssrc;
    report[n+8] = 1; report[n+9] = 10; memcpy(report + n + 10, name, 10);
    memset(report + n + 20, 0, 4);
    int rc = litewebrtc_p2p_send_packet(s->peer, 1, report, (size_t)n + 24);
    /* RTCP backpressure is fatal for this harness, rather than leaving an
     * un-retryable pending SRTP packet that blocks future audio/video sends. */
    if (rc) { fprintf(stderr, "RTCP send: %s\n", litewebrtc_p2p_strerror(rc)); s->failed = s->done = 1; }
}

static void tick(sim *s, uint64_t now)
{
    if (!s->ready) return;
    if (now >= s->next_report) {
        printf("STATS video_rx_bytes=%" PRIu64 " video_rx_packets=%" PRIu64 " video_rx_frames=%" PRIu64
               " audio_rx_bytes=%" PRIu64 " audio_rx_packets=%" PRIu64 " audio_rx_frames=%" PRIu64
               " video_tx_bytes=%" PRIu64 " audio_tx_bytes=%" PRIu64 " rtcp_rx=%u video_seq_gaps=%u audio_seq_gaps=%u\n",
               s->rx_video.bytes, s->rx_video.packets, s->rx_video.frames, s->rx_audio.bytes,
               s->rx_audio.packets, s->rx_audio.frames, s->tx_video.bytes, s->tx_audio.bytes, s->rtcp,
               s->video_sequence.gaps, s->audio_sequence.gaps);
        s->rx_video = s->rx_audio = s->tx_video = s->tx_audio = (counter){0};
        s->rtcp = 0;
        s->video_sequence.gaps = s->audio_sequence.gaps = 0;
        s->next_report = now + 1000;
        report_sender(s, 1, now);
        report_sender(s, 0, now);
        if (s->done) return;
    }
    if (s->retry_size) {
        int rc = litewebrtc_p2p_send_packet(s->peer, 0, s->retry, s->retry_size);
        if (rc == LITEWEBRTC_P2P_AGAIN) return;
        if (rc) { s->failed = s->done = 1; return; }
        sent_packet(s, s->retry_video ? &s->tx_video : &s->tx_audio, s->retry_size);
        s->retry_size = 0;
    }
    if (s->video_on && (s->media.video_direction & LITEWEBRTC_P2P_SEND) && now >= s->next_video) {
        s->next_video = now + 100;
        unsigned index = s->video_index++ % (sizeof(sim_h265_frames) / sizeof(sim_h265_frames[0]));
        const uint8_t *data = s->video.codec == LITEWEBRTC_P2P_H265 ?
            sim_h265_data + sim_h265_frames[index].offset : sim_h264_data + sim_h264_frames[index].offset;
        size_t size = s->video.codec == LITEWEBRTC_P2P_H265 ? sim_h265_frames[index].size : sim_h264_frames[index].size;
        output out = {s, &s->tx_video};
        int rc = litewebrtc_rtp_packetize(&s->video, s->video_ts, data, size, emit, &out);
        s->video_clock_ms = now;
        s->video_ts += 9000;
        if (rc == LITEWEBRTC_P2P_AGAIN) { ++s->video.sequence; return; }
        if (rc) { fprintf(stderr, "video send: %s\n", litewebrtc_p2p_strerror(rc)); s->failed = s->done = 1; return; }
    }
    if (s->audio_on && (s->media.audio_direction & LITEWEBRTC_P2P_SEND) && now >= s->next_audio) {
        s->next_audio = now + 20;
        unsigned i = s->tone++ % (sizeof(sim_opus) / sizeof(sim_opus[0]));
        output out = {s, &s->tx_audio};
        int rc = litewebrtc_rtp_packetize(&s->audio, s->audio_ts, sim_opus[i].data, sim_opus[i].size, emit, &out);
        s->audio_clock_ms = now;
        s->audio_ts += 960;
        if (rc == LITEWEBRTC_P2P_AGAIN) ++s->audio.sequence;
        else if (rc) { fprintf(stderr, "audio send: %s\n", litewebrtc_p2p_strerror(rc)); s->failed = s->done = 1; }
    }
}

static int nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
static int decode(char *buf)
{
    size_t n = strlen(buf);
    if (n % 2) return -1;
    for (size_t i = 0; i < n; i += 2) {
        int a = nibble(buf[i]), b = nibble(buf[i+1]);
        if (a < 0 || b < 0) return -1;
        buf[i/2] = (char)((a << 4) | b);
    }
    buf[n/2] = 0;
    return (int)(n/2);
}

static void command(sim *s, char *line)
{
    if (!strcmp(line, "QUIT")) s->done = 1;
    else if (!strncmp(line, "VIDEO ", 6)) s->video_on = !strcmp(line + 6, "1");
    else if (!strncmp(line, "AUDIO ", 6)) s->audio_on = !strcmp(line + 6, "1");
    else if (!strncmp(line, "CANDIDATE ", 10)) {
        int rc = litewebrtc_p2p_add_remote_candidate(s->peer, line + 10);
        if (rc) fprintf(stderr, "candidate rejected: %s\n", litewebrtc_p2p_strerror(rc));
    } else if (!strncmp(line, "SEND ", 5)) {
        char *end; unsigned long id = strtoul(line + 5, &end, 10);
        int n = *end == ' ' ? decode(end + 1) : -1;
        if (n >= 0 && id < 65536) {
            int rc = litewebrtc_p2p_channel_send(s->peer, (uint16_t)id, 1, end + 1, (size_t)n);
            if (rc) fprintf(stderr, "control send: %s\n", litewebrtc_p2p_strerror(rc));
        }
    }
}

static uint16_t port_env(const char *key)
{
    const char *value = getenv(key);
    long port = value ? strtol(value, NULL, 10) : 0;
    return port > 0 && port <= 65535 ? (uint16_t)port : 0;
}

int main(int argc, char **argv)
{
    if (argc != 4 || (strcmp(argv[1], "preview") && strcmp(argv[1], "call")) ||
        (strcmp(argv[2], "h264") && strcmp(argv[2], "h265"))) {
        fprintf(stderr, "usage: %s preview|call h264|h265 device-id; stdin: hex offer then commands\n", argv[0]);
        return 2;
    }
    setvbuf(stdin, NULL, _IONBF, 0); setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGINT, interrupt); signal(SIGTERM, interrupt); signal(SIGPIPE, SIG_IGN);
    char line[LINE_CAP];
    if (!fgets(line, sizeof(line), stdin) || !strchr(line, '\n')) return 2;
    line[strcspn(line,"\r\n")] = 0;
    int length = decode(line);
    if (length < 1 || length >= LITEWEBRTC_P2P_MAX_SDP || (size_t)length != strlen(line)) return 2;
    int call = !strcmp(argv[1], "call");
    sim s = {0}; s.id = argv[3];
    s.video = (litewebrtc_rtp_sender){!strcmp(argv[2], "h265") ? LITEWEBRTC_P2P_H265 : LITEWEBRTC_P2P_H264,
        (uint32_t)(millis() ^ (uint64_t)getpid()), 1000, 0, 1100};
    s.video.ssrc |= 1u;
    s.audio = (litewebrtc_rtp_sender){LITEWEBRTC_P2P_OPUS, s.video.ssrc ^ 0x80000000u, 2000, 0, 1100};
    litewebrtc_p2p_config c; litewebrtc_p2p_config_init(&c);
    c.media = 1; c.audio = strstr(line, "m=audio ") != NULL;
    c.video_codec = s.video.codec; c.video_asymmetric = s.video.codec == LITEWEBRTC_P2P_H265;
    c.video_receive_codec = LITEWEBRTC_P2P_H264;
    c.video_direction = call ? LITEWEBRTC_P2P_SENDRECV : LITEWEBRTC_P2P_SEND;
    c.audio_direction = call ? LITEWEBRTC_P2P_SENDRECV : LITEWEBRTC_P2P_SEND;
    c.video_ssrc = s.video.ssrc; c.audio_ssrc = s.audio.ssrc;
    c.incoming_queue_packets = 128;
    c.on_state = state; c.on_message = message; c.on_channel = channel; c.on_packet = packet; c.user = &s;
    c.bind_address = getenv("SIM_BIND"); c.stun_host = getenv("SIM_STUN_HOST"); c.stun_port = port_env("SIM_STUN_PORT");
    c.turn[0] = (litewebrtc_p2p_turn_server){getenv("SIM_TURN_HOST"), port_env("SIM_TURN_PORT"), getenv("SIM_TURN_USER"), getenv("SIM_TURN_PASSWORD")};
    c.turn_count = c.turn[0].host && c.turn[0].username && c.turn[0].password ? 1 : 0;
    litewebrtc_p2p_context *ctx = NULL;
    int rc = litewebrtc_p2p_context_create(&ctx);
    if (!rc) rc = litewebrtc_p2p_peer_create(ctx, &s.peer, &c);
    if (!rc) rc = litewebrtc_p2p_set_remote_description(s.peer, LITEWEBRTC_P2P_OFFER, line);
    if (!rc) rc = litewebrtc_p2p_get_media_info(s.peer, &s.media);
    if (!rc && !(s.media.video_direction & LITEWEBRTC_P2P_SEND)) rc = LITEWEBRTC_P2P_PROTOCOL;
    if (!rc && (s.media.video_direction & LITEWEBRTC_P2P_RECEIVE))
        rc = litewebrtc_rtp_receiver_create(&s.video_input, s.media.video_receive_codec,
            s.media.video_receive_payload_type, 512 * 1024, counted, &s.rx_video);
    if (!rc && (s.media.audio_direction & LITEWEBRTC_P2P_RECEIVE))
        rc = litewebrtc_rtp_receiver_create(&s.audio_input, LITEWEBRTC_P2P_OPUS,
            s.media.audio_payload_type, 4096, counted, &s.rx_audio);
    if (!rc) rc = litewebrtc_p2p_gather(s.peer);
    /* Host candidates are available after gather; don't delay the answer for
       slow STUN/TURN. Refresh this same answer for any trickled candidates. */
    if (!rc && !interrupted) rc = litewebrtc_p2p_get_local_description(s.peer, LITEWEBRTC_P2P_ANSWER, line, LITEWEBRTC_P2P_MAX_SDP);
    if (!rc && !interrupted) hex_event("ANSWER", 0, line, strlen(line));
    const int flags = fcntl(STDIN_FILENO, F_GETFL);
    if (flags < 0 || fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) < 0) rc = LITEWEBRTC_P2P_SYSTEM;
    size_t used = 0;
    uint64_t next_ice = millis() + 100;
    int ice_done = !rc && litewebrtc_p2p_gathering_done(s.peer) == 1;
    while (!rc && !s.done && !interrupted) {
        char input[4096];
        ssize_t n = read(STDIN_FILENO, input, sizeof(input));
        if (!n) break;
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) { rc = LITEWEBRTC_P2P_SYSTEM; break; }
        for (ssize_t i = 0; i < n; ++i) {
            if (input[i] == '\n') { line[used] = 0; command(&s, line); used = 0; }
            else if (used < sizeof(line) - 1) line[used++] = input[i];
            else { rc = LITEWEBRTC_P2P_TOO_LARGE; break; }
        }
        if (!rc && !s.done) rc = litewebrtc_p2p_poll(ctx, 2);
        if (!rc && !s.done) tick(&s, millis());
        if (!rc && !s.done && !ice_done && millis() >= next_ice) {
            char snapshot[LITEWEBRTC_P2P_MAX_SDP];
            ice_done = litewebrtc_p2p_gathering_done(s.peer) == 1;
            if (!litewebrtc_p2p_get_local_description(s.peer, LITEWEBRTC_P2P_ANSWER, snapshot, sizeof(snapshot)))
                hex_event("ICE", 0, snapshot, strlen(snapshot));
            next_ice = millis() + 200;
        }
    }
    if (rc) fprintf(stderr, "%s mode=%s: %s\n", s.id, argv[1], litewebrtc_p2p_strerror(rc));
    if (s.peer) { litewebrtc_p2p_close(s.peer); litewebrtc_p2p_peer_destroy(s.peer); }
    litewebrtc_rtp_receiver_destroy(s.video_input); litewebrtc_rtp_receiver_destroy(s.audio_input);
    if (ctx) {
        int clean = LITEWEBRTC_P2P_AGAIN;
        for (unsigned i = 0; i < 100 && clean == LITEWEBRTC_P2P_AGAIN; ++i) {
            litewebrtc_p2p_poll(ctx, 1); clean = litewebrtc_p2p_context_destroy(ctx);
        }
        if (!rc) rc = clean;
    }
    return rc || s.failed;
}
