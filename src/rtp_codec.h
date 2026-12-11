#ifndef LITEWEBRTC_RTP_CODEC_INTERNAL_H
#define LITEWEBRTC_RTP_CODEC_INTERNAL_H
#include "litewebrtc_rtp.h"
#include "codec.h"
struct litewebrtc_rtp_receiver {
    litewebrtc_p2p_codec codec;
    uint8_t pt;
    int have, lost, fu, started;
    uint16_t sequence;
    uint32_t timestamp, ssrc;
    size_t used, limit;
    litewebrtc_rtp_frame frame;
    void *user;
    uint8_t data[];
};


int litewebrtc_rtp_emit_payload(litewebrtc_rtp_sender *, uint32_t, int, const uint8_t *, size_t,
                               const uint8_t *, size_t, litewebrtc_rtp_emit, void *);
int litewebrtc_rtp_h26x_packetize(litewebrtc_rtp_sender *, uint32_t, const void *, size_t, litewebrtc_rtp_emit, void *);
int litewebrtc_rtp_h26x_input(litewebrtc_rtp_receiver *, const uint8_t *, size_t);
int litewebrtc_rtp_vp8_packetize(litewebrtc_rtp_sender *, uint32_t, const void *, size_t, litewebrtc_rtp_emit, void *);
int litewebrtc_rtp_vp8_input(litewebrtc_rtp_receiver *, const uint8_t *, size_t);
#endif
