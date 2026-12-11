#define _POSIX_C_SOURCE 200809L
#include "litewebrtc_p2p.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct { uint16_t channel; int open; uint64_t bytes; } endpoint;
static unsigned char block[16384];

static uint64_t now(void)
{
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}
static void opened(litewebrtc_p2p_peer *p, uint16_t id, const char *label, void *user)
{ (void)p; (void)label; endpoint *e = user; e->channel = id; e->open = 1; }
static void message(litewebrtc_p2p_peer *p, uint16_t id, int text, const void *data, size_t size, void *user)
{
    (void)p; (void)id; (void)text;
    endpoint *e = user;
    if (size != sizeof(block) || memcmp(data, block, size)) abort();
    e->bytes += size;
}

int main(int argc, char **argv)
{
    unsigned long count = argc > 1 ? strtoul(argv[1], NULL, 10) : 128;
    if (!count || count > 65536) return 1;
    for (size_t i = 0; i < sizeof(block); ++i) block[i] = (unsigned char)(i * 37);
    litewebrtc_p2p_context *ctx = NULL; litewebrtc_p2p_peer *a = NULL, *b = NULL;
    endpoint left = {0}, right = {0};
    litewebrtc_p2p_config config; litewebrtc_p2p_config_init(&config);
    config.bind_address = "127.0.0.1"; config.media = config.audio = 0;
    config.sctp_send_buffer = config.sctp_recv_buffer = 256 * 1024;
    config.incoming_queue_packets = config.outgoing_queue_packets = 64;
    config.on_channel = opened; config.on_message = message;
    int rc = litewebrtc_p2p_context_create(&ctx);
    config.user = &left;
    if (!rc) rc = litewebrtc_p2p_peer_create(ctx, &a, &config);
    config.user = &right;
    if (!rc) rc = litewebrtc_p2p_peer_create(ctx, &b, &config);
    if (!rc) rc = litewebrtc_p2p_gather(a);
    if (!rc) rc = litewebrtc_p2p_gather(b);
    uint64_t deadline = now() + 10000;
    while (!rc && (!litewebrtc_p2p_gathering_done(a) || !litewebrtc_p2p_gathering_done(b)) && now() < deadline)
        rc = litewebrtc_p2p_poll(ctx, 1);
    char sdp[LITEWEBRTC_P2P_MAX_SDP];
    if (!rc) rc = litewebrtc_p2p_get_local_description(a, LITEWEBRTC_P2P_OFFER, sdp, sizeof(sdp));
    if (!rc) rc = litewebrtc_p2p_set_remote_description(b, LITEWEBRTC_P2P_OFFER, sdp);
    if (!rc) rc = litewebrtc_p2p_get_local_description(b, LITEWEBRTC_P2P_ANSWER, sdp, sizeof(sdp));
    if (!rc) rc = litewebrtc_p2p_set_remote_description(a, LITEWEBRTC_P2P_ANSWER, sdp);
    while (!rc && (litewebrtc_p2p_get_state(a) != LITEWEBRTC_P2P_CONNECTED || litewebrtc_p2p_get_state(b) != LITEWEBRTC_P2P_CONNECTED) && now() < deadline)
        rc = litewebrtc_p2p_poll(ctx, 1);
    litewebrtc_p2p_channel_config channel; litewebrtc_p2p_channel_config_init(&channel);
    uint16_t id;
    if (!rc) rc = litewebrtc_p2p_channel_open(a, "bulk", &channel, &id);
    uint64_t expected = count * sizeof(block), sent = 0, retries = 0, started = now();
    deadline = started + 30000;
    while (!rc && right.bytes < expected && now() < deadline) {
        if (left.open && sent < expected) {
            int send = litewebrtc_p2p_channel_send(a, left.channel, 0, block, sizeof(block));
            if (!send) sent += sizeof(block);
            else if (send == LITEWEBRTC_P2P_AGAIN) retries++;
            else rc = send;
        }
        if (!rc) rc = litewebrtc_p2p_poll(ctx, 1);
        if (litewebrtc_p2p_get_state(a) == LITEWEBRTC_P2P_FAILED || litewebrtc_p2p_get_state(b) == LITEWEBRTC_P2P_FAILED) rc = LITEWEBRTC_P2P_SYSTEM;
    }
    printf("bulk: received=%llu sent=%llu backpressure=%llu elapsed_ms=%llu\n",
           (unsigned long long)right.bytes, (unsigned long long)sent,
           (unsigned long long)retries, (unsigned long long)(now() - started));
    if (a) litewebrtc_p2p_peer_destroy(a);
    if (b) litewebrtc_p2p_peer_destroy(b);
    if (ctx) {
        int cleanup = LITEWEBRTC_P2P_AGAIN;
        for (unsigned i=0; i<100 && cleanup==LITEWEBRTC_P2P_AGAIN; ++i) {
            litewebrtc_p2p_poll(ctx, 1); cleanup = litewebrtc_p2p_context_destroy(ctx);
        }
        if (cleanup && !rc) rc = cleanup;
    }
    return rc || right.bytes != expected;
}
