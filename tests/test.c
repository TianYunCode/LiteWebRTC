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

static void writable(litewebrtc_p2p_peer *p, void *user)
{
    result *r = user;
    r->writable++;
    CHECK(litewebrtc_p2p_peer_destroy(p) == LITEWEBRTC_P2P_STATE);
}

static void channel_closed(litewebrtc_p2p_peer *p, uint16_t id, void *user)
{
    result *r = user;
    (void)id;
    r->closed++;
    CHECK(litewebrtc_p2p_channel_send(p, id, 0, "x", 1) == LITEWEBRTC_P2P_STATE);
}

static void state_changed(litewebrtc_p2p_peer *p, litewebrtc_p2p_state state, int reason, void *user)
{
    result *r = user;
    if (state == LITEWEBRTC_P2P_FAILED) {
        r->failed++;
        r->reason = reason;
        fprintf(stderr, "peer failed: %s\n", litewebrtc_p2p_strerror(reason));
    }
    CHECK(litewebrtc_p2p_peer_destroy(p) == LITEWEBRTC_P2P_STATE);
    CHECK(litewebrtc_p2p_poll(p->context, 0) == LITEWEBRTC_P2P_STATE);
}

static void channel_opened(litewebrtc_p2p_peer *p, uint16_t id, const char *label, void *user)
{
    result *r = user;
    (void)p;
    CHECK(!strcmp(label, "control") || !strcmp(label, "live"));
    r->id = id;
    r->channels++;
}

static void received(litewebrtc_p2p_peer *p, uint16_t id, int text, const void *data, size_t size, void *user)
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

static void packet(litewebrtc_p2p_peer *p, int rtcp, const void *data, size_t size, void *user)
{
    result *r = user;
    (void)p;
    const uint8_t *bytes = data;
    CHECK(size == (rtcp ? 8u : 16u));
    CHECK(bytes[0] == 0x80);
    if (rtcp) r->rtcp++;
    else { CHECK(!memcmp(bytes + 12, "test", 4)); r->packets++; }
}

static litewebrtc_p2p_peer *create(litewebrtc_p2p_context *ctx, result *r, int media, unsigned timeout)
{
    litewebrtc_p2p_config config;
    litewebrtc_p2p_config_init(&config);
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
    litewebrtc_p2p_peer *peer = NULL;
    CHECK(litewebrtc_p2p_peer_create(ctx, &peer, &config) == 0);
    return peer;
}

static void gathered(litewebrtc_p2p_context *ctx, litewebrtc_p2p_peer *a, litewebrtc_p2p_peer *b)
{
    CHECK(litewebrtc_p2p_gather(a) == 0);
    CHECK(litewebrtc_p2p_gather(b) == 0);
    uint64_t deadline = litewebrtc_p2p_now() + 3000;
    while ((!litewebrtc_p2p_gathering_done(a) || !litewebrtc_p2p_gathering_done(b)) && litewebrtc_p2p_now() < deadline)
        CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    CHECK(litewebrtc_p2p_gathering_done(a) == 1);
    CHECK(litewebrtc_p2p_gathering_done(b) == 1);
}

static void exchange(litewebrtc_p2p_peer *a, litewebrtc_p2p_peer *b, int tamper)
{
    char offer[LITEWEBRTC_P2P_MAX_SDP], answer[LITEWEBRTC_P2P_MAX_SDP];
    CHECK(litewebrtc_p2p_get_local_description(a, LITEWEBRTC_P2P_OFFER, offer, sizeof(offer)) == 0);
    CHECK(litewebrtc_p2p_set_remote_description(b, LITEWEBRTC_P2P_OFFER, offer) == 0);
    CHECK(litewebrtc_p2p_get_local_description(b, LITEWEBRTC_P2P_ANSWER, answer, sizeof(answer)) == 0);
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
    CHECK(litewebrtc_p2p_set_remote_description(a, LITEWEBRTC_P2P_ANSWER, answer) == 0);
}

static void connected(litewebrtc_p2p_context *ctx, litewebrtc_p2p_peer *a, litewebrtc_p2p_peer *b)
{
    uint64_t deadline = litewebrtc_p2p_now() + 6000;
    while ((litewebrtc_p2p_get_state(a) != LITEWEBRTC_P2P_CONNECTED || litewebrtc_p2p_get_state(b) != LITEWEBRTC_P2P_CONNECTED) && litewebrtc_p2p_now() < deadline) {
        CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
        CHECK(litewebrtc_p2p_get_state(a) != LITEWEBRTC_P2P_FAILED);
        CHECK(litewebrtc_p2p_get_state(b) != LITEWEBRTC_P2P_FAILED);
    }
    CHECK(litewebrtc_p2p_get_state(a) == LITEWEBRTC_P2P_CONNECTED);
    CHECK(litewebrtc_p2p_get_state(b) == LITEWEBRTC_P2P_CONNECTED);
}

static void cleanup(litewebrtc_p2p_context *ctx, litewebrtc_p2p_peer *a, litewebrtc_p2p_peer *b)
{
    CHECK(litewebrtc_p2p_peer_destroy(a) == 0);
    CHECK(litewebrtc_p2p_peer_destroy(b) == 0);
    for (unsigned i = 0; i < 20; ++i) CHECK(litewebrtc_p2p_poll(ctx, 1) == 0);
}

static void transport(litewebrtc_p2p_context *ctx)
{
    result left = {0}, right = {0};
    litewebrtc_p2p_peer *a = create(ctx, &left, LITEWEBRTC_MEDIA, 6000);
    litewebrtc_p2p_peer *b = create(ctx, &right, LITEWEBRTC_MEDIA, 6000);
    gathered(ctx, a, b);
    CHECK(litewebrtc_p2p_get_local_description(a, LITEWEBRTC_P2P_OFFER, (char[4]){0}, 4) == LITEWEBRTC_P2P_INVALID);
    CHECK(litewebrtc_p2p_set_remote_description(b, LITEWEBRTC_P2P_OFFER, "v=0\r\na=setup:actpass\r\n") == LITEWEBRTC_P2P_PROTOCOL);
    exchange(a, b, 0);
    connected(ctx, a, b);
#if LITEWEBRTC_MEDIA
    litewebrtc_p2p_media_info media_info;
    CHECK(litewebrtc_p2p_get_media_info(a, &media_info) == 0);
    CHECK(media_info.audio && media_info.video);
    CHECK(media_info.audio_payload_type == 111 && media_info.video_payload_type == 96);
#endif
    puts("PASS ICE / DTLS / certificate fingerprint / association");
#if LITEWEBRTC_DATA_CHANNEL
    litewebrtc_p2p_channel_config channel;
    litewebrtc_p2p_channel_config_init(&channel);
    uint16_t id;
    CHECK(litewebrtc_p2p_channel_open(a, "control", &channel, &id) == 0);
    uint64_t deadline = litewebrtc_p2p_now() + 2000;
    while ((!left.channels || !right.channels) && litewebrtc_p2p_now() < deadline) CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    CHECK(left.channels == 1 && right.channels == 1);
    for (unsigned i = 0; i < LITEWEBRTC_P2P_DEFAULT_MAX_MESSAGE; ++i) left.expected[i] = right.expected[i] = (uint8_t)(i * 31);
    left.expected_size = right.expected_size = LITEWEBRTC_P2P_DEFAULT_MAX_MESSAGE;
    CHECK(litewebrtc_p2p_channel_send(a, id, 0, left.expected, LITEWEBRTC_P2P_DEFAULT_MAX_MESSAGE) == 0);
    CHECK(litewebrtc_p2p_channel_send(b, right.id, 0, right.expected, LITEWEBRTC_P2P_DEFAULT_MAX_MESSAGE) == 0);
    deadline = litewebrtc_p2p_now() + 5000;
    while ((!left.messages || !right.messages) && litewebrtc_p2p_now() < deadline) CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    CHECK(left.messages == 1 && right.messages == 1);
    CHECK(litewebrtc_p2p_channel_send(a, id, 1, NULL, 0) == 0);
    deadline = litewebrtc_p2p_now() + 1000;
    while (!right.empty && litewebrtc_p2p_now() < deadline) CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    CHECK(right.empty == 1);
    channel.ordered = 0;
    channel.max_retransmits = 0;
    CHECK(litewebrtc_p2p_channel_open(b, "live", &channel, &id) == 0);
    deadline = litewebrtc_p2p_now() + 2000;
    while ((left.channels < 2 || right.channels < 2) && litewebrtc_p2p_now() < deadline) CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    CHECK(left.channels == 2 && right.channels == 2);
    puts("PASS DCEP / bidirectional 32KiB / empty text / partial reliability negotiation");
#endif
#if LITEWEBRTC_MEDIA
    uint8_t rtp[16] = {0x80, 96, 0, 1, 0, 0, 0, 1, 0, 0, 0, 7, 't','e','s','t'};
    uint8_t rtcp[8] = {0x80, 201, 0, 1, 0, 0, 0, 7};
    CHECK(litewebrtc_p2p_send_packet(a, 0, rtp, sizeof(rtp)) == 0);
    CHECK(litewebrtc_p2p_send_packet(b, 0, rtp, sizeof(rtp)) == 0);
    CHECK(litewebrtc_p2p_send_packet(a, 1, rtcp, sizeof(rtcp)) == 0);
    uint64_t media_deadline = litewebrtc_p2p_now() + 1500;
    while ((!left.packets || !right.packets || !right.rtcp) && litewebrtc_p2p_now() < media_deadline) CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    CHECK(left.packets == 1 && right.packets == 1 && right.rtcp == 1);
    CHECK(litewebrtc_p2p_send_packet(a, 0, rtp, sizeof(rtp)) == LITEWEBRTC_P2P_PROTOCOL);
    rtp[1] = 111;
    rtp[11] = 8; /* separate audio SSRC */
    CHECK(litewebrtc_p2p_send_packet(a, 0, rtp, sizeof(rtp)) == 0);
    media_deadline = litewebrtc_p2p_now() + 1000;
    while (right.packets < 2 && litewebrtc_p2p_now() < media_deadline) CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    CHECK(right.packets == 2);
    puts("PASS SRTP / SRTCP / duplicate sequence rejection");
#endif
    litewebrtc_p2p_stats stats;
    CHECK(litewebrtc_p2p_get_stats(a, &stats) == 0);
    CHECK(stats.packets_received > 0 && stats.packets_sent > 0);
    CHECK(!stats.queue_drops);
    CHECK(litewebrtc_p2p_close(a) == 0);
    uint64_t close_deadline = litewebrtc_p2p_now() + 1000;
    while (litewebrtc_p2p_get_state(b) < LITEWEBRTC_P2P_FAILED && litewebrtc_p2p_now() < close_deadline) CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    CHECK(litewebrtc_p2p_get_state(b) == LITEWEBRTC_P2P_CLOSED);
    cleanup(ctx, a, b);
}

static void authentication(litewebrtc_p2p_context *ctx)
{
    result left = {0}, right = {0};
    litewebrtc_p2p_peer *a = create(ctx, &left, LITEWEBRTC_MEDIA, 2000);
    litewebrtc_p2p_peer *b = create(ctx, &right, LITEWEBRTC_MEDIA, 2000);
    gathered(ctx, a, b);
    exchange(a, b, 1);
    uint64_t deadline = litewebrtc_p2p_now() + 3000;
    while (!left.failed && litewebrtc_p2p_now() < deadline) CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    CHECK(left.failed == 1 && left.reason == LITEWEBRTC_P2P_CRYPTO);
#if LITEWEBRTC_HAS_DIAGNOSTICS
    litewebrtc_p2p_diagnostics diagnostic;
    CHECK(litewebrtc_p2p_get_diagnostics(a, &diagnostic) == 0);
    CHECK(diagnostic.last_error_stage == LITEWEBRTC_STAGE_DTLS && diagnostic.last_error);
#endif
    cleanup(ctx, a, b);
    puts("PASS altered SDP certificate fingerprint rejected");
}

static void malformed(litewebrtc_p2p_context *ctx)
{
    result r = {0};
    litewebrtc_p2p_peer *p = create(ctx, &r, LITEWEBRTC_MEDIA, 1000);
    CHECK(litewebrtc_p2p_context_destroy(ctx) == LITEWEBRTC_P2P_STATE);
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
        CHECK(litewebrtc_p2p_set_remote_description(p, LITEWEBRTC_P2P_OFFER, input) == LITEWEBRTC_P2P_PROTOCOL);
    }
    CHECK(litewebrtc_p2p_peer_destroy(p) == 0);
    puts("PASS malformed SDP corpus / lifetime guards");
}

#if LITEWEBRTC_DATA_CHANNEL
static void configurable_data(litewebrtc_p2p_context *ctx)
{
    result left = {0}, right = {0};
    litewebrtc_p2p_peer *a = NULL, *b = NULL;
    litewebrtc_p2p_config config;
    litewebrtc_p2p_config_init(&config);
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
    CHECK(litewebrtc_p2p_peer_create(ctx, &a, &config) == 0);
    config.user = &right;
    config.max_message_size = 131072;
    config.sctp_send_buffer = 262144;
    config.sctp_recv_buffer = 262144;
    CHECK(litewebrtc_p2p_peer_create(ctx, &b, &config) == 0);
    litewebrtc_p2p_config saved;
    CHECK(litewebrtc_p2p_get_config(a, &saved) == 0);
    CHECK(saved.max_message_size == 16384 && saved.sctp_send_buffer == 32768);
    gathered(ctx, a, b); exchange(a, b, 0); connected(ctx, a, b);
    litewebrtc_p2p_data_info ai, bi;
    CHECK(litewebrtc_p2p_get_data_info(a, &ai) == 0);
    CHECK(litewebrtc_p2p_get_data_info(b, &bi) == 0);
    CHECK(ai.send_buffer_bytes == 32768 && bi.send_buffer_bytes == 262144);
    CHECK(ai.receive_buffer_bytes == 32768 && bi.receive_buffer_bytes == 262144);
    CHECK(ai.max_receive_message_size == 16384 && bi.max_receive_message_size == 131072);
    CHECK(bi.max_send_message_size == 16384);
    litewebrtc_p2p_channel_config channel;
    litewebrtc_p2p_channel_config_init(&channel);
    uint16_t id;
    CHECK(litewebrtc_p2p_channel_open(a, "control", &channel, &id) == 0);
    uint64_t deadline = litewebrtc_p2p_now() + 3000;
    while ((!left.channels || !right.channels) && litewebrtc_p2p_now() < deadline) CHECK(litewebrtc_p2p_poll(ctx, 1) == 0);
    CHECK(left.channels == 1 && right.channels == 1);
    CHECK(litewebrtc_p2p_set_buffered_low_threshold(a, 0) == 0);
    CHECK(litewebrtc_p2p_set_buffered_low_threshold(a, 32768) == LITEWEBRTC_P2P_INVALID);
    left.expected_size = right.expected_size = 12000;
    for (unsigned i = 0; i < 12000; ++i) left.expected[i] = right.expected[i] = (uint8_t)(i * 37);
    unsigned accepted = 0;
    for (;;) {
        int rc = litewebrtc_p2p_channel_send(a, id, 0, right.expected, 12000);
        if (rc == LITEWEBRTC_P2P_AGAIN) break;
        CHECK(rc == 0); CHECK(++accepted < 8);
    }
    CHECK(accepted == 2);
    CHECK(litewebrtc_p2p_get_data_info(a, &ai) == 0 && ai.buffered_bytes >= 24000);
    CHECK(litewebrtc_p2p_channel_send(b, right.id, 0, left.expected, 16385) == LITEWEBRTC_P2P_TOO_LARGE);
    deadline = litewebrtc_p2p_now() + 4000;
    while ((right.messages < accepted || !left.writable) && litewebrtc_p2p_now() < deadline) CHECK(litewebrtc_p2p_poll(ctx, 1) == 0);
    CHECK(right.messages == accepted && left.writable);
    CHECK(litewebrtc_p2p_get_data_info(a, &ai) == 0 && !ai.buffered_bytes);
    CHECK(litewebrtc_p2p_channel_close(a, id) == 0);
    deadline = litewebrtc_p2p_now() + 3000;
    while ((!left.closed || !right.closed) && litewebrtc_p2p_now() < deadline) CHECK(litewebrtc_p2p_poll(ctx, 1) == 0);
    CHECK(left.closed == 1 && right.closed == 1);
    CHECK(litewebrtc_p2p_channel_open(a, "control", &channel, &id) == 0);
    deadline = litewebrtc_p2p_now() + 3000;
    while ((left.channels < 2 || right.channels < 2) && litewebrtc_p2p_now() < deadline) CHECK(litewebrtc_p2p_poll(ctx, 1) == 0);
    CHECK(left.channels == 2 && right.channels == 2);
    cleanup(ctx, a, b);
    /* Large per-peer cap, with no global sysctl mutation between sessions. */
    litewebrtc_p2p_config_init(&config);
    config.max_message_size = 131072;
    config.sctp_send_buffer = config.sctp_recv_buffer = 262144;
    config.incoming_queue_packets = config.outgoing_queue_packets = 64;
    config.bind_address = "127.0.0.1";
    config.on_channel = channel_opened; config.on_message = received;
    config.user = &left;
    CHECK(litewebrtc_p2p_peer_create(ctx, &a, &config) == 0);
    config.user = &right;
    CHECK(litewebrtc_p2p_peer_create(ctx, &b, &config) == 0);
    left.channels = right.channels = left.messages = right.messages = 0;
    gathered(ctx, a, b); exchange(a, b, 0); connected(ctx, a, b);
    CHECK(litewebrtc_p2p_channel_open(a, "control", &channel, &id) == 0);
    deadline = litewebrtc_p2p_now() + 2000;
    while ((!left.channels || !right.channels) && litewebrtc_p2p_now() < deadline) CHECK(litewebrtc_p2p_poll(ctx, 1) == 0);
    CHECK(left.channels && right.channels);
    left.expected_size = right.expected_size = 131072;
    for (unsigned i = 0; i < 131072; ++i) left.expected[i] = right.expected[i] = (uint8_t)(i * 19);
    CHECK(litewebrtc_p2p_channel_send(a, id, 0, right.expected, 131072) == 0);
    deadline = litewebrtc_p2p_now() + 5000;
    while (!right.messages && litewebrtc_p2p_now() < deadline) CHECK(litewebrtc_p2p_poll(ctx, 1) == 0);
    CHECK(right.messages == 1);
    cleanup(ctx, a, b);
    puts("PASS independent SCTP budgets / 128KiB message / atomic backpressure / writable / stream reset and reopen");
}
#endif

#if LITEWEBRTC_MEDIA
static void codec_matrix(litewebrtc_p2p_context *ctx)
{
    const litewebrtc_p2p_codec audio_codecs[] = {LITEWEBRTC_P2P_OPUS, LITEWEBRTC_P2P_PCMA, LITEWEBRTC_P2P_PCMU};
    for (unsigned i = 0; i < 3; ++i) {
        result left = {0}, right = {0};
        litewebrtc_p2p_config config;
        litewebrtc_p2p_config_init(&config);
        config.audio = 1;
        config.media = i != 2;
        config.video_codec = i == 1 ? LITEWEBRTC_P2P_H265 : LITEWEBRTC_P2P_H264;
        config.audio_codec = audio_codecs[i];
        litewebrtc_p2p_peer *a = NULL, *b = NULL;
        config.user = &left;
        CHECK(litewebrtc_p2p_peer_create(ctx, &a, &config) == 0);
        config.user = &right;
        CHECK(litewebrtc_p2p_peer_create(ctx, &b, &config) == 0);
        exchange(a, b, 0);
        litewebrtc_p2p_media_info info;
        CHECK(litewebrtc_p2p_get_media_info(a, &info) == 0);
        CHECK(info.audio && info.video == config.media);
        CHECK(info.audio_codec == audio_codecs[i]);
        CHECK(info.video_codec == config.video_codec);
        CHECK(info.audio_payload_type == (i == 0 ? 111 : i == 1 ? 8 : 0));
        cleanup(ctx, a, b);
    }
    puts("PASS SDP H264/H265 + Opus/PCMA/PCMU + audio-only");
}

static void asymmetric_video(litewebrtc_p2p_context *ctx)
{
    result left = {0}, right = {0};
    litewebrtc_p2p_peer *app = NULL, *device = NULL;
    litewebrtc_p2p_config c; litewebrtc_p2p_config_init(&c);
    c.bind_address = "127.0.0.1";
    c.media = c.video_asymmetric = 1;
    c.video_codec = LITEWEBRTC_P2P_H264; c.video_receive_codec = LITEWEBRTC_P2P_H265;
    c.user = &left; c.on_packet = packet;
    CHECK(litewebrtc_p2p_peer_create(ctx, &app, &c) == 0);
    c.video_codec = LITEWEBRTC_P2P_H265; c.video_receive_codec = LITEWEBRTC_P2P_H264;
    c.user = &right;
    CHECK(litewebrtc_p2p_peer_create(ctx, &device, &c) == 0);
    gathered(ctx, app, device);
    char offer[LITEWEBRTC_P2P_MAX_SDP], answer[LITEWEBRTC_P2P_MAX_SDP], changed[LITEWEBRTC_P2P_MAX_SDP];
    CHECK(litewebrtc_p2p_get_local_description(app, LITEWEBRTC_P2P_OFFER, offer, sizeof(offer)) == 0);
    char *line = strstr(offer, "m=video "); CHECK(line);
    size_t at = (size_t)(line - offer);
    memcpy(changed, offer, at); changed[at] = 0;
    CHECK(strlen(offer) + 80 < sizeof(changed));
    /* Secondary application m-line may advertise distinct ICE credentials.
       The answer's BUNDLE tag selects the video m-line. */
    if (LITEWEBRTC_DATA_CHANNEL) {
        char *group = strstr(changed, "a=group:BUNDLE data video"); CHECK(group);
        memcpy(group + 15, "video data", 10);
    }
    strcpy(changed + at, line);
    if (LITEWEBRTC_DATA_CHANNEL) {
        char *section = strstr(changed, "m=application"); CHECK(section && section < changed + at);
        char *cred = strstr(section, "a=ice-ufrag:"); CHECK(cred && cred < changed + at);
        cred[12] = cred[12] == 'A' ? 'B' : 'A';
    }
    CHECK(litewebrtc_p2p_set_remote_description(device, LITEWEBRTC_P2P_OFFER, changed) == 0);
    CHECK(litewebrtc_p2p_get_local_description(device, LITEWEBRTC_P2P_ANSWER, answer, sizeof(answer)) == 0);
    CHECK(strstr(answer, "a=rtpmap:97 H265/90000") && strstr(answer, "a=rtpmap:96 H264/90000"));
    CHECK(litewebrtc_p2p_set_remote_description(app, LITEWEBRTC_P2P_ANSWER, answer) == 0);
    connected(ctx, app, device);
    CHECK(litewebrtc_p2p_get_local_description(device, LITEWEBRTC_P2P_ANSWER, answer, sizeof(answer)) == 0);
    litewebrtc_p2p_media_info info;
    CHECK(litewebrtc_p2p_get_media_info(device, &info) == 0);
    CHECK(info.video_direction == LITEWEBRTC_P2P_SENDRECV && info.video_payload_type == 97 && info.video_receive_payload_type == 96);
    uint8_t rtp[16] = {0x80, 96, 0, 1, 0, 0, 0, 1, 0, 0, 0, 7, 't','e','s','t'};
    CHECK(litewebrtc_p2p_send_packet(app, 0, rtp, sizeof(rtp)) == 0);
    rtp[1] = 97;
    CHECK(litewebrtc_p2p_send_packet(device, 0, rtp, sizeof(rtp)) == 0);
    uint64_t deadline = litewebrtc_p2p_now() + 1500;
    while ((!left.packets || !right.packets) && litewebrtc_p2p_now() < deadline) CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    CHECK(left.packets == 1 && right.packets == 1);
    cleanup(ctx, app, device);
    puts("PASS asymmetric H264/H265 payloads, reordered BUNDLE tag and secondary ICE credentials");
}
#endif

int main(void)
{
    juice_set_log_level(JUICE_LOG_LEVEL_WARN);
    litewebrtc_p2p_context *ctx = NULL, *second = NULL;
    CHECK(litewebrtc_p2p_context_create(&ctx) == 0);
    CHECK(litewebrtc_p2p_context_create(&second) == LITEWEBRTC_P2P_STATE);
    malformed(ctx);
#if LITEWEBRTC_DATA_CHANNEL
    configurable_data(ctx);
#endif
#if LITEWEBRTC_MEDIA
    codec_matrix(ctx);
    asymmetric_video(ctx);
#endif
    transport(ctx);
    authentication(ctx);
    int rc = LITEWEBRTC_P2P_AGAIN;
    for (unsigned i = 0; i < 100 && rc == LITEWEBRTC_P2P_AGAIN; ++i) {
        CHECK(litewebrtc_p2p_poll(ctx, 10) == 0);
        rc = litewebrtc_p2p_context_destroy(ctx);
    }
    CHECK(rc == 0);
    CHECK(litewebrtc_p2p_context_create(&ctx) == 0);
    CHECK(litewebrtc_p2p_context_destroy(ctx) == 0);
    printf("PASS %u checks; peer baseline=%zu bytes, context=%zu bytes (excluding dependency heap)\n",
           checks, sizeof(litewebrtc_p2p_peer), sizeof(litewebrtc_p2p_context));
    return 0;
}
