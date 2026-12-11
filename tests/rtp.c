#include "litewebrtc_rtp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef struct {
    uint8_t packet[128][1500];
    size_t length[128];
    unsigned count, frames;
    uint8_t expected[8192];
    size_t expected_size;
} fixture;

static int collect(const void *data, size_t n, void *user)
{
    fixture *f = user;
    CHECK(f->count < 128 && n <= 1500);
    memcpy(f->packet[f->count], data, n); f->length[f->count++] = n;
    return 0;
}

static void frame(const void *data, size_t n, uint32_t ts, void *user)
{
    fixture *f = user;
    CHECK(ts == 12345 || ts == 12346);
    CHECK(n == f->expected_size && !memcmp(data, f->expected, n));
    f->frames++;
}

static void roundtrip(litewebrtc_p2p_codec codec)
{
    fixture f = {0};
    int video = codec <= LITEWEBRTC_P2P_H265 || codec == LITEWEBRTC_P2P_VP8;
    f.expected_size = video ? 7000 : 600;
    memset(f.expected, 0x55, f.expected_size);
    if (codec <= LITEWEBRTC_P2P_H265) {
        memcpy(f.expected, "\0\0\0\1", 4);
        f.expected[4] = codec == LITEWEBRTC_P2P_H264 ? 0x65 : 0x26;
        f.expected[5] = codec == LITEWEBRTC_P2P_H264 ? 0x55 : 1;
    }
    litewebrtc_rtp_sender s = {codec, 123, 65530, 96, 200};
    if (!video) s.max_packet_size = 1200;
    CHECK(litewebrtc_rtp_packetize(&s, 12345, f.expected, f.expected_size, collect, &f) == 0);
    CHECK(f.count == (video ? 38u : 1u));
    litewebrtc_rtp_receiver *r;
    CHECK(litewebrtc_rtp_receiver_create(&r, codec, 96, 8192, frame, &f) == 0);
    for (unsigned i = 0; i < f.count; ++i) {
        CHECK(litewebrtc_rtp_push(r, f.packet[i], f.length[i]) == 0);
        CHECK(litewebrtc_rtp_push(r, f.packet[i], f.length[i]) == 0); /* duplicates */
    }
    CHECK(f.frames == 1);
    litewebrtc_rtp_receiver_destroy(r);
    CHECK(litewebrtc_rtp_receiver_create(&r, codec, 96, 64, frame, &f) == 0);
    CHECK(litewebrtc_rtp_push(r, f.packet[0], f.length[0]) == LITEWEBRTC_P2P_TOO_LARGE);
    litewebrtc_rtp_receiver_destroy(r);
    if (video) {
        CHECK(litewebrtc_rtp_receiver_create(&r, codec, 96, 8192, frame, &f) == 0);
        unsigned before = f.frames;
        for (unsigned i = 0; i < f.count; ++i) if (i != 2) CHECK(litewebrtc_rtp_push(r, f.packet[i], f.length[i]) == 0);
        CHECK(f.frames == before); /* drop incomplete AU */
        f.count = 0;
        CHECK(litewebrtc_rtp_packetize(&s, 12346, f.expected, f.expected_size, collect, &f) == 0);
        for (unsigned i = 0; i < f.count; ++i) CHECK(litewebrtc_rtp_push(r, f.packet[i], f.length[i]) == 0);
        CHECK(f.frames == before + 1); /* next timestamp recovers */
        litewebrtc_rtp_receiver_destroy(r);
    }
}

static void ignore_frame(const void *p, size_t n, uint32_t ts, void *u)
{ (void)p; (void)n; (void)ts; (void)u; }

static void vp8_descriptors(void)
{
    if (!litewebrtc_p2p_codec_supported(LITEWEBRTC_P2P_VP8)) return;
    fixture f = {0}; memcpy(f.expected, "frame", 5); f.expected_size = 5;
    /* X + S, all I/L/T/K flags, 15-bit PictureID, TL0PICIDX and T/K byte. */
    uint8_t packet[] = {0x80, 0xe0, 0, 1, 0, 0, 0x30, 0x39, 0, 0, 0, 7,
        0x90, 0xf0, 0x80, 1, 2, 3, 'f', 'r', 'a', 'm', 'e'};
    litewebrtc_rtp_receiver *r;
    CHECK(litewebrtc_rtp_receiver_create(&r, LITEWEBRTC_P2P_VP8, 96, 1024, frame, &f) == 0);
    CHECK(litewebrtc_rtp_push(r, packet, sizeof(packet)) == 0 && f.frames == 1);
    litewebrtc_rtp_receiver_destroy(r);
    for (size_t n = 12; n < 19; ++n) {
        CHECK(litewebrtc_rtp_receiver_create(&r, LITEWEBRTC_P2P_VP8, 96, 1024, ignore_frame, NULL) == 0);
        CHECK(litewebrtc_rtp_push(r, packet, n) == LITEWEBRTC_P2P_PROTOCOL);
        litewebrtc_rtp_receiver_destroy(r);
    }
    CHECK(litewebrtc_rtp_receiver_create(&r, LITEWEBRTC_P2P_VP8, 96, 1024, ignore_frame, NULL) == 0);
    packet[12] = 0; /* missing first-partition start */
    CHECK(litewebrtc_rtp_push(r, packet, sizeof(packet)) == LITEWEBRTC_P2P_PROTOCOL);
    litewebrtc_rtp_receiver_destroy(r);
}

static void corpus(void)
{
    fixture f = {0};
    uint8_t input[512]; unsigned seed = 12345;
    for (unsigned i = 0; i < 6000; ++i) {
        size_t n = i % sizeof(input);
        for (size_t j = 0; j < n; ++j) { seed = seed * 1664525 + 1013904223; input[j] = (uint8_t)(seed >> 24); }
        if (n >= 12) { input[0] = (uint8_t)(0x80 | (input[0] & 63)); input[1] = 96; }
        litewebrtc_rtp_receiver *r;
        litewebrtc_p2p_codec codec = (litewebrtc_p2p_codec)(i % LITEWEBRTC_P2P_CODEC_COUNT);
        if (!litewebrtc_p2p_codec_supported(codec)) continue;
        CHECK(litewebrtc_rtp_receiver_create(&r, codec, 96, 1024, ignore_frame, &f) == 0);
        (void)litewebrtc_rtp_push(r, input, n);
        litewebrtc_rtp_receiver_destroy(r);
    }
}

int main(void)
{
    for (litewebrtc_p2p_codec c = LITEWEBRTC_P2P_H264; c < LITEWEBRTC_P2P_CODEC_COUNT; ++c) {
        if (litewebrtc_p2p_codec_supported(c)) roundtrip(c);
        else {
            litewebrtc_rtp_receiver *r = NULL;
            CHECK(litewebrtc_rtp_receiver_create(&r, c, 96, 1024, ignore_frame, NULL) == LITEWEBRTC_P2P_DISABLED && !r);
            litewebrtc_rtp_sender s = {c, 1, 1, 96, 1200}; fixture f = {0};
            CHECK(litewebrtc_rtp_packetize(&s, 0, "x", 1, collect, &f) == LITEWEBRTC_P2P_DISABLED && !f.count);
        }
    }
    uint8_t rtcp[64];
    CHECK(litewebrtc_rtcp_pli(rtcp, sizeof(rtcp), 1, 2) == 12);
    CHECK(!memcmp(rtcp, "\x81\xce\0\2\0\0\0\1\0\0\0\2", 12));
    litewebrtc_rtcp_loss loss = {65530, 3};
    CHECK(litewebrtc_rtcp_nack(rtcp, sizeof(rtcp), 1, 2, &loss, 1) == 16);
    CHECK(!memcmp(rtcp, "\x81\xcd\0\3\0\0\0\1\0\0\0\2\xff\xfa\0\3", 16));
    CHECK(litewebrtc_rtcp_nack(rtcp, 12, 1, 2, &loss, 1) == LITEWEBRTC_P2P_INVALID);
    CHECK(litewebrtc_rtcp_sr(rtcp, sizeof(rtcp), 1, 2, 3, 4, 5, 6) == 28);
    CHECK(!memcmp(rtcp, "\x80\xc8\0\6\0\0\0\1\0\0\0\2\0\0\0\3\0\0\0\4\0\0\0\5\0\0\0\6", 28));
    corpus();
    vp8_descriptors();
    puts("PASS enabled H264/H265/VP8/Opus/G711 + wraparound + duplicate/loss recovery + bounds + RTCP vectors + malformed corpus");
    return 0;
}
