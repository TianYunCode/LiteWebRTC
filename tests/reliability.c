#define _POSIX_C_SOURCE 200809L
#include "internal.h"
#include "litewebrtc_rtp_tx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)

/* Per-peer admission: the library still encrypts and submits to ICE itself. */
static unsigned block_calls, retries, receiving, messages, channels;
static uint8_t blocked[1500]; static size_t blocked_size;
static int verify_retry;
static int admit(const litewebrtc_p2p_peer *peer, const void *data, size_t size, uint16_t hint, void *user)
{
    CHECK(peer && user == &block_calls && hint == 2);
    if (block_calls) {
        --block_calls;
        if (verify_retry && blocked_size) CHECK(size == blocked_size && !memcmp(blocked, data, size));
        memcpy(blocked, data, size); blocked_size = size; ++retries;
        return LITEWEBRTC_P2P_AGAIN;
    }
    if (verify_retry && blocked_size) {
        CHECK(size == blocked_size && !memcmp(blocked, data, size)); blocked_size = 0;
    }
    return 0;
}
static void packet(litewebrtc_p2p_peer *p, int rtcp, const void *data, size_t n, void *u)
{
    (void)p; (void)data; (void)u;
    CHECK(!rtcp && n >= 12); ++receiving;
}
static void channel(litewebrtc_p2p_peer *p, uint16_t id, const char *label, void *u)
{ (void)p; (void)id; (void)u; CHECK(!strcmp(label, "reliability")); ++channels; }
static void message(litewebrtc_p2p_peer *p, uint16_t id, int text, const void *data, size_t n, void *u)
{
    (void)p; (void)id; (void)u; CHECK(!text && n == 4096);
    const uint8_t *b = data;
    for (size_t i = 4; i < n; ++i) CHECK(b[i] == (uint8_t)(i * 31));
    uint32_t sequence; memcpy(&sequence, b, 4); CHECK(sequence == messages++);
}
static void wait_connected(litewebrtc_p2p_context *ctx, litewebrtc_p2p_peer *a, litewebrtc_p2p_peer *b)
{
    uint64_t end = litewebrtc_p2p_now() + 15000;
    while ((a->state != LITEWEBRTC_P2P_CONNECTED || b->state != LITEWEBRTC_P2P_CONNECTED) && litewebrtc_p2p_now() < end) {
        CHECK(a->state < LITEWEBRTC_P2P_FAILED && b->state < LITEWEBRTC_P2P_FAILED);
        CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    }
    CHECK(a->state == LITEWEBRTC_P2P_CONNECTED && b->state == LITEWEBRTC_P2P_CONNECTED);
}
static void create_pair(litewebrtc_p2p_context *ctx, litewebrtc_p2p_peer **a, litewebrtc_p2p_peer **b, int data)
{
    litewebrtc_p2p_config c; litewebrtc_p2p_config_init(&c);
    c.data_channels = data; c.media = !data; c.audio = 0; c.bind_address = "127.0.0.1";
    c.on_packet = packet; c.on_message = message; c.on_channel = channel;
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    /* Admission is set independently after peer_create; config ABI is unchanged. */
#else
    (void)admit;
#endif
    c.incoming_queue_packets = c.outgoing_queue_packets = 4;
    c.sctp_send_buffer = c.sctp_recv_buffer = 16384; c.max_message_size = 4096; c.buffered_low_threshold = 4096;
    if (c.media && !litewebrtc_p2p_codec_supported(c.video_codec)) return;
    CHECK(litewebrtc_p2p_peer_create(ctx, a, &c) == 0 && litewebrtc_p2p_peer_create(ctx, b, &c) == 0);
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    litewebrtc_p2p_datagram_admission admission = {admit, &block_calls, 2};
    CHECK(litewebrtc_p2p_set_datagram_admission(*a, &admission) == 0);
    CHECK(litewebrtc_p2p_set_datagram_admission(*b, &admission) == 0);
#endif
    CHECK(litewebrtc_p2p_gather(*a) == 0 && litewebrtc_p2p_gather(*b) == 0);
    uint64_t end = litewebrtc_p2p_now() + 4000;
    while ((!litewebrtc_p2p_gathering_done(*a) || !litewebrtc_p2p_gathering_done(*b)) && litewebrtc_p2p_now() < end)
        CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    char offer[LITEWEBRTC_P2P_MAX_SDP], answer[LITEWEBRTC_P2P_MAX_SDP];
    CHECK(litewebrtc_p2p_get_local_description(*a, LITEWEBRTC_P2P_OFFER, offer, sizeof(offer)) == 0);
    CHECK(litewebrtc_p2p_set_remote_description(*b, LITEWEBRTC_P2P_OFFER, offer) == 0);
    CHECK(litewebrtc_p2p_get_local_description(*b, LITEWEBRTC_P2P_ANSWER, answer, sizeof(answer)) == 0);
    CHECK(litewebrtc_p2p_set_remote_description(*a, LITEWEBRTC_P2P_ANSWER, answer) == 0);
    wait_connected(ctx, *a, *b);
}
#if LITEWEBRTC_HAS_RTP_TX
static int emit(const void *p, size_t n, void *u) { return litewebrtc_p2p_send_packet(u, 0, p, n); }
static int discard(void *u) { return litewebrtc_p2p_discard_pending_packet(u); }
#endif
static void backpressure(litewebrtc_p2p_context *ctx)
{
#if LITEWEBRTC_MEDIA
    litewebrtc_p2p_peer *a = NULL, *b = NULL;
    create_pair(ctx, &a, &b, 0); if (!a) return;
    uint8_t p[16] = {0x80, 96, 0, 1, 0, 0, 0, 1, 0, 0, 0, 7, 't','e','s','t'};
    receiving = retries = 0; verify_retry = 1; block_calls = 3; blocked_size = 0;
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    for (unsigned i = 0; i < 3; ++i) CHECK(litewebrtc_p2p_send_packet(a, 0, p, sizeof(p)) == LITEWEBRTC_P2P_AGAIN);
    CHECK(litewebrtc_p2p_send_packet(a, 0, p, sizeof(p)) == 0);
#else
    CHECK(litewebrtc_p2p_send_packet(a, 0, p, sizeof(p)) == 0);
#endif
    uint64_t end = litewebrtc_p2p_now() + 1000;
    while (!receiving && litewebrtc_p2p_now() < end) CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    if (!(receiving == 1 && retries == 3 && a->pending_media.length == 0))
        fprintf(stderr, "backpressure values receiving=%u retries=%u block=%u pending=%zu state=%d/%d\n",
            receiving, retries, block_calls, a->pending_media.length, a->state, b->state);
    CHECK(receiving == 1 && retries == 3 && a->pending_media.length == 0);
#else
    CHECK(receiving == 1 && !retries && !a->pending_media.length);
#endif
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    p[3] = 2; block_calls = 1;
    CHECK(litewebrtc_p2p_send_packet(a, 0, p, sizeof(p)) == LITEWEBRTC_P2P_AGAIN);
    litewebrtc_p2p_diagnostics pending_d;
    CHECK(litewebrtc_p2p_get_diagnostics(a, &pending_d) == (LITEWEBRTC_HAS_DIAGNOSTICS ? 0 : LITEWEBRTC_P2P_DISABLED));
#if LITEWEBRTC_HAS_DIAGNOSTICS
    CHECK(pending_d.media_pending_bytes == sizeof(p) + 10);
    CHECK(pending_d.last_error_stage == LITEWEBRTC_STAGE_NONE && pending_d.last_error == 0);
#endif
    CHECK(litewebrtc_p2p_discard_pending_packet(a) == 0);
    verify_retry = 0; blocked_size = 0;
    p[3] = 3; CHECK(litewebrtc_p2p_send_packet(a, 0, p, sizeof(p)) == 0);
    end = litewebrtc_p2p_now() + 1000;
    while (receiving < 2 && litewebrtc_p2p_now() < end) CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    CHECK(receiving == 2);
#endif
#if LITEWEBRTC_HAS_RTP_TX
    uint8_t data[2000]; memset(data, 0x55, sizeof(data));
    litewebrtc_p2p_codec codec = a->video_codec;
    if (codec == LITEWEBRTC_P2P_H264 || codec == LITEWEBRTC_P2P_H265) {
        memcpy(data, "\0\0\0\1", 4); data[4] = codec == LITEWEBRTC_P2P_H264 ? 0x65 : 0x26; data[5] = 1;
    }
    litewebrtc_rtp_sender s = {codec, 17, 100, 96, 300}; litewebrtc_rtp_tx *tx;
    CHECK(litewebrtc_rtp_tx_create(&tx, &s, sizeof(data)) == 0);
    CHECK(litewebrtc_rtp_tx_set_discard(tx, discard, a) == 0);
    CHECK(litewebrtc_rtp_tx_begin(tx, 123, data, sizeof(data), 0, 0) == 0);
    verify_retry = 1; block_calls = 2; blocked_size = 0;
    int rc = LITEWEBRTC_P2P_AGAIN;
    for (unsigned i = 0; rc == LITEWEBRTC_P2P_AGAIN && i < 50; ++i) {
        rc = litewebrtc_rtp_tx_pump(tx, i, 1, emit, a); CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    }
    CHECK(rc == 0);
    CHECK(litewebrtc_rtp_tx_begin(tx, 124, data, sizeof(data), 100, 1) == 0);
    block_calls = 1; blocked_size = 0;
    CHECK(litewebrtc_rtp_tx_pump(tx, 100, 1, emit, a) == LITEWEBRTC_P2P_AGAIN);
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    CHECK(a->pending_media.length);
#endif
    CHECK(litewebrtc_rtp_tx_pump(tx, 101, 1, emit, a) == LITEWEBRTC_P2P_TIMEOUT);
    CHECK(litewebrtc_rtp_tx_cancel(tx) == 0);
    CHECK(!a->pending_media.length);
    verify_retry = 0; blocked_size = 0;
    CHECK(litewebrtc_rtp_tx_begin(tx, 125, data, sizeof(data), 200, 0) == 0);
    rc = LITEWEBRTC_P2P_AGAIN;
    for (unsigned i = 0; rc == LITEWEBRTC_P2P_AGAIN && i < 50; ++i) {
        rc = litewebrtc_rtp_tx_pump(tx, 200 + i, 1, emit, a); CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    }
    CHECK(rc == 0); CHECK(litewebrtc_rtp_tx_destroy(tx) == 0);
#endif
    litewebrtc_p2p_diagnostics d;
    CHECK(litewebrtc_p2p_get_diagnostics(a, &d) == (LITEWEBRTC_HAS_DIAGNOSTICS ? 0 : LITEWEBRTC_P2P_DISABLED));
#if LITEWEBRTC_HAS_DIAGNOSTICS
    CHECK(d.media_packets_sent >= 1 && !d.media_pending_bytes);
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    CHECK(d.send_backpressure >= 4);
#endif
#endif
    CHECK(litewebrtc_p2p_peer_destroy(a) == 0 && litewebrtc_p2p_peer_destroy(b) == 0);
    verify_retry = 0; blocked_size = 0;
#else
    (void)ctx;
#endif
}
static void data_transfer(litewebrtc_p2p_context *ctx, int network)
{
#if LITEWEBRTC_DATA_CHANNEL
    litewebrtc_p2p_peer *a = NULL, *b = NULL; create_pair(ctx, &a, &b, 1);
    uint16_t id; litewebrtc_p2p_channel_config config; litewebrtc_p2p_channel_config_init(&config);
    channels = messages = 0;
    CHECK(litewebrtc_p2p_channel_open(a, "reliability", &config, &id) == 0);
    uint64_t end = litewebrtc_p2p_now() + 15000;
    while (channels < 2 && litewebrtc_p2p_now() < end) CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    CHECK(channels == 2);
    if (network) { puts("READY"); fflush(stdout); CHECK(getchar() == '\n'); }
    unsigned accepted = 0, again = 0; uint8_t data[4096];
    for (size_t i = 4; i < sizeof(data); ++i) data[i] = (uint8_t)(i * 31);
    end = litewebrtc_p2p_now() + 60000;
    while (messages < 64 && litewebrtc_p2p_now() < end) {
        for (unsigned burst = 0; accepted < 64 && burst < 8; ++burst) {
            memcpy(data, &accepted, 4);
            int rc = litewebrtc_p2p_channel_send(a, id, 0, data, sizeof(data));
            CHECK(rc == 0 || rc == LITEWEBRTC_P2P_AGAIN);
            if (!rc) ++accepted; else { ++again; break; }
        }
        CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
        litewebrtc_p2p_data_info info; CHECK(litewebrtc_p2p_get_data_info(a, &info) == 0);
        litewebrtc_p2p_stats sa, sb;
        CHECK(litewebrtc_p2p_get_stats(a, &sa) == 0 && litewebrtc_p2p_get_stats(b, &sb) == 0);
        CHECK(info.buffered_bytes <= 16384 && sa.queued_datagrams <= 4 && sb.queued_datagrams <= 4);
    }
    if (!(messages == 64 && accepted == 64 && again))
        fprintf(stderr, "reliable transfer accepted=%u delivered=%u AGAIN=%u\n", accepted, messages, again);
    CHECK(messages == 64 && accepted == 64 && again);
    litewebrtc_p2p_diagnostics d;
    CHECK(litewebrtc_p2p_get_diagnostics(a, &d) == (LITEWEBRTC_HAS_DIAGNOSTICS ? 0 : LITEWEBRTC_P2P_DISABLED));
#if LITEWEBRTC_HAS_DIAGNOSTICS
    CHECK(d.sctp_datagram_queue_bytes == 4 * sizeof(datagram));
    CHECK(d.incoming_queue_bytes == 4 * sizeof(datagram) && d.peer_bytes == sizeof(*a));
    CHECK(d.ice_state_name && !strcmp(d.ice_state_name, juice_state_to_string(juice_get_state(a->ice))));
#endif
    printf("PASS reliable 256KiB, accepted=%u delivered=%u backpressure=%u\n", accepted, messages, again);
    CHECK(litewebrtc_p2p_peer_destroy(a) == 0 && litewebrtc_p2p_peer_destroy(b) == 0);
#else
    (void)ctx; (void)network;
#endif
}
static void consent_timeout(litewebrtc_p2p_context *ctx)
{
#if LITEWEBRTC_MEDIA
    litewebrtc_p2p_peer *a = NULL, *b = NULL;
    create_pair(ctx, &a, &b, 0); CHECK(a && b);
    puts("READY"); fflush(stdout); CHECK(getchar() == '\n');
    uint64_t start = litewebrtc_p2p_now(), end = start + 45000;
    while (a->state < LITEWEBRTC_P2P_FAILED && litewebrtc_p2p_now() < end)
        CHECK(litewebrtc_p2p_poll(ctx, 10) == 0);
    uint64_t elapsed = litewebrtc_p2p_now() - start;
    CHECK(a->state == LITEWEBRTC_P2P_FAILED && elapsed >= 20000 && elapsed <= 45000);
    litewebrtc_p2p_diagnostics d;
    CHECK(litewebrtc_p2p_get_diagnostics(a, &d) == (LITEWEBRTC_HAS_DIAGNOSTICS ? 0 : LITEWEBRTC_P2P_DISABLED));
#if LITEWEBRTC_HAS_DIAGNOSTICS
    CHECK(d.last_error_stage == LITEWEBRTC_STAGE_ICE && d.last_error == LITEWEBRTC_P2P_SYSTEM);
    CHECK(d.state_changes == 3 && !d.media_pending_bytes && d.connect_duration_ms < 15000);
#endif
    printf("PASS libjuice consent timeout %llu ms, ICE failure preserved after close\n", (unsigned long long)elapsed);
    CHECK(litewebrtc_p2p_peer_destroy(a) == 0 && litewebrtc_p2p_peer_destroy(b) == 0);
#else
    (void)ctx; CHECK(0);
#endif
}
int main(int argc, char **argv)
{
    int network = argc == 2 && !strcmp(argv[1], "--network");
    int consent = argc == 2 && !strcmp(argv[1], "--consent");
    juice_set_log_level(JUICE_LOG_LEVEL_ERROR);
    litewebrtc_p2p_context *ctx = NULL;
    CHECK(litewebrtc_p2p_context_create(&ctx) == 0);
    if (consent) consent_timeout(ctx);
    else { if (!network) backpressure(ctx); data_transfer(ctx, network); }
    /* Repeated abrupt destruction, explicit close and fresh pairs: no implicit
     * reconnect/replay policy, use small fixed packet queues throughout. */
    if (!network && !consent) for (unsigned i = 0; i < 8; ++i) {
        litewebrtc_p2p_peer *a = NULL, *b = NULL;
        create_pair(ctx, &a, &b, LITEWEBRTC_DATA_CHANNEL);
        if (!a) break;
        CHECK(litewebrtc_p2p_peer_destroy(b) == 0);
        CHECK(litewebrtc_p2p_close(a) == 0 && litewebrtc_p2p_close(a) == 0);
        CHECK(litewebrtc_p2p_peer_destroy(a) == 0);
    }
    int rc = LITEWEBRTC_P2P_AGAIN; uint64_t end = litewebrtc_p2p_now() + 3000;
    while (rc == LITEWEBRTC_P2P_AGAIN && litewebrtc_p2p_now() < end) {
        rc = litewebrtc_p2p_context_destroy(ctx);
        if (rc == LITEWEBRTC_P2P_AGAIN) CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    }
    CHECK(rc == 0); puts("PASS reliability lifecycle and bounded queues"); return 0;
}
