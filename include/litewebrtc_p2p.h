#ifndef LITEWEBRTC_P2P_H
#define LITEWEBRTC_P2P_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LITEWEBRTC_P2P_VERSION "0.5.0"
#define LITEWEBRTC_P2P_MAX_PEERS 4
#define LITEWEBRTC_P2P_MAX_CHANNELS 8
#define LITEWEBRTC_P2P_DEFAULT_MAX_MESSAGE 32768 /* default receive cap; configurable per peer */
#define LITEWEBRTC_P2P_MAX_SDP 8192
#define LITEWEBRTC_P2P_MAX_PACKET 1500

typedef struct litewebrtc_p2p_context litewebrtc_p2p_context;
typedef struct litewebrtc_p2p_peer litewebrtc_p2p_peer;
typedef enum { LITEWEBRTC_P2P_NEW, LITEWEBRTC_P2P_CONNECTING, LITEWEBRTC_P2P_CONNECTED, LITEWEBRTC_P2P_FAILED, LITEWEBRTC_P2P_CLOSED } litewebrtc_p2p_state;
enum { LITEWEBRTC_P2P_OK=0, LITEWEBRTC_P2P_INVALID=-1, LITEWEBRTC_P2P_SYSTEM=-2, LITEWEBRTC_P2P_AGAIN=-3,
       LITEWEBRTC_P2P_STATE=-4, LITEWEBRTC_P2P_CRYPTO=-5, LITEWEBRTC_P2P_TIMEOUT=-6, LITEWEBRTC_P2P_PROTOCOL=-7,
       LITEWEBRTC_P2P_NOMEM=-8, LITEWEBRTC_P2P_DISABLED=-9, LITEWEBRTC_P2P_TOO_LARGE=-10 };
/* An admission callback may return only OK, AGAIN, or one of these error
 * results. Unknown values map to SYSTEM. SYSTEM/CRYPTO/TIMEOUT terminate the
 * current protocol operation; errors are never mistaken for backpressure. */
typedef enum { LITEWEBRTC_P2P_OFFER, LITEWEBRTC_P2P_ANSWER } litewebrtc_p2p_description_type;
/* Encoded-media packetization formats (no codec implementation is bundled).
 * IDs and structure layouts do not depend on build-time feature switches. */
typedef enum { LITEWEBRTC_P2P_H264=0, LITEWEBRTC_P2P_H265=1, LITEWEBRTC_P2P_OPUS=2,
    LITEWEBRTC_P2P_PCMA=3, LITEWEBRTC_P2P_PCMU=4, LITEWEBRTC_P2P_VP8=5, LITEWEBRTC_P2P_G722=6,
    LITEWEBRTC_P2P_CODEC_COUNT=7 } litewebrtc_p2p_codec;
typedef struct {
    const char *name; /* borrowed static string; no encoder/decoder is included */
    uint32_t clock_rate;
    unsigned channels; /* RTP channel count, 0 for video */
    int video;
} litewebrtc_p2p_codec_info;
int litewebrtc_p2p_codec_supported(litewebrtc_p2p_codec);
/* INVALID for unknown IDs; DISABLED for compiled-out formats; out is cleared. */
int litewebrtc_p2p_get_codec_info(litewebrtc_p2p_codec, litewebrtc_p2p_codec_info *out);
typedef enum { LITEWEBRTC_P2P_INACTIVE=0, LITEWEBRTC_P2P_SEND=1, LITEWEBRTC_P2P_RECEIVE=2, LITEWEBRTC_P2P_SENDRECV=3 } litewebrtc_p2p_direction;
typedef struct {
    const char *host;
    uint16_t port;
    const char *username;
    const char *password;
} litewebrtc_p2p_turn_server;
typedef struct {
    const char *stun_host; uint16_t stun_port;
    litewebrtc_p2p_turn_server turn[2]; unsigned turn_count;
    const char *bind_address;
    uint16_t port_begin, port_end;
    uint32_t connect_timeout_ms; /* default 30000 */
    uint32_t max_message_size; /* receive cap, default 32768; <=16MiB */
    uint32_t sctp_send_buffer; /* per SCTP association AND separate library queue, each default 65536 */
    uint32_t sctp_recv_buffer; /* must cover max_message_size; default 65536 */
    uint32_t buffered_low_threshold; /* default 16384, runtime adjustable */
    uint16_t incoming_queue_packets; /* default 16; 1..1024 */
    uint16_t outgoing_queue_packets; /* default 8; 1..1024 */
    uint16_t mtu; /* UDP payload MTU, default 1200; 576..1400 */
    int data_channels;         /* default 1 when built */
    int media;                 /* video RTP/RTCP; default 0 */
    int audio;                 /* audio RTP/RTCP; default 0 */
    litewebrtc_p2p_codec video_codec;     /* singleton when video_codec_count=0 */
    litewebrtc_p2p_codec audio_codec;     /* OPUS (default), PCMA/PCMU/G722 */
    int video_asymmetric;      /* use independent receive codec */
    litewebrtc_p2p_codec video_receive_codec;
    litewebrtc_p2p_direction video_direction, audio_direction;
    uint32_t video_ssrc, audio_ssrc; /* optional local source declarations */
    void (*on_state)(litewebrtc_p2p_peer *,litewebrtc_p2p_state,int,void *);
    void (*on_channel)(litewebrtc_p2p_peer *,uint16_t,const char *,void *);
    void (*on_message)(litewebrtc_p2p_peer *,uint16_t,int,const void *,size_t,void *);
    void (*on_packet)(litewebrtc_p2p_peer *,int,const void *,size_t,void *); /* rtcp=1 */
    void (*on_writable)(litewebrtc_p2p_peer *,void *); /* crossed low water or send AGAIN resolved */
    void (*on_channel_closed)(litewebrtc_p2p_peer *,uint16_t,void *);
    void *user;
    /* Local preference, highest priority first; copied during peer_create.
     * Zero count retains the singleton fields above. List mode is symmetric:
     * only advertise formats the application can both send and receive.
     * video_asymmetric uses singleton fields and requires video_codec_count=0.
     * Compiled-out entries are rejected, never silently advertised. */
    litewebrtc_p2p_codec video_codecs[LITEWEBRTC_P2P_CODEC_COUNT];
    litewebrtc_p2p_codec audio_codecs[LITEWEBRTC_P2P_CODEC_COUNT];
    unsigned video_codec_count, audio_codec_count;
} litewebrtc_p2p_config;
/* Optional LITEWEBRTC_DATAGRAM_ADMISSION hook, configured after peer_create
 * and before gather/signaling. It does not alter litewebrtc_p2p_config or its
 * 0.4 field offsets. The callback cannot retain data or reenter peer send,
 * close or destroy. ICE consent traffic does not pass through this hook. */
typedef int (*litewebrtc_p2p_datagram_admit_fn)(const litewebrtc_p2p_peer *, const void *, size_t,
                                                uint16_t burst_hint_packets, void *user);
typedef struct {
    litewebrtc_p2p_datagram_admit_fn callback;
    void *user;
    uint16_t burst_hint_packets;
} litewebrtc_p2p_datagram_admission;
typedef struct {
    int ordered;       /* 1 by default */
    int max_retransmits; /* -1 reliable; 0..65535 partial reliability */
    int max_lifetime_ms; /* -1 disabled; mutually exclusive with retransmits */
} litewebrtc_p2p_channel_config;
typedef struct {
    uint64_t packets_received, packets_sent, bytes_received, bytes_sent;
    uint64_t queue_drops, auth_failures;
    uint32_t queued_datagrams, data_channels_open;
    int dtls_error; /* last underlying mbedTLS error, 0 when none */
    char local_address[64], remote_address[64];
} litewebrtc_p2p_stats;
typedef struct {
    int video, audio;
    litewebrtc_p2p_codec video_codec, audio_codec;
    uint8_t video_payload_type, audio_payload_type;
    litewebrtc_p2p_direction video_direction, audio_direction;
    litewebrtc_p2p_codec video_receive_codec;
    uint8_t video_receive_payload_type;
} litewebrtc_p2p_media_info;
typedef struct {
    uint32_t max_send_message_size, max_receive_message_size;
    uint32_t send_buffer_bytes, receive_buffer_bytes, buffered_bytes; /* library queue charge incl. metadata */
    uint32_t low_threshold;
} litewebrtc_p2p_data_info;

/* One context per process. All API calls and callbacks run on its owning thread.
 * libjuice has a single shared background I/O thread and feeds a bounded queue.
 * Callbacks may send/get stats; they must not poll, destroy or mutate signaling.
 * No application callbacks occur on the ICE thread. */
int litewebrtc_p2p_context_create(litewebrtc_p2p_context **out);
int litewebrtc_p2p_context_destroy(litewebrtc_p2p_context *context); /* destroy peers first */
int litewebrtc_p2p_poll(litewebrtc_p2p_context *context,int timeout_ms); /* 0..100; <=10ms recommended */
void litewebrtc_p2p_config_init(litewebrtc_p2p_config *config);
int litewebrtc_p2p_peer_create(litewebrtc_p2p_context *,litewebrtc_p2p_peer **out,const litewebrtc_p2p_config *);
int litewebrtc_p2p_datagram_admission_supported(void);
/* Only while peer is NEW and before gather/SDP import; NULL disables. If the
 * feature was compiled out, setting a non-NULL callback returns DISABLED. */
int litewebrtc_p2p_set_datagram_admission(litewebrtc_p2p_peer *, const litewebrtc_p2p_datagram_admission *);
int litewebrtc_p2p_get_datagram_admission(const litewebrtc_p2p_peer *, litewebrtc_p2p_datagram_admission *);
int litewebrtc_p2p_peer_destroy(litewebrtc_p2p_peer *);
int litewebrtc_p2p_close(litewebrtc_p2p_peer *);
litewebrtc_p2p_state litewebrtc_p2p_get_state(const litewebrtc_p2p_peer *);
int litewebrtc_p2p_get_stats(litewebrtc_p2p_peer *,litewebrtc_p2p_stats *);
int litewebrtc_p2p_get_media_info(const litewebrtc_p2p_peer *,litewebrtc_p2p_media_info *);
int litewebrtc_p2p_get_config(const litewebrtc_p2p_peer *,litewebrtc_p2p_config *); /* strings borrowed from original config */
int litewebrtc_p2p_get_data_info(litewebrtc_p2p_peer *,litewebrtc_p2p_data_info *);
int litewebrtc_p2p_set_buffered_low_threshold(litewebrtc_p2p_peer *,uint32_t);
/* Reject new sends, drain accepted library sends, then perform SCTP stream
 * reset. on_channel_closed indicates completion. Destroy aborts queued data. */
int litewebrtc_p2p_channel_close(litewebrtc_p2p_peer *,uint16_t);

/* Full non-trickle SDP or trickle candidates over YOUR authenticated signaling.
 * Gather once. Poll, then wait for gathering_done before exporting full SDP.
 * An emitted answer can be refreshed to enumerate additional ICE candidates.
 * Export offer -> set answer. Set offer -> export answer. No renegotiation yet.
 * Remote SHA-256 certificate fingerprint is mandatory and checked before SCTP
 * or media is enabled. The signaling service must authenticate peer identity. */
int litewebrtc_p2p_gather(litewebrtc_p2p_peer *);
int litewebrtc_p2p_gathering_done(litewebrtc_p2p_peer *);
int litewebrtc_p2p_get_local_description(litewebrtc_p2p_peer *,litewebrtc_p2p_description_type,char *,size_t);
int litewebrtc_p2p_set_remote_description(litewebrtc_p2p_peer *,litewebrtc_p2p_description_type,const char *);
int litewebrtc_p2p_add_remote_candidate(litewebrtc_p2p_peer *,const char *);
int litewebrtc_p2p_remote_gathering_done(litewebrtc_p2p_peer *);

void litewebrtc_p2p_channel_config_init(litewebrtc_p2p_channel_config *);
int litewebrtc_p2p_channel_open(litewebrtc_p2p_peer *,const char *label,const litewebrtc_p2p_channel_config *,uint16_t *id);
/* Peer receive cap is configurable (default 32KiB); query negotiated send cap.
 * AGAIN = no message accepted; retry with same data. No busy-loop in callback.
 * OK = SCTP accepted data, not application-level commit. text=0 binary, 1 UTF-8.
 * A channel is usable after on_channel; DCEP negotiates reliability per stream. */
int litewebrtc_p2p_channel_send(litewebrtc_p2p_peer *,uint16_t id,int text,const void *,size_t);
/* Media profile transports already packetized RTP/RTCP using SRTP/SRTCP.
 * Encoding, RTP fragmentation/reassembly, jitter buffers and RTCP feedback policy
 * belong to the application. This API does not encode or decode media. */
int litewebrtc_p2p_send_packet(litewebrtc_p2p_peer *,int rtcp,const void *,size_t);
/* Explicitly abandon the ONE unsent SRTP/SRTCP packet cached after AGAIN.
 * Its crypto sequence/index remains consumed; never reuse that RTP sequence.
 * No automatic drops or retries. Returns 0 even if nothing was pending. */
/* Call outside poll callbacks, on the owning thread, after coordinating all
 * senders sharing the peer. This is peer-wide (RTP and RTCP), not per stream. */
int litewebrtc_p2p_discard_pending_packet(litewebrtc_p2p_peer *);
const char *litewebrtc_p2p_strerror(int);

#ifdef __cplusplus
}
#endif
#endif
