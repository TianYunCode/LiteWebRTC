#ifndef LITEWEBRTC_CODEC_INTERNAL_H
#define LITEWEBRTC_CODEC_INTERNAL_H
#include "litewebrtc_p2p.h"
#include "litewebrtc_features.h"
static inline int litewebrtc_codec_video(litewebrtc_p2p_codec c)
{
    return c == LITEWEBRTC_P2P_H264 || c == LITEWEBRTC_P2P_H265 || c == LITEWEBRTC_P2P_VP8;
}
const char *litewebrtc_codec_rtpmap(litewebrtc_p2p_codec);
unsigned litewebrtc_codec_preferences(const litewebrtc_p2p_config *, int audio, int receive,
                                      litewebrtc_p2p_codec *out);
int litewebrtc_codec_validate(const litewebrtc_p2p_config *);
#endif
