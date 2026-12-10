#ifndef EASY_RTP_H
#define EASY_RTP_H
#include "easy_p2p.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct ep2p_rtp_receiver ep2p_rtp_receiver;
typedef struct {
    ep2p_codec codec;
    uint32_t ssrc;
    uint16_t sequence;
    uint8_t payload_type;
    uint16_t max_packet_size; /* includes RTP header, excludes SRTP */
} ep2p_rtp_sender;
typedef int (*ep2p_rtp_emit)(const void *, size_t, void *);
typedef void (*ep2p_rtp_frame)(const void *, size_t, uint32_t timestamp, void *);

/* H264/H265 use Annex-B access units. Opus/G.711 use one coded payload.
 * The caller supplies RTP timestamps and initial sequence/SSRC. An emit
 * error stops the frame. Previously accepted packets remain sent. */
int ep2p_rtp_packetize(ep2p_rtp_sender *, uint32_t timestamp, const void *, size_t,
                      ep2p_rtp_emit, void *);
/* One stream per receiver. Initialize with an application limit for assembled
 * frames. Callbacks borrow frame bytes. Reorder packets before push if desired. */
int ep2p_rtp_receiver_create(ep2p_rtp_receiver **, ep2p_codec, uint8_t payload_type,
                            size_t max_frame_size, ep2p_rtp_frame, void *);
void ep2p_rtp_receiver_destroy(ep2p_rtp_receiver *);
int ep2p_rtp_push(ep2p_rtp_receiver *, const void *, size_t);

/* RFC 4585. Each PID/BLP entry encodes a base lost sequence plus a bit mask
 * for its next 16 sequence numbers. The caller owns feedback timing. */
typedef struct { uint16_t pid, blp; } ep2p_rtcp_loss;
int ep2p_rtcp_pli(void *, size_t, uint32_t sender, uint32_t media);
int ep2p_rtcp_nack(void *, size_t, uint32_t sender, uint32_t media,
                  const ep2p_rtcp_loss *, size_t count);
/* Sender Report: NTP timestamp and RTP clock mapping are provided by caller.
 * Packet/octet counts are cumulative RTP payload counters (RFC 3550). */
int ep2p_rtcp_sr(void *, size_t, uint32_t sender, uint32_t ntp_seconds,
                 uint32_t ntp_fraction, uint32_t rtp_timestamp,
                 uint32_t packets, uint32_t payload_octets);

#ifdef __cplusplus
}
#endif
#endif
