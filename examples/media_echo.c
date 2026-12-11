#define _POSIX_C_SOURCE 200809L
#include "litewebrtc_p2p.h"
#include "litewebrtc_rtp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Encoded media echo for independent codec tests, no encoder/decoder here.
 * stdin/stdout exchange full SDP terminated by '.', stderr logs statistics.
 * This harness fails on send backpressure instead of hiding a dropped frame. */
typedef struct app app;
typedef struct { app *app; litewebrtc_rtp_receiver *rx; litewebrtc_rtp_sender tx; unsigned frames; } stream;
struct app { litewebrtc_p2p_peer *peer; stream video, audio; int failed; };

static int emit(const void *p, size_t n, void *user)
{ return litewebrtc_p2p_send_packet(((app *)user)->peer, 0, p, n); }
static void frame(const void *p, size_t n, uint32_t ts, void *user)
{
    stream *s = user;
    int rc = litewebrtc_rtp_packetize(&s->tx, ts, p, n, emit, s->app);
    if (rc) { fprintf(stderr, "media echo: %s\n", litewebrtc_p2p_strerror(rc)); s->app->failed = 1; }
    else if (++s->frames % 5 == 0) fprintf(stderr, "FRAMES %s %u\n", s == &s->app->video ? "video" : "audio", s->frames);
}
static void packet(litewebrtc_p2p_peer *peer, int rtcp, const void *data, size_t n, void *user)
{
    (void)peer;
    app *a = user;
    if (rtcp || n < 12) return;
    unsigned pt = ((const uint8_t *)data)[1] & 127;
    stream *s = pt == a->video.tx.payload_type ? &a->video : pt == a->audio.tx.payload_type ? &a->audio : NULL;
    if (s && s->rx && litewebrtc_rtp_push(s->rx, data, n)) a->failed = 1;
}
static void state(litewebrtc_p2p_peer *p, litewebrtc_p2p_state st, int reason, void *user)
{
    (void)p;
    if (st == LITEWEBRTC_P2P_FAILED) { fprintf(stderr, "failed: %s\n", litewebrtc_p2p_strerror(reason)); ((app *)user)->failed = 1; }
}
static int read_sdp(litewebrtc_p2p_peer *peer, litewebrtc_p2p_description_type type)
{
    char sdp[LITEWEBRTC_P2P_MAX_SDP]; size_t used = 0;
    while (fgets(sdp + used, (int)(sizeof(sdp) - used), stdin)) {
        if (!strcmp(sdp + used, ".\n") || !strcmp(sdp + used, ".\r\n")) {
            sdp[used] = 0; return litewebrtc_p2p_set_remote_description(peer, type, sdp);
        }
        used += strlen(sdp + used);
        if (used >= sizeof(sdp) - 1) break;
    }
    return LITEWEBRTC_P2P_PROTOCOL;
}
static int write_sdp(litewebrtc_p2p_peer *peer, litewebrtc_p2p_description_type type)
{
    char sdp[LITEWEBRTC_P2P_MAX_SDP];
    int rc = litewebrtc_p2p_get_local_description(peer, type, sdp, sizeof(sdp));
    if (!rc) { printf("%s.\n", sdp); fflush(stdout); }
    return rc;
}
static litewebrtc_p2p_codec codec(const char *name)
{
    for (unsigned c = 0; c < LITEWEBRTC_P2P_CODEC_COUNT; ++c) {
        litewebrtc_p2p_codec_info info;
        if (!litewebrtc_p2p_get_codec_info((litewebrtc_p2p_codec)c, &info) && !strcmp(info.name, name)) return (litewebrtc_p2p_codec)c;
    }
    return LITEWEBRTC_P2P_CODEC_COUNT;
}
int main(int argc, char **argv)
{
    if (argc != 4 || (strcmp(argv[1], "offer") && strcmp(argv[1], "answer"))) {
        fprintf(stderr, "usage: %s offer|answer H264|H265|VP8|auto opus|PCMA|PCMU|G722\n", argv[0]); return 2;
    }
    app a = {0}; a.video.app = a.audio.app = &a;
    litewebrtc_p2p_config c; litewebrtc_p2p_config_init(&c);
    c.media = c.audio = 1; c.data_channels = 0; c.on_packet = packet; c.on_state = state; c.user = &a;
    if (!strcmp(argv[2], "auto")) {
        const litewebrtc_p2p_codec video[] = {LITEWEBRTC_P2P_H264, LITEWEBRTC_P2P_VP8};
        const litewebrtc_p2p_codec audio[] = {LITEWEBRTC_P2P_OPUS, LITEWEBRTC_P2P_PCMA, LITEWEBRTC_P2P_PCMU, LITEWEBRTC_P2P_G722};
        for (unsigned i = 0; i < 2; ++i) if (litewebrtc_p2p_codec_supported(video[i])) c.video_codecs[c.video_codec_count++] = video[i];
        for (unsigned i = 0; i < 4; ++i) if (litewebrtc_p2p_codec_supported(audio[i])) c.audio_codecs[c.audio_codec_count++] = audio[i];
        if (!c.video_codec_count || !c.audio_codec_count) return 77;
    } else {
        c.video_codecs[0] = codec(argv[2]); c.audio_codecs[0] = codec(argv[3]);
        c.video_codec_count = c.audio_codec_count = 1;
        if (c.video_codecs[0] == LITEWEBRTC_P2P_CODEC_COUNT || c.audio_codecs[0] == LITEWEBRTC_P2P_CODEC_COUNT) return 77;
    }
    c.incoming_queue_packets = 128;
    litewebrtc_p2p_context *ctx = NULL;
    int offer = !strcmp(argv[1], "offer");
    int rc = litewebrtc_p2p_context_create(&ctx);
    if (!rc) rc = litewebrtc_p2p_peer_create(ctx, &a.peer, &c);
    if (!rc && !offer) rc = read_sdp(a.peer, LITEWEBRTC_P2P_OFFER);
    if (!rc) rc = litewebrtc_p2p_gather(a.peer);
    unsigned ticks = 0;
    while (!rc && !litewebrtc_p2p_gathering_done(a.peer) && ticks++ < 500) rc = litewebrtc_p2p_poll(ctx, 10);
    if (!rc) rc = write_sdp(a.peer, offer ? LITEWEBRTC_P2P_OFFER : LITEWEBRTC_P2P_ANSWER);
    if (!rc && offer) rc = read_sdp(a.peer, LITEWEBRTC_P2P_ANSWER);
    litewebrtc_p2p_media_info info;
    if (!rc) rc = litewebrtc_p2p_get_media_info(a.peer, &info);
    if (!rc) {
        a.video.tx = (litewebrtc_rtp_sender){info.video_codec, 1001, 1000, info.video_payload_type, 1100};
        a.audio.tx = (litewebrtc_rtp_sender){info.audio_codec, 1002, 2000, info.audio_payload_type, 1100};
        rc = litewebrtc_rtp_receiver_create(&a.video.rx, info.video_receive_codec, info.video_receive_payload_type, 512*1024, frame, &a.video);
        if (!rc) rc = litewebrtc_rtp_receiver_create(&a.audio.rx, info.audio_codec, info.audio_payload_type, 4096, frame, &a.audio);
    }
    for (ticks = 0; !rc && !a.failed && ticks < 5000 && litewebrtc_p2p_get_state(a.peer) < LITEWEBRTC_P2P_FAILED; ++ticks)
        rc = litewebrtc_p2p_poll(ctx, 2);
    if (rc) fprintf(stderr, "echo failed: %s\n", litewebrtc_p2p_strerror(rc));
    litewebrtc_rtp_receiver_destroy(a.video.rx); litewebrtc_rtp_receiver_destroy(a.audio.rx);
    if (a.peer) litewebrtc_p2p_peer_destroy(a.peer);
    if (ctx) litewebrtc_p2p_context_destroy(ctx);
    return rc || a.failed ? 1 : 0;
}
