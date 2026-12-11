#include "litewebrtc_rtp_tx.h"
#include "litewebrtc_features.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef struct {
    uint8_t packets[128][1500], retry[1500]; size_t lengths[128], retry_size;
    unsigned count, attempts, frames; int blocked, inject, error;
    const uint8_t *frame; size_t frame_size; litewebrtc_rtp_tx *tx;
    int discard_calls, discard_again, discard_error;
} fixture;
static int discard_transport(void *user)
{
    fixture *f = user; ++f->discard_calls;
    CHECK(litewebrtc_rtp_tx_cancel(f->tx) == LITEWEBRTC_P2P_STATE);
    CHECK(litewebrtc_rtp_tx_destroy(f->tx) == LITEWEBRTC_P2P_STATE);
    if (f->discard_again) { f->discard_again = 0; return LITEWEBRTC_P2P_AGAIN; }
    if (f->discard_error) return f->discard_error;
    f->blocked = 0; f->retry_size = 0; return 0;
}
static int collect(const void *p, size_t n, void *user)
{
    fixture *f = user;
    CHECK(n <= 1500 && f->count < 128);
    memcpy(f->packets[f->count], p, n); f->lengths[f->count++] = n; return 0;
}
static int congested(const void *p, size_t n, void *user)
{
    fixture *f = user;
    ++f->attempts;
    if (f->tx) {
        CHECK(litewebrtc_rtp_tx_cancel(f->tx) == LITEWEBRTC_P2P_STATE);
        CHECK(litewebrtc_rtp_tx_destroy(f->tx) == LITEWEBRTC_P2P_STATE);
    }
    if (f->blocked) {
        CHECK(n == f->retry_size && !memcmp(p, f->retry, n)); f->blocked = 0;
    } else if (f->inject && f->count % 3 == 0) {
        memcpy(f->retry, p, n); f->retry_size = n; f->blocked = 1; return LITEWEBRTC_P2P_AGAIN;
    }
    if (f->error) return LITEWEBRTC_P2P_SYSTEM;
    return collect(p, n, user);
}
static void frame(const void *p, size_t n, uint32_t ts, void *user)
{
    fixture *f = user;
    CHECK(ts == 1234 && n == f->frame_size && !memcmp(p, f->frame, n)); ++f->frames;
}
static void one(litewebrtc_p2p_codec codec)
{
    if (!litewebrtc_p2p_codec_supported(codec)) return;
    uint8_t data[7000]; memset(data, 0x55, sizeof(data));
    int video = codec == LITEWEBRTC_P2P_H264 || codec == LITEWEBRTC_P2P_H265 || codec == LITEWEBRTC_P2P_VP8;
    size_t n = video ? sizeof(data) : 100;
    if (codec == LITEWEBRTC_P2P_H264 || codec == LITEWEBRTC_P2P_H265) {
        memcpy(data, "\0\0\0\1", 4); data[4] = codec == LITEWEBRTC_P2P_H264 ? 0x65 : 0x26; data[5] = 1;
        /* Exercise multiple NALs, short NAL + FU chain + trailing zeros. */
        memcpy(data + 40, "\0\0\1", 3); data[43] = data[4]; data[44] = 1;
        data[n - 1] = data[n - 2] = 0;
    }
    fixture reference = {0}, actual = {0};
    litewebrtc_rtp_sender sender = {codec, 7, 65530, 96, 200};
    CHECK(litewebrtc_rtp_packetize(&sender, 1234, data, n, collect, &reference) == 0);
    sender.sequence = 65530;
    CHECK(litewebrtc_rtp_tx_create(&actual.tx, &sender, sizeof(data)) == 0);
    CHECK(litewebrtc_rtp_tx_set_discard(actual.tx, discard_transport, &actual) == 0);
    CHECK(litewebrtc_rtp_tx_begin(actual.tx, 1234, data, n, 100, 1000) == 0);
    CHECK(litewebrtc_rtp_tx_begin(actual.tx, 1, data, n, 100, 0) == LITEWEBRTC_P2P_AGAIN);
    CHECK(litewebrtc_rtp_tx_destroy(actual.tx) == LITEWEBRTC_P2P_STATE);
    actual.inject = 1;
    int rc = LITEWEBRTC_P2P_AGAIN; unsigned calls = 0;
    while (rc == LITEWEBRTC_P2P_AGAIN && calls < 200) { ++calls; rc = litewebrtc_rtp_tx_pump(actual.tx, 101 + calls, 2, congested, &actual); }
    CHECK(rc == 0 && calls < 200 && actual.count == reference.count);
    for (unsigned i = 0; i < actual.count; ++i)
        CHECK(actual.lengths[i] == reference.lengths[i] && !memcmp(actual.packets[i], reference.packets[i], actual.lengths[i]));
    litewebrtc_rtp_tx_info info;
    CHECK(litewebrtc_rtp_tx_get_info(actual.tx, &info) == 0);
    CHECK(!info.active && !info.borrowed_frame_bytes && !info.pending_packet_bytes && info.frames_completed == 1);
    CHECK(info.next_sequence == (uint16_t)(sender.sequence + actual.count) && info.allocation_bytes < 2048);
    CHECK(info.backpressure_events > 0);
    if (codec == LITEWEBRTC_P2P_H264 || codec == LITEWEBRTC_P2P_H265 || codec == LITEWEBRTC_P2P_VP8) {
        actual.inject = actual.error = 0; actual.retry_size = 0;
        CHECK(litewebrtc_rtp_tx_begin(actual.tx, 1300, data, n, 500, 5) == 0);
        litewebrtc_rtp_tx_info pending;
        CHECK(litewebrtc_rtp_tx_get_info(actual.tx, &pending) == 0 && pending.pending_packet_bytes == 0);
        CHECK(litewebrtc_rtp_tx_pump(actual.tx, 505, 1, collect, &actual) == LITEWEBRTC_P2P_TIMEOUT);
        CHECK(litewebrtc_rtp_tx_get_info(actual.tx, &info) == 0 && !info.active);
        CHECK(litewebrtc_rtp_tx_cancel(actual.tx) == 0);
    }
    printf("codec %d resumable state=%zu bytes, frame=%zu bytes borrowed, packets=%u\n", codec, info.allocation_bytes, n, actual.count);
    if (codec == LITEWEBRTC_P2P_VP8 || !video) {
        litewebrtc_rtp_receiver *r;
        actual.frame = data; actual.frame_size = n;
        CHECK(litewebrtc_rtp_receiver_create(&r, codec, 96, sizeof(data), frame, &actual) == 0);
        for (unsigned i = 0; i < actual.count; ++i) CHECK(litewebrtc_rtp_push(r, actual.packets[i], actual.lengths[i]) == 0);
        CHECK(actual.frames == 1); litewebrtc_rtp_receiver_destroy(r);
    }
    CHECK(litewebrtc_rtp_tx_begin(actual.tx, 1234, data, n, 1000, 5) == 0);
    actual.inject = 0; actual.blocked = 0; actual.error = 0; actual.retry_size = 0;
    CHECK(litewebrtc_rtp_tx_pump(actual.tx, 1005, 1, congested, &actual) == LITEWEBRTC_P2P_TIMEOUT);
    CHECK(litewebrtc_rtp_tx_cancel(actual.tx) == 0);
    CHECK(litewebrtc_rtp_tx_begin(actual.tx, 1234, data, n, 2000, 0) == 0);
    actual.inject = 0; actual.error = 1;
    CHECK(litewebrtc_rtp_tx_pump(actual.tx, 1999, 1, congested, &actual) == LITEWEBRTC_P2P_INVALID);
    CHECK(litewebrtc_rtp_tx_get_info(actual.tx, &info) == 0);
    uint16_t sequence = info.next_sequence;
    CHECK(litewebrtc_rtp_tx_pump(actual.tx, 2000, 1, congested, &actual) == LITEWEBRTC_P2P_SYSTEM);
    CHECK(litewebrtc_rtp_tx_get_info(actual.tx, &info) == 0 && !info.active && !info.pending_packet_bytes);
    CHECK(litewebrtc_rtp_tx_cancel(actual.tx) == 0);
    CHECK(litewebrtc_rtp_tx_get_info(actual.tx, &info) == 0 && info.next_sequence == (uint16_t)(sequence + 1));
    CHECK(actual.discard_calls == 1);
    /* Timeout with a lower-layer packet: failed discard must retain every
     * byte/sequence; the next attempt synchronously retracts it once. */
    actual.error = 0; actual.inject = 1; actual.count = 0;
    CHECK(litewebrtc_rtp_tx_begin(actual.tx, 1234, data, n, 3000, 5) == 0);
    CHECK(litewebrtc_rtp_tx_pump(actual.tx, 3000, 1, congested, &actual) == LITEWEBRTC_P2P_AGAIN);
    CHECK(litewebrtc_rtp_tx_get_info(actual.tx, &info) == 0 && info.pending_packet_bytes);
    sequence = info.next_sequence;
    actual.discard_again = 1;
    CHECK(litewebrtc_rtp_tx_pump(actual.tx, 3005, 1, congested, &actual) == LITEWEBRTC_P2P_AGAIN);
    CHECK(litewebrtc_rtp_tx_get_info(actual.tx, &info) == 0 && info.active && info.pending_packet_bytes && info.next_sequence == sequence);
    CHECK(litewebrtc_rtp_tx_destroy(actual.tx) == LITEWEBRTC_P2P_STATE);
    CHECK(litewebrtc_rtp_tx_pump(actual.tx, 3006, 1, congested, &actual) == LITEWEBRTC_P2P_TIMEOUT);
    CHECK(litewebrtc_rtp_tx_get_info(actual.tx, &info) == 0 && !info.active && !info.pending_packet_bytes && info.next_sequence == (uint16_t)(sequence + 1));
    CHECK(litewebrtc_rtp_tx_set_discard(actual.tx, NULL, NULL) == 0);
    actual.inject = 1; actual.count = 0;
    CHECK(litewebrtc_rtp_tx_begin(actual.tx, 1234, data, n, 4000, 1) == 0);
    CHECK(litewebrtc_rtp_tx_pump(actual.tx, 4000, 1, congested, &actual) == LITEWEBRTC_P2P_AGAIN);
    CHECK(litewebrtc_rtp_tx_get_info(actual.tx, &info) == 0);
    sequence = info.next_sequence;
    CHECK(litewebrtc_rtp_tx_pump(actual.tx, 4001, 1, congested, &actual) == LITEWEBRTC_P2P_STATE);
    CHECK(litewebrtc_rtp_tx_cancel(actual.tx) == LITEWEBRTC_P2P_STATE);
    CHECK(litewebrtc_rtp_tx_get_info(actual.tx, &info) == 0 && info.active && info.next_sequence == sequence);
    /* A missing hook can be attached while blocked, without changing emit
     * state or releasing the frame. Removing/replacing one is idle-only. */
    CHECK(litewebrtc_rtp_tx_set_discard(actual.tx, discard_transport, &actual) == 0);
    CHECK(litewebrtc_rtp_tx_cancel(actual.tx) == 0);
    /* Fatal emit plus failed discard: future pump retries cleanup ONLY. */
    actual.count = actual.blocked = actual.inject = 0; actual.error = 1;
    CHECK(litewebrtc_rtp_tx_begin(actual.tx, 1234, data, n, 5000, 0) == 0);
    actual.discard_again = 1;
    unsigned attempts = actual.attempts;
    CHECK(litewebrtc_rtp_tx_pump(actual.tx, 5000, 1, congested, &actual) == LITEWEBRTC_P2P_AGAIN);
    CHECK(actual.attempts == attempts + 1);
    CHECK(litewebrtc_rtp_tx_get_info(actual.tx, &info) == 0 && info.active);
    sequence = info.next_sequence;
    CHECK(litewebrtc_rtp_tx_pump(actual.tx, 5001, 1, congested, &actual) == LITEWEBRTC_P2P_SYSTEM);
    CHECK(actual.attempts == attempts + 1);
    CHECK(litewebrtc_rtp_tx_get_info(actual.tx, &info) == 0 && !info.active && info.next_sequence == (uint16_t)(sequence + 1));
    CHECK(litewebrtc_rtp_tx_destroy(actual.tx) == 0);
}
int main(void)
{
    CHECK(litewebrtc_rtp_tx_supported() == LITEWEBRTC_HAS_RTP_TX);
    if (!litewebrtc_rtp_tx_supported()) {
        litewebrtc_rtp_tx *t = NULL; litewebrtc_rtp_sender s = {0};
        CHECK(litewebrtc_rtp_tx_create(&t, &s, 1) == LITEWEBRTC_P2P_DISABLED && !t);
        puts("PASS optional TX disabled"); return 0;
    }
    for (unsigned c = 0; c < LITEWEBRTC_P2P_CODEC_COUNT; ++c) one((litewebrtc_p2p_codec)c);
    puts("PASS bounded resumable TX, retry identity, budget, expiry, cancel, sequence wrap, reentrancy"); return 0;
}
