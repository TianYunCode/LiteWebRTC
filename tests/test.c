#define _POSIX_C_SOURCE 200809L
#include "internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr,"FAIL %s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while (0)
typedef struct {
    unsigned channels, messages, empty, packets, rtcp, failed, writable, closed;
    uint16_t id;
    int reason;
    uint8_t expected[256 * 1024];
    size_t expected_size;
} result;

static void writable(ep2p_peer *p, void *user)
{
    result *r = user;
    r->writable++;
    CHECK(ep2p_peer_destroy(p) == EP2P_STATE);
}

static void channel_closed(ep2p_peer *p, uint16_t id, void *user)
{
    result *r = user;
    (void)id;
    r->closed++;
    CHECK(ep2p_channel_send(p, id, 0, "x", 1) == EP2P_STATE);
}

static void state_changed(ep2p_peer *p, ep2p_state state, int reason, void *user)
{
    result *r = user;
    if (state == EP2P_FAILED) {
        r->failed++;
        r->reason = reason;
        fprintf(stderr, "peer failed: %s\n", ep2p_strerror(reason));
    }
    CHECK(ep2p_peer_destroy(p) == EP2P_STATE);
    CHECK(ep2p_poll(p->context, 0) == EP2P_STATE);
}

static void channel_opened(ep2p_peer *p, uint16_t id, const char *label, void *user)
{
    result *r = user;
    (void)p;
    CHECK(!strcmp(label, "control") || !strcmp(label, "live"));
    r->id = id;
    r->channels++;
}

static void received(ep2p_peer *p, uint16_t id, int text, const void *data, size_t size, void *user)
{
    result *r = user;
    (void)p; (void)id;
    if (!size) {
        r->empty++;
        return;
    }
    CHECK(!text);
    CHECK(size == r->expected_size);
    CHECK(!memcmp(data, r->expected, size));
    r->messages++;
}

static void packet(ep2p_peer *p, int rtcp, const void *data, size_t size, void *user)
{
    result *r = user;
    (void)p;
    const uint8_t *bytes = data;
    CHECK(size == (rtcp ? 8u : 16u));
    CHECK(bytes[0] == 0x80);
    if (rtcp) r->rtcp++;
    else { CHECK(!memcmp(bytes + 12, "test", 4)); r->packets++; }
}

static ep2p_peer *create(ep2p_context *ctx, result *r, int media, unsigned timeout)
{
    ep2p_config config;
    ep2p_config_init(&config);
    config.bind_address = "127.0.0.1";
    config.media = media;
    config.audio = media;
    config.connect_timeout_ms = timeout;
    config.on_state = state_changed;
    config.on_channel = channel_opened;
    config.on_message = received;
    config.on_packet = packet;
    config.on_writable = writable;
    config.on_channel_closed = channel_closed;
    config.user = r;
    ep2p_peer *peer = NULL;
    CHECK(ep2p_peer_create(ctx, &peer, &config) == 0);
    return peer;
}

static void gathered(ep2p_context *ctx, ep2p_peer *a, ep2p_peer *b)
{
    CHECK(ep2p_gather(a) == 0);
    CHECK(ep2p_gather(b) == 0);
    uint64_t deadline = ep2p_now() + 3000;
    while ((!ep2p_gathering_done(a) || !ep2p_gathering_done(b)) && ep2p_now() < deadline)
        CHECK(ep2p_poll(ctx, 2) == 0);
    CHECK(ep2p_gathering_done(a) == 1);
    CHECK(ep2p_gathering_done(b) == 1);
}

static void exchange(ep2p_peer *a, ep2p_peer *b, int tamper)
{
    char offer[EP2P_MAX_SDP], answer[EP2P_MAX_SDP];
    CHECK(ep2p_get_local_description(a, EP2P_OFFER, offer, sizeof(offer)) == 0);
    CHECK(ep2p_set_remote_description(b, EP2P_OFFER, offer) == 0);
    CHECK(ep2p_get_local_description(b, EP2P_ANSWER, answer, sizeof(answer)) == 0);
    if (tamper) {
        char *cursor = answer;
        unsigned count = 0;
        while ((cursor = strstr(cursor, "a=fingerprint:sha-256 "))) {
            cursor[22] = cursor[22] == '0' ? '1' : '0';
            cursor += 23;
            count++;
        }
        CHECK(count != 0);
    }
    CHECK(ep2p_set_remote_description(a, EP2P_ANSWER, answer) == 0);
}

static void connected(ep2p_context *ctx, ep2p_peer *a, ep2p_peer *b)
{
    uint64_t deadline = ep2p_now() + 6000;
    while ((ep2p_get_state(a) != EP2P_CONNECTED || ep2p_get_state(b) != EP2P_CONNECTED) && ep2p_now() < deadline) {
        CHECK(ep2p_poll(ctx, 2) == 0);
        CHECK(ep2p_get_state(a) != EP2P_FAILED);
        CHECK(ep2p_get_state(b) != EP2P_FAILED);
    }
    CHECK(ep2p_get_state(a) == EP2P_CONNECTED);
    CHECK(ep2p_get_state(b) == EP2P_CONNECTED);
}

static void cleanup(ep2p_context *ctx, ep2p_peer *a, ep2p_peer *b)
{
    CHECK(ep2p_peer_destroy(a) == 0);
    CHECK(ep2p_peer_destroy(b) == 0);
    for (unsigned i = 0; i < 20; ++i) CHECK(ep2p_poll(ctx, 1) == 0);
}

static void transport(ep2p_context *ctx)
{
    result left = {0}, right = {0};
    ep2p_peer *a = create(ctx, &left, EP2P_MEDIA, 6000);
    ep2p_peer *b = create(ctx, &right, EP2P_MEDIA, 6000);
    gathered(ctx, a, b);
    CHECK(ep2p_get_local_description(a, EP2P_OFFER, (char[4]){0}, 4) == EP2P_INVALID);
    CHECK(ep2p_set_remote_description(b, EP2P_OFFER, "v=0\r\na=setup:actpass\r\n") == EP2P_PROTOCOL);
    exchange(a, b, 0);
    connected(ctx, a, b);
#if EP2P_MEDIA
    ep2p_media_info media_info;
    CHECK(ep2p_get_media_info(a, &media_info) == 0);
    CHECK(media_info.audio && media_info.video);
    CHECK(media_info.audio_payload_type == 111 && media_info.video_payload_type == 96);
#endif
    puts("PASS ICE / DTLS / certificate fingerprint / association");
#if EP2P_DATA_CHANNEL
    ep2p_channel_config channel;
    ep2p_channel_config_init(&channel);
    uint16_t id;
    CHECK(ep2p_channel_open(a, "control", &channel, &id) == 0);
    uint64_t deadline = ep2p_now() + 2000;
    while ((!left.channels || !right.channels) && ep2p_now() < deadline) CHECK(ep2p_poll(ctx, 2) == 0);
    CHECK(left.channels == 1 && right.channels == 1);
    for (unsigned i = 0; i < EP2P_MAX_MESSAGE; ++i) left.expected[i] = right.expected[i] = (uint8_t)(i * 31);
    left.expected_size = right.expected_size = EP2P_MAX_MESSAGE;
    CHECK(ep2p_channel_send(a, id, 0, left.expected, EP2P_MAX_MESSAGE) == 0);
    CHECK(ep2p_channel_send(b, right.id, 0, right.expected, EP2P_MAX_MESSAGE) == 0);
    deadline = ep2p_now() + 5000;
    while ((!left.messages || !right.messages) && ep2p_now() < deadline) CHECK(ep2p_poll(ctx, 2) == 0);
    CHECK(left.messages == 1 && right.messages == 1);
    CHECK(ep2p_channel_send(a, id, 1, NULL, 0) == 0);
    deadline = ep2p_now() + 1000;
    while (!right.empty && ep2p_now() < deadline) CHECK(ep2p_poll(ctx, 2) == 0);
    CHECK(right.empty == 1);
    channel.ordered = 0;
    channel.max_retransmits = 0;
    CHECK(ep2p_channel_open(b, "live", &channel, &id) == 0);
    deadline = ep2p_now() + 2000;
    while ((left.channels < 2 || right.channels < 2) && ep2p_now() < deadline) CHECK(ep2p_poll(ctx, 2) == 0);
    CHECK(left.channels == 2 && right.channels == 2);
    puts("PASS DCEP / bidirectional 32KiB / empty text / partial reliability negotiation");
#endif
#if EP2P_MEDIA
    uint8_t rtp[16] = {0x80, 96, 0, 1, 0, 0, 0, 1, 0, 0, 0, 7, 't','e','s','t'};
    uint8_t rtcp[8] = {0x80, 201, 0, 1, 0, 0, 0, 7};
    CHECK(ep2p_send_packet(a, 0, rtp, sizeof(rtp)) == 0);
    CHECK(ep2p_send_packet(b, 0, rtp, sizeof(rtp)) == 0);
    CHECK(ep2p_send_packet(a, 1, rtcp, sizeof(rtcp)) == 0);
    uint64_t media_deadline = ep2p_now() + 1500;
    while ((!left.packets || !right.packets || !right.rtcp) && ep2p_now() < media_deadline) CHECK(ep2p_poll(ctx, 2) == 0);
    CHECK(left.packets == 1 && right.packets == 1 && right.rtcp == 1);
    CHECK(ep2p_send_packet(a, 0, rtp, sizeof(rtp)) == EP2P_PROTOCOL);
    rtp[1] = 111;
    rtp[11] = 8; /* separate audio SSRC */
    CHECK(ep2p_send_packet(a, 0, rtp, sizeof(rtp)) == 0);
    media_deadline = ep2p_now() + 1000;
    while (right.packets < 2 && ep2p_now() < media_deadline) CHECK(ep2p_poll(ctx, 2) == 0);
    CHECK(right.packets == 2);
    puts("PASS SRTP / SRTCP / duplicate sequence rejection");
#endif
    ep2p_stats stats;
    CHECK(ep2p_get_stats(a, &stats) == 0);
    CHECK(stats.packets_received > 0 && stats.packets_sent > 0);
    CHECK(!stats.queue_drops);
    CHECK(ep2p_close(a) == 0);
    uint64_t close_deadline = ep2p_now() + 1000;
    while (ep2p_get_state(b) < EP2P_FAILED && ep2p_now() < close_deadline) CHECK(ep2p_poll(ctx, 2) == 0);
    CHECK(ep2p_get_state(b) == EP2P_CLOSED);
    cleanup(ctx, a, b);
}

static void authentication(ep2p_context *ctx)
{
    result left = {0}, right = {0};
    ep2p_peer *a = create(ctx, &left, EP2P_MEDIA, 2000);
    ep2p_peer *b = create(ctx, &right, EP2P_MEDIA, 2000);
    gathered(ctx, a, b);
    exchange(a, b, 1);
    uint64_t deadline = ep2p_now() + 3000;
    while (!left.failed && ep2p_now() < deadline) CHECK(ep2p_poll(ctx, 2) == 0);
    CHECK(left.failed == 1 && left.reason == EP2P_CRYPTO);
    cleanup(ctx, a, b);
    puts("PASS altered SDP certificate fingerprint rejected");
}

static void malformed(ep2p_context *ctx)
{
    result r = {0};
    ep2p_peer *p = create(ctx, &r, EP2P_MEDIA, 1000);
    CHECK(ep2p_context_destroy(ctx) == EP2P_STATE);
    unsigned value = 0x12345678;
    char input[1024];
    for (unsigned i = 0; i < 2000; ++i) {
        unsigned length = i % (sizeof(input) - 1);
        for (unsigned j = 0; j < length; ++j) {
            value = value * 1664525 + 1013904223;
            input[j] = (char)(1 + (value >> 24) % 126);
        }
        if (length > 4) memcpy(input, "v=0\n", 4);
        input[length] = 0;
        CHECK(ep2p_set_remote_description(p, EP2P_OFFER, input) == EP2P_PROTOCOL);
    }
    CHECK(ep2p_peer_destroy(p) == 0);
    puts("PASS malformed SDP corpus / lifetime guards");
}

#if EP2P_DATA_CHANNEL
static void configurable_data(ep2p_context *ctx)
{
    result left = {0}, right = {0};
    ep2p_peer *a = NULL, *b = NULL;
    ep2p_config config;
    ep2p_config_init(&config);
    config.media = config.audio = 0;
    config.bind_address = "127.0.0.1";
    config.user = &left;
    config.on_message = received; config.on_channel = channel_opened;
    config.on_writable = writable; config.on_channel_closed = channel_closed;
    config.max_message_size = 16384;
    config.sctp_send_buffer = 32768;
    config.sctp_recv_buffer = 32768;
    config.buffered_low_threshold = 4096;
    config.incoming_queue_packets = 32;
    config.outgoing_queue_packets = 32;
    config.mtu = 1280;
    CHECK(ep2p_peer_create(ctx, &a, &config) == 0);
    config.user = &right;
    config.max_message_size = 131072;
    config.sctp_send_buffer = 262144;
    config.sctp_recv_buffer = 262144;
    CHECK(ep2p_peer_create(ctx, &b, &config) == 0);
    ep2p_config saved;
    CHECK(ep2p_get_config(a, &saved) == 0);
    CHECK(saved.max_message_size == 16384 && saved.sctp_send_buffer == 32768);
    gathered(ctx, a, b); exchange(a, b, 0); connected(ctx, a, b);
    ep2p_data_info ai, bi;
    CHECK(ep2p_get_data_info(a, &ai) == 0);
    CHECK(ep2p_get_data_info(b, &bi) == 0);
    CHECK(ai.send_buffer_bytes == 32768 && bi.send_buffer_bytes == 262144);
    CHECK(ai.receive_buffer_bytes == 32768 && bi.receive_buffer_bytes == 262144);
    CHECK(ai.max_receive_message_size == 16384 && bi.max_receive_message_size == 131072);
    CHECK(bi.max_send_message_size == 16384);
    ep2p_channel_config channel;
    ep2p_channel_config_init(&channel);
    uint16_t id;
    CHECK(ep2p_channel_open(a, "control", &channel, &id) == 0);
    uint64_t deadline = ep2p_now() + 3000;
    while ((!left.channels || !right.channels) && ep2p_now() < deadline) CHECK(ep2p_poll(ctx, 1) == 0);
    CHECK(left.channels == 1 && right.channels == 1);
    CHECK(ep2p_set_buffered_low_threshold(a, 0) == 0);
    CHECK(ep2p_set_buffered_low_threshold(a, 32768) == EP2P_INVALID);
    left.expected_size = right.expected_size = 12000;
    for (unsigned i = 0; i < 12000; ++i) left.expected[i] = right.expected[i] = (uint8_t)(i * 37);
    unsigned accepted = 0;
    for (;;) {
        int rc = ep2p_channel_send(a, id, 0, right.expected, 12000);
        if (rc == EP2P_AGAIN) break;
        CHECK(rc == 0); CHECK(++accepted < 8);
    }
    CHECK(accepted == 2);
    CHECK(ep2p_get_data_info(a, &ai) == 0 && ai.buffered_bytes >= 24000);
    CHECK(ep2p_channel_send(b, right.id, 0, left.expected, 16385) == EP2P_TOO_LARGE);
    deadline = ep2p_now() + 4000;
    while ((right.messages < accepted || !left.writable) && ep2p_now() < deadline) CHECK(ep2p_poll(ctx, 1) == 0);
    CHECK(right.messages == accepted && left.writable);
    CHECK(ep2p_get_data_info(a, &ai) == 0 && !ai.buffered_bytes);
    CHECK(ep2p_channel_close(a, id) == 0);
    deadline = ep2p_now() + 3000;
    while ((!left.closed || !right.closed) && ep2p_now() < deadline) CHECK(ep2p_poll(ctx, 1) == 0);
    CHECK(left.closed == 1 && right.closed == 1);
    CHECK(ep2p_channel_open(a, "control", &channel, &id) == 0);
    deadline = ep2p_now() + 3000;
    while ((left.channels < 2 || right.channels < 2) && ep2p_now() < deadline) CHECK(ep2p_poll(ctx, 1) == 0);
    CHECK(left.channels == 2 && right.channels == 2);
    cleanup(ctx, a, b);
    /* Large per-peer cap, with no global sysctl mutation between sessions. */
    ep2p_config_init(&config);
    config.max_message_size = 131072;
    config.sctp_send_buffer = config.sctp_recv_buffer = 262144;
    config.incoming_queue_packets = config.outgoing_queue_packets = 64;
    config.bind_address = "127.0.0.1";
    config.on_channel = channel_opened; config.on_message = received;
    config.user = &left;
    CHECK(ep2p_peer_create(ctx, &a, &config) == 0);
    config.user = &right;
    CHECK(ep2p_peer_create(ctx, &b, &config) == 0);
    left.channels = right.channels = left.messages = right.messages = 0;
    gathered(ctx, a, b); exchange(a, b, 0); connected(ctx, a, b);
    CHECK(ep2p_channel_open(a, "control", &channel, &id) == 0);
    deadline = ep2p_now() + 2000;
    while ((!left.channels || !right.channels) && ep2p_now() < deadline) CHECK(ep2p_poll(ctx, 1) == 0);
    CHECK(left.channels && right.channels);
    left.expected_size = right.expected_size = 131072;
    for (unsigned i = 0; i < 131072; ++i) left.expected[i] = right.expected[i] = (uint8_t)(i * 19);
    CHECK(ep2p_channel_send(a, id, 0, right.expected, 131072) == 0);
    deadline = ep2p_now() + 5000;
    while (!right.messages && ep2p_now() < deadline) CHECK(ep2p_poll(ctx, 1) == 0);
    CHECK(right.messages == 1);
    cleanup(ctx, a, b);
    puts("PASS independent SCTP budgets / 128KiB message / atomic backpressure / writable / stream reset and reopen");
}
#endif

#if EP2P_MEDIA
static void codec_matrix(ep2p_context *ctx)
{
    const ep2p_codec audio_codecs[] = {EP2P_OPUS, EP2P_PCMA, EP2P_PCMU};
    for (unsigned i = 0; i < 3; ++i) {
        result left = {0}, right = {0};
        ep2p_config config;
        ep2p_config_init(&config);
        config.audio = 1;
        config.media = i != 2;
        config.video_codec = i == 1 ? EP2P_H265 : EP2P_H264;
        config.audio_codec = audio_codecs[i];
        ep2p_peer *a = NULL, *b = NULL;
        config.user = &left;
        CHECK(ep2p_peer_create(ctx, &a, &config) == 0);
        config.user = &right;
        CHECK(ep2p_peer_create(ctx, &b, &config) == 0);
        exchange(a, b, 0);
        ep2p_media_info info;
        CHECK(ep2p_get_media_info(a, &info) == 0);
        CHECK(info.audio && info.video == config.media);
        CHECK(info.audio_codec == audio_codecs[i]);
        CHECK(info.video_codec == config.video_codec);
        CHECK(info.audio_payload_type == (i == 0 ? 111 : i == 1 ? 8 : 0));
        cleanup(ctx, a, b);
    }
    puts("PASS SDP H264/H265 + Opus/PCMA/PCMU + audio-only");
}

static void asymmetric_video(ep2p_context *ctx)
{
    result left = {0}, right = {0};
    ep2p_peer *app = NULL, *device = NULL;
    ep2p_config c; ep2p_config_init(&c);
    c.bind_address = "127.0.0.1";
    c.media = c.video_asymmetric = 1;
    c.video_codec = EP2P_H264; c.video_receive_codec = EP2P_H265;
    c.user = &left; c.on_packet = packet;
    CHECK(ep2p_peer_create(ctx, &app, &c) == 0);
    c.video_codec = EP2P_H265; c.video_receive_codec = EP2P_H264;
    c.user = &right;
    CHECK(ep2p_peer_create(ctx, &device, &c) == 0);
    gathered(ctx, app, device);
    char offer[EP2P_MAX_SDP], answer[EP2P_MAX_SDP], changed[EP2P_MAX_SDP];
    CHECK(ep2p_get_local_description(app, EP2P_OFFER, offer, sizeof(offer)) == 0);
    char *line = strstr(offer, "m=video "); CHECK(line);
    size_t at = (size_t)(line - offer);
    memcpy(changed, offer, at); changed[at] = 0;
    CHECK(strlen(offer) + 80 < sizeof(changed));
    /* Secondary application m-line may advertise distinct ICE credentials.
       The answer's BUNDLE tag selects the video m-line. */
    if (EP2P_DATA_CHANNEL) {
        char *group = strstr(changed, "a=group:BUNDLE data video"); CHECK(group);
        memcpy(group + 15, "video data", 10);
    }
    strcpy(changed + at, line);
    if (EP2P_DATA_CHANNEL) {
        char *section = strstr(changed, "m=application"); CHECK(section && section < changed + at);
        char *cred = strstr(section, "a=ice-ufrag:"); CHECK(cred && cred < changed + at);
        cred[12] = cred[12] == 'A' ? 'B' : 'A';
    }
    CHECK(ep2p_set_remote_description(device, EP2P_OFFER, changed) == 0);
    CHECK(ep2p_get_local_description(device, EP2P_ANSWER, answer, sizeof(answer)) == 0);
    CHECK(strstr(answer, "a=rtpmap:97 H265/90000") && strstr(answer, "a=rtpmap:96 H264/90000"));
    CHECK(ep2p_set_remote_description(app, EP2P_ANSWER, answer) == 0);
    connected(ctx, app, device);
    CHECK(ep2p_get_local_description(device, EP2P_ANSWER, answer, sizeof(answer)) == 0);
    ep2p_media_info info;
    CHECK(ep2p_get_media_info(device, &info) == 0);
    CHECK(info.video_direction == EP2P_SENDRECV && info.video_payload_type == 97 && info.video_receive_payload_type == 96);
    uint8_t rtp[16] = {0x80, 96, 0, 1, 0, 0, 0, 1, 0, 0, 0, 7, 't','e','s','t'};
    CHECK(ep2p_send_packet(app, 0, rtp, sizeof(rtp)) == 0);
    rtp[1] = 97;
    CHECK(ep2p_send_packet(device, 0, rtp, sizeof(rtp)) == 0);
    uint64_t deadline = ep2p_now() + 1500;
    while ((!left.packets || !right.packets) && ep2p_now() < deadline) CHECK(ep2p_poll(ctx, 2) == 0);
    CHECK(left.packets == 1 && right.packets == 1);
    cleanup(ctx, app, device);
    puts("PASS asymmetric H264/H265 payloads, reordered BUNDLE tag and secondary ICE credentials");
}
#endif

int main(void)
{
    juice_set_log_level(JUICE_LOG_LEVEL_WARN);
    ep2p_context *ctx = NULL, *second = NULL;
    CHECK(ep2p_context_create(&ctx) == 0);
    CHECK(ep2p_context_create(&second) == EP2P_STATE);
    malformed(ctx);
#if EP2P_DATA_CHANNEL
    configurable_data(ctx);
#endif
#if EP2P_MEDIA
    codec_matrix(ctx);
    asymmetric_video(ctx);
#endif
    transport(ctx);
    authentication(ctx);
    int rc = EP2P_AGAIN;
    for (unsigned i = 0; i < 100 && rc == EP2P_AGAIN; ++i) {
        CHECK(ep2p_poll(ctx, 10) == 0);
        rc = ep2p_context_destroy(ctx);
    }
    CHECK(rc == 0);
    CHECK(ep2p_context_create(&ctx) == 0);
    CHECK(ep2p_context_destroy(ctx) == 0);
    printf("PASS %u checks; peer baseline=%zu bytes, context=%zu bytes (excluding dependency heap)\n",
           checks, sizeof(ep2p_peer), sizeof(ep2p_context));
    return 0;
}
