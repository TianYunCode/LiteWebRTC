#include "codec.h"
#include <string.h>

typedef struct { const char *name, *map; unsigned rate, channels; } codec;
static const codec formats[LITEWEBRTC_P2P_CODEC_COUNT] = {
#if LITEWEBRTC_HAS_H264
    [LITEWEBRTC_P2P_H264] = {"H264", "H264/90000", 90000, 0},
#endif
#if LITEWEBRTC_HAS_H265
    [LITEWEBRTC_P2P_H265] = {"H265", "H265/90000", 90000, 0},
#endif
#if LITEWEBRTC_HAS_VP8
    [LITEWEBRTC_P2P_VP8] = {"VP8", "VP8/90000", 90000, 0},
#endif
#if LITEWEBRTC_HAS_OPUS
    [LITEWEBRTC_P2P_OPUS] = {"opus", "opus/48000/2", 48000, 2},
#endif
#if LITEWEBRTC_HAS_PCMA
    [LITEWEBRTC_P2P_PCMA] = {"PCMA", "PCMA/8000", 8000, 1},
#endif
#if LITEWEBRTC_HAS_PCMU
    [LITEWEBRTC_P2P_PCMU] = {"PCMU", "PCMU/8000", 8000, 1},
#endif
#if LITEWEBRTC_HAS_G722
    [LITEWEBRTC_P2P_G722] = {"G722", "G722/8000", 8000, 1},
#endif
#if !(LITEWEBRTC_HAS_H264 || LITEWEBRTC_HAS_H265 || LITEWEBRTC_HAS_VP8 || LITEWEBRTC_HAS_OPUS || LITEWEBRTC_HAS_PCMA || LITEWEBRTC_HAS_PCMU || LITEWEBRTC_HAS_G722)
    [0] = {0},
#endif
};

int litewebrtc_p2p_codec_supported(litewebrtc_p2p_codec c)
{
    return (unsigned)c < LITEWEBRTC_P2P_CODEC_COUNT && formats[c].name != NULL;
}

int litewebrtc_p2p_get_codec_info(litewebrtc_p2p_codec c, litewebrtc_p2p_codec_info *out)
{
    if (!out) return LITEWEBRTC_P2P_INVALID;
    memset(out, 0, sizeof(*out));
    if ((unsigned)c >= LITEWEBRTC_P2P_CODEC_COUNT) return LITEWEBRTC_P2P_INVALID;
    if (!litewebrtc_p2p_codec_supported(c)) return LITEWEBRTC_P2P_DISABLED;
    *out = (litewebrtc_p2p_codec_info){formats[c].name, formats[c].rate, formats[c].channels, litewebrtc_codec_video(c)};
    return 0;
}

const char *litewebrtc_codec_rtpmap(litewebrtc_p2p_codec c)
{
    return litewebrtc_p2p_codec_supported(c) ? formats[c].map : NULL;
}

unsigned litewebrtc_codec_preferences(const litewebrtc_p2p_config *c, int audio, int receive,
                                      litewebrtc_p2p_codec *out)
{
    unsigned count = audio ? c->audio_codec_count : c->video_codec_count;
    if (count) memcpy(out, audio ? c->audio_codecs : c->video_codecs, count * sizeof(*out));
    else {
        count = 1;
        out[0] = audio ? c->audio_codec : receive && c->video_asymmetric ? c->video_receive_codec : c->video_codec;
    }
    return count;
}

int litewebrtc_codec_validate(const litewebrtc_p2p_config *c)
{
    if (c->video_codec_count > LITEWEBRTC_P2P_CODEC_COUNT || c->audio_codec_count > LITEWEBRTC_P2P_CODEC_COUNT ||
        (c->video_asymmetric && c->video_codec_count)) return LITEWEBRTC_P2P_INVALID;
    for (unsigned track = 0; track < 3; ++track) {
        int audio = track == 2;
        if (audio ? !c->audio : !c->media) continue;
        litewebrtc_p2p_codec list[LITEWEBRTC_P2P_CODEC_COUNT];
        unsigned n = litewebrtc_codec_preferences(c, audio, track == 1, list), seen = 0;
        for (unsigned i = 0; i < n; ++i) {
            unsigned id = (unsigned)list[i];
            if (id >= LITEWEBRTC_P2P_CODEC_COUNT || litewebrtc_codec_video(list[i]) == audio || (seen & (1u << id)))
                return LITEWEBRTC_P2P_INVALID;
            if (!litewebrtc_p2p_codec_supported(list[i])) return LITEWEBRTC_P2P_DISABLED;
            seen |= 1u << id;
        }
    }
    return 0;
}
