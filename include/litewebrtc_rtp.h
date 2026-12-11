#ifndef LITEWEBRTC_RTP_H
#define LITEWEBRTC_RTP_H
#include "litewebrtc_p2p.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct litewebrtc_rtp_receiver litewebrtc_rtp_receiver;
typedef struct {
    litewebrtc_p2p_codec codec;
    uint32_t ssrc;
    uint16_t sequence;
    uint8_t payload_type;
    uint16_t max_packet_size; /* includes RTP header, excludes SRTP */
} litewebrtc_rtp_sender;
typedef int (*litewebrtc_rtp_emit)(const void *, size_t, void *);
typedef void (*litewebrtc_rtp_frame)(const void *, size_t, uint32_t timestamp, void *);

/* H264/H265 use Annex-B access units. VP8 uses an encoded frame without an
 * IVF container header. Opus/G.711/G722 use one coded payload. G722 samples
 * are 16 kHz but its RTP clock is 8 kHz (RFC 3551).
 * The caller supplies RTP timestamps and initial sequence/SSRC. An emit
 * error stops the frame. Previously accepted packets remain sent. */
int litewebrtc_rtp_packetize(litewebrtc_rtp_sender *, uint32_t timestamp, const void *, size_t,
                      litewebrtc_rtp_emit, void *);
/* One stream per receiver. Initialize with an application limit for assembled
 * frames. Callbacks borrow frame bytes. Reorder packets before push if desired. */
int litewebrtc_rtp_receiver_create(litewebrtc_rtp_receiver **, litewebrtc_p2p_codec, uint8_t payload_type,
                            size_t max_frame_size, litewebrtc_rtp_frame, void *);
void litewebrtc_rtp_receiver_destroy(litewebrtc_rtp_receiver *);
int litewebrtc_rtp_push(litewebrtc_rtp_receiver *, const void *, size_t);

/* RFC 4585. Each PID/BLP entry encodes a base lost sequence plus a bit mask
 * for its next 16 sequence numbers. The caller owns feedback timing. */
typedef struct { uint16_t pid, blp; } litewebrtc_rtcp_loss;
int litewebrtc_rtcp_pli(void *, size_t, uint32_t sender, uint32_t media);
int litewebrtc_rtcp_nack(void *, size_t, uint32_t sender, uint32_t media,
                  const litewebrtc_rtcp_loss *, size_t count);
/* Sender Report: NTP timestamp and RTP clock mapping are provided by caller.
 * Packet/octet counts are cumulative RTP payload counters (RFC 3550). */
int litewebrtc_rtcp_sr(void *, size_t, uint32_t sender, uint32_t ntp_seconds,
                 uint32_t ntp_fraction, uint32_t rtp_timestamp,
                 uint32_t packets, uint32_t payload_octets);

#ifdef __cplusplus
}
#endif
#endif
