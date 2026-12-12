#define _POSIX_C_SOURCE 200809L
#include "litewebrtc_p2p.h"
#include "litewebrtc_features.h"
#include "litewebrtc_diagnostics.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)
static const int built[] = {LITEWEBRTC_HAS_H264, LITEWEBRTC_HAS_H265, LITEWEBRTC_HAS_OPUS,
    LITEWEBRTC_HAS_PCMA, LITEWEBRTC_HAS_PCMU, LITEWEBRTC_HAS_VP8, LITEWEBRTC_HAS_G722};

static int video(litewebrtc_p2p_codec c)
{ return c == LITEWEBRTC_P2P_H264 || c == LITEWEBRTC_P2P_H265 || c == LITEWEBRTC_P2P_VP8; }
static uint64_t now(void)
{
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}
static void received(litewebrtc_p2p_peer *p, int rtcp, const void *data, size_t n, void *user)
{
    (void)p; CHECK(!rtcp && n == 16 && !memcmp((const uint8_t *)data + 12, "test", 4));
    ++*(unsigned *)user;
}

static void replace(char *s, size_t cap, const char *from, const char *to)
{
    char *at = strstr(s, from); CHECK(at);
    size_t a = strlen(from), b = strlen(to), n = strlen(s);
    CHECK(n + b - a < cap);
    memmove(at + b, at + a, strlen(at + a) + 1); memcpy(at, to, b);
}

static void capabilities(void)
{
    CHECK(LITEWEBRTC_P2P_H264 == 0 && LITEWEBRTC_P2P_H265 == 1 && LITEWEBRTC_P2P_OPUS == 2 &&
        LITEWEBRTC_P2P_PCMA == 3 && LITEWEBRTC_P2P_PCMU == 4 && LITEWEBRTC_P2P_VP8 == 5 && LITEWEBRTC_P2P_G722 == 6);
    for (unsigned c = 0; c < LITEWEBRTC_P2P_CODEC_COUNT; ++c) {
        litewebrtc_p2p_codec_info info;
        CHECK(litewebrtc_p2p_codec_supported((litewebrtc_p2p_codec)c) == built[c]);
        memset(&info, 0xff, sizeof(info));
        int rc = litewebrtc_p2p_get_codec_info((litewebrtc_p2p_codec)c, &info);
        CHECK(rc == (built[c] ? 0 : LITEWEBRTC_P2P_DISABLED));
        if (built[c]) CHECK(info.name && info.video == video((litewebrtc_p2p_codec)c) &&
            info.clock_rate == (info.video ? 90000u : c == LITEWEBRTC_P2P_OPUS ? 48000u : 8000u));
        else CHECK(!info.name && !info.clock_rate && !info.channels);
    }
    litewebrtc_p2p_codec_info info;
    CHECK(!litewebrtc_p2p_codec_supported((litewebrtc_p2p_codec)-1));
    CHECK(litewebrtc_p2p_get_codec_info((litewebrtc_p2p_codec)100, &info) == LITEWEBRTC_P2P_INVALID);
}

static void singleton(litewebrtc_p2p_context *ctx, litewebrtc_p2p_codec codec)
{
    litewebrtc_p2p_config c; litewebrtc_p2p_config_init(&c);
    c.data_channels = 0; c.media = video(codec); c.audio = !c.media;
    unsigned packets = 0;
    c.bind_address = "127.0.0.1"; c.on_packet = received; c.user = &packets;
    if (video(codec)) c.video_codec = codec;
    else {
        c.audio_codec = codec;
        if (codec != LITEWEBRTC_P2P_OPUS) { c.audio_codec_count = 1; c.audio_codecs[0] = codec; }
    }
    litewebrtc_p2p_peer *a = NULL, *b = NULL;
    int rc = litewebrtc_p2p_peer_create(ctx, &a, &c);
    CHECK(rc == (built[codec] ? 0 : LITEWEBRTC_P2P_DISABLED));
    if (!built[codec]) { CHECK(!a); return; }
    CHECK(litewebrtc_p2p_peer_create(ctx, &b, &c) == 0);
    CHECK(litewebrtc_p2p_gather(a) == 0 && litewebrtc_p2p_gather(b) == 0);
    uint64_t deadline = now() + 4000;
    while ((!litewebrtc_p2p_gathering_done(a) || !litewebrtc_p2p_gathering_done(b)) && now() < deadline)
        CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    CHECK(litewebrtc_p2p_gathering_done(a) && litewebrtc_p2p_gathering_done(b));
    char offer[LITEWEBRTC_P2P_MAX_SDP], answer[LITEWEBRTC_P2P_MAX_SDP];
    CHECK(litewebrtc_p2p_get_local_description(a, LITEWEBRTC_P2P_OFFER, offer, sizeof(offer)) == 0);
    if (!video(codec) && codec != LITEWEBRTC_P2P_OPUS) {
        /* These RFC 3551 static payloads also work without rtpmap. */
        char *map = strstr(offer, "a=rtpmap:"); CHECK(map);
        char *end = strstr(map, "\r\n"); CHECK(end);
        memmove(map, end + 2, strlen(end + 2) + 1);
    }
    CHECK(litewebrtc_p2p_set_remote_description(b, LITEWEBRTC_P2P_OFFER, offer) == 0);
    CHECK(litewebrtc_p2p_get_local_description(b, LITEWEBRTC_P2P_ANSWER, answer, sizeof(answer)) == 0);
    CHECK(litewebrtc_p2p_set_remote_description(a, LITEWEBRTC_P2P_ANSWER, answer) == 0);
    litewebrtc_p2p_media_info info;
    CHECK(litewebrtc_p2p_get_media_info(a, &info) == 0);
    CHECK((video(codec) ? info.video_codec : info.audio_codec) == codec);
    deadline = now() + 4000;
    while ((litewebrtc_p2p_get_state(a) != LITEWEBRTC_P2P_CONNECTED || litewebrtc_p2p_get_state(b) != LITEWEBRTC_P2P_CONNECTED) && now() < deadline)
        CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    CHECK(litewebrtc_p2p_get_state(a) == LITEWEBRTC_P2P_CONNECTED && litewebrtc_p2p_get_state(b) == LITEWEBRTC_P2P_CONNECTED);
    uint8_t rtp[16] = {0x80, video(codec) ? info.video_payload_type : info.audio_payload_type,
        0, 1, 0, 0, 0, 1, 0, 0, 0, 7, 't', 'e', 's', 't'};
    CHECK(litewebrtc_p2p_send_packet(a, 0, rtp, sizeof(rtp)) == 0);
    CHECK(litewebrtc_p2p_send_packet(b, 0, rtp, sizeof(rtp)) == 0);
    deadline = now() + 1000;
    while (packets < 2 && now() < deadline) CHECK(litewebrtc_p2p_poll(ctx, 2) == 0);
    CHECK(packets == 2);
    litewebrtc_p2p_diagnostics diagnostic;
    CHECK(litewebrtc_p2p_diagnostics_supported() == LITEWEBRTC_HAS_DIAGNOSTICS);
    CHECK(litewebrtc_p2p_get_diagnostics(a, &diagnostic) == (LITEWEBRTC_HAS_DIAGNOSTICS ? 0 : LITEWEBRTC_P2P_DISABLED));
#if LITEWEBRTC_HAS_DIAGNOSTICS
    CHECK(diagnostic.media_packets_received == 1 && diagnostic.media_packets_sent == 1);
    CHECK(diagnostic.state_changes == 2 && diagnostic.incoming_high_water_packets > 0);
    CHECK(diagnostic.ice_state_name && diagnostic.local_candidate[0] && diagnostic.remote_candidate[0]);
    CHECK(diagnostic.incoming_high_water_packets <= c.incoming_queue_packets);
    CHECK(diagnostic.peer_bytes && diagnostic.incoming_queue_bytes && !diagnostic.media_pending_bytes);
    CHECK(litewebrtc_p2p_close(a) == 0);
    CHECK(litewebrtc_p2p_get_diagnostics(a, &diagnostic) == 0 && diagnostic.state_changes == 3);
#else
    CHECK(!diagnostic.peer_bytes && !diagnostic.ice_state_name && !diagnostic.media_packets_sent);
#endif
    CHECK(litewebrtc_p2p_peer_destroy(a) == 0 && litewebrtc_p2p_peer_destroy(b) == 0);
}

static void fmtp_rejection(litewebrtc_p2p_context *ctx)
{
    if (!built[LITEWEBRTC_P2P_H264]) return;
    litewebrtc_p2p_config c; litewebrtc_p2p_config_init(&c);
    c.data_channels = 0; c.media = 1; c.video_codec = LITEWEBRTC_P2P_H264;
    litewebrtc_p2p_peer *a = NULL, *b = NULL;
    CHECK(litewebrtc_p2p_peer_create(ctx, &a, &c) == 0);
    CHECK(litewebrtc_p2p_peer_create(ctx, &b, &c) == 0);
    char offer[LITEWEBRTC_P2P_MAX_SDP];
    CHECK(litewebrtc_p2p_get_local_description(a, LITEWEBRTC_P2P_OFFER, offer, sizeof(offer)) == 0);
    replace(offer, sizeof(offer), "packetization-mode=1", "packetization-mode=2");
    CHECK(litewebrtc_p2p_set_remote_description(b, LITEWEBRTC_P2P_OFFER, offer) == LITEWEBRTC_P2P_PROTOCOL);
    replace(offer, sizeof(offer), "packetization-mode=2", "packetization-mode=1");
    CHECK(litewebrtc_p2p_set_remote_description(b, LITEWEBRTC_P2P_OFFER, offer) == 0);
    CHECK(litewebrtc_p2p_peer_destroy(a) == 0 && litewebrtc_p2p_peer_destroy(b) == 0);
}

static void preferences(litewebrtc_p2p_context *ctx, int audio)
{
    litewebrtc_p2p_codec list[LITEWEBRTC_P2P_CODEC_COUNT]; unsigned n = 0;
    for (unsigned c = 0; c < LITEWEBRTC_P2P_CODEC_COUNT; ++c)
        if (built[c] && video((litewebrtc_p2p_codec)c) != audio) list[n++] = (litewebrtc_p2p_codec)c;
    if (!n) return;
    litewebrtc_p2p_config c; litewebrtc_p2p_config_init(&c);
    c.data_channels = 0; c.media = !audio; c.audio = audio;
    if (audio) { c.audio_codec_count = n; memcpy(c.audio_codecs, list, n * sizeof(*list)); }
    else { c.video_codec_count = n; memcpy(c.video_codecs, list, n * sizeof(*list)); }
    litewebrtc_p2p_peer *a = NULL, *b = NULL;
    CHECK(litewebrtc_p2p_peer_create(ctx, &a, &c) == 0);
    /* Highest local priority differs from offer order. The selected PT must
     * still be the exact one from the offer, not a locally assigned value. */
    for (unsigned i = 0; i < n; ++i) (audio ? c.audio_codecs : c.video_codecs)[i] = list[n - i - 1];
    CHECK(litewebrtc_p2p_peer_create(ctx, &b, &c) == 0);
    char offer[LITEWEBRTC_P2P_MAX_SDP], answer[LITEWEBRTC_P2P_MAX_SDP], bad[LITEWEBRTC_P2P_MAX_SDP];
    CHECK(litewebrtc_p2p_get_local_description(a, LITEWEBRTC_P2P_OFFER, offer, sizeof(offer)) == 0);
    CHECK(litewebrtc_p2p_set_remote_description(b, LITEWEBRTC_P2P_OFFER, offer) == 0);
    CHECK(litewebrtc_p2p_get_local_description(b, LITEWEBRTC_P2P_ANSWER, answer, sizeof(answer)) == 0);
    litewebrtc_p2p_media_info info;
    CHECK(litewebrtc_p2p_get_media_info(b, &info) == 0);
    CHECK((audio ? info.audio_codec : info.video_codec) == list[n - 1]);
    strcpy(bad, answer);
    char *map = strstr(bad, "a=rtpmap:"); CHECK(map); char from[32], to[32];
    unsigned pt; CHECK(sscanf(map, "a=rtpmap:%u", &pt) == 1);
    snprintf(from, sizeof(from), "SAVPF %u", pt); snprintf(to, sizeof(to), "SAVPF 120");
    replace(bad, sizeof(bad), from, to);
    snprintf(from, sizeof(from), "a=rtpmap:%u ", pt);
    replace(bad, sizeof(bad), from, "a=rtpmap:120 ");
    CHECK(litewebrtc_p2p_set_remote_description(a, LITEWEBRTC_P2P_ANSWER, bad) == LITEWEBRTC_P2P_PROTOCOL);
    CHECK(litewebrtc_p2p_set_remote_description(a, LITEWEBRTC_P2P_ANSWER, answer) == 0);
    CHECK(litewebrtc_p2p_get_media_info(a, &info) == 0);
    CHECK((audio ? info.audio_codec : info.video_codec) == list[n - 1]);
    litewebrtc_p2p_config saved;
    CHECK(litewebrtc_p2p_get_config(a, &saved) == 0);
    CHECK((audio ? saved.audio_codecs[0] : saved.video_codecs[0]) == list[0]);
    CHECK(litewebrtc_p2p_peer_destroy(a) == 0 && litewebrtc_p2p_peer_destroy(b) == 0);

    if (n > 1) {
        if (audio) c.audio_codec_count = 1; else c.video_codec_count = 1;
        (audio ? c.audio_codecs : c.video_codecs)[0] = list[0];
        CHECK(litewebrtc_p2p_peer_create(ctx, &a, &c) == 0);
        (audio ? c.audio_codecs : c.video_codecs)[0] = list[1];
        CHECK(litewebrtc_p2p_peer_create(ctx, &b, &c) == 0);
        CHECK(litewebrtc_p2p_get_local_description(a, LITEWEBRTC_P2P_OFFER, offer, sizeof(offer)) == 0);
        CHECK(litewebrtc_p2p_set_remote_description(b, LITEWEBRTC_P2P_OFFER, offer) == LITEWEBRTC_P2P_PROTOCOL);
        CHECK(litewebrtc_p2p_peer_destroy(a) == 0 && litewebrtc_p2p_peer_destroy(b) == 0);
    }
    (audio ? c.audio_codecs : c.video_codecs)[0] = list[0];
    (audio ? c.audio_codecs : c.video_codecs)[1] = list[0];
    if (audio) c.audio_codec_count = 2; else c.video_codec_count = 2;
    CHECK(litewebrtc_p2p_peer_create(ctx, &a, &c) == LITEWEBRTC_P2P_INVALID && !a);
    if (audio) c.audio_codec_count = LITEWEBRTC_P2P_CODEC_COUNT + 1;
    else c.video_codec_count = LITEWEBRTC_P2P_CODEC_COUNT + 1;
    CHECK(litewebrtc_p2p_peer_create(ctx, &a, &c) == LITEWEBRTC_P2P_INVALID && !a);
}

int main(void)
{
    capabilities();
    litewebrtc_p2p_context *ctx = NULL;
    CHECK(litewebrtc_p2p_context_create(&ctx) == 0);
    for (unsigned c = 0; c < LITEWEBRTC_P2P_CODEC_COUNT; ++c) singleton(ctx, (litewebrtc_p2p_codec)c);
    preferences(ctx, 0); preferences(ctx, 1);
    fmtp_rejection(ctx);
    CHECK(litewebrtc_p2p_context_destroy(ctx) == 0);
    printf("PASS codec capabilities, disabled rejection, preferences, exact answer PT, config snapshot; config=%zu bytes\n", sizeof(litewebrtc_p2p_config));
    return 0;
}
