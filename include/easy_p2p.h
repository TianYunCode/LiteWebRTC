#ifndef EASY_P2P_H
#define EASY_P2P_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EP2P_VERSION "0.2.0"
#define EP2P_MAX_PEERS 4
#define EP2P_MAX_CHANNELS 8
#define EP2P_MAX_MESSAGE 32768 /* legacy name for the default, not a hard cap */
#define EP2P_MAX_SDP 8192
#define EP2P_MAX_PACKET 1500

typedef struct ep2p_context ep2p_context;
typedef struct ep2p_peer ep2p_peer;
typedef enum { EP2P_NEW, EP2P_CONNECTING, EP2P_CONNECTED, EP2P_FAILED, EP2P_CLOSED } ep2p_state;
enum { EP2P_OK=0, EP2P_INVALID=-1, EP2P_SYSTEM=-2, EP2P_AGAIN=-3,
       EP2P_STATE=-4, EP2P_CRYPTO=-5, EP2P_TIMEOUT=-6, EP2P_PROTOCOL=-7,
       EP2P_NOMEM=-8, EP2P_DISABLED=-9, EP2P_TOO_LARGE=-10 };
typedef enum { EP2P_OFFER, EP2P_ANSWER } ep2p_description_type;
typedef enum { EP2P_H264, EP2P_H265, EP2P_OPUS, EP2P_PCMA, EP2P_PCMU } ep2p_codec;
typedef enum { EP2P_INACTIVE=0, EP2P_SEND=1, EP2P_RECEIVE=2, EP2P_SENDRECV=3 } ep2p_direction;
typedef struct {
    const char *host;
    uint16_t port;
    const char *username;
    const char *password;
} ep2p_turn_server;
typedef struct {
    const char *stun_host; uint16_t stun_port;
    ep2p_turn_server turn[2]; unsigned turn_count;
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
    ep2p_codec video_codec;     /* H264 (default) or H265 */
    ep2p_codec audio_codec;     /* OPUS (default), PCMA or PCMU */
    int video_asymmetric;      /* use independent receive codec */
    ep2p_codec video_receive_codec;
    ep2p_direction video_direction, audio_direction;
    uint32_t video_ssrc, audio_ssrc; /* optional local source declarations */
    void (*on_state)(ep2p_peer *,ep2p_state,int,void *);
    void (*on_channel)(ep2p_peer *,uint16_t,const char *,void *);
    void (*on_message)(ep2p_peer *,uint16_t,int,const void *,size_t,void *);
    void (*on_packet)(ep2p_peer *,int,const void *,size_t,void *); /* rtcp=1 */
    void (*on_writable)(ep2p_peer *,void *); /* crossed low water or send AGAIN resolved */
    void (*on_channel_closed)(ep2p_peer *,uint16_t,void *);
    void *user;
} ep2p_config;
typedef struct {
    int ordered;       /* 1 by default */
    int max_retransmits; /* -1 reliable; 0..65535 partial reliability */
    int max_lifetime_ms; /* -1 disabled; mutually exclusive with retransmits */
} ep2p_channel_config;
typedef struct {
    uint64_t packets_received, packets_sent, bytes_received, bytes_sent;
    uint64_t queue_drops, auth_failures;
    uint32_t queued_datagrams, data_channels_open;
    int dtls_error; /* last underlying mbedTLS error, 0 when none */
    char local_address[64], remote_address[64];
} ep2p_stats;
typedef struct {
    int video, audio;
    ep2p_codec video_codec, audio_codec;
    uint8_t video_payload_type, audio_payload_type;
    ep2p_direction video_direction, audio_direction;
    ep2p_codec video_receive_codec;
    uint8_t video_receive_payload_type;
} ep2p_media_info;
typedef struct {
    uint32_t max_send_message_size, max_receive_message_size;
    uint32_t send_buffer_bytes, receive_buffer_bytes, buffered_bytes; /* library queue charge incl. metadata */
    uint32_t low_threshold;
} ep2p_data_info;

/* One context per process. All API calls and callbacks run on its owning thread.
 * libjuice has a single shared background I/O thread and feeds a bounded queue.
 * Callbacks may send/get stats; they must not poll, destroy or mutate signaling.
 * No application callbacks occur on the ICE thread. */
int ep2p_context_create(ep2p_context **out);
int ep2p_context_destroy(ep2p_context *context); /* destroy peers first */
int ep2p_poll(ep2p_context *context,int timeout_ms); /* 0..100; <=10ms recommended */
void ep2p_config_init(ep2p_config *config);
int ep2p_peer_create(ep2p_context *,ep2p_peer **out,const ep2p_config *);
int ep2p_peer_destroy(ep2p_peer *);
int ep2p_close(ep2p_peer *);
ep2p_state ep2p_get_state(const ep2p_peer *);
int ep2p_get_stats(ep2p_peer *,ep2p_stats *);
int ep2p_get_media_info(const ep2p_peer *,ep2p_media_info *);
int ep2p_get_config(const ep2p_peer *,ep2p_config *); /* strings borrowed from original config */
int ep2p_get_data_info(ep2p_peer *,ep2p_data_info *);
int ep2p_set_buffered_low_threshold(ep2p_peer *,uint32_t);
/* Reject new sends, drain accepted library sends, then perform SCTP stream
 * reset. on_channel_closed indicates completion. Destroy aborts queued data. */
int ep2p_channel_close(ep2p_peer *,uint16_t);

/* Full non-trickle SDP or trickle candidates over YOUR authenticated signaling.
 * Gather once. Poll, then wait for gathering_done before exporting full SDP.
 * An emitted answer can be refreshed to enumerate additional ICE candidates.
 * Export offer -> set answer. Set offer -> export answer. No renegotiation yet.
 * Remote SHA-256 certificate fingerprint is mandatory and checked before SCTP
 * or media is enabled. The signaling service must authenticate peer identity. */
int ep2p_gather(ep2p_peer *);
int ep2p_gathering_done(ep2p_peer *);
int ep2p_get_local_description(ep2p_peer *,ep2p_description_type,char *,size_t);
int ep2p_set_remote_description(ep2p_peer *,ep2p_description_type,const char *);
int ep2p_add_remote_candidate(ep2p_peer *,const char *);
int ep2p_remote_gathering_done(ep2p_peer *);

void ep2p_channel_config_init(ep2p_channel_config *);
int ep2p_channel_open(ep2p_peer *,const char *label,const ep2p_channel_config *,uint16_t *id);
/* Peer receive cap is configurable (default 32KiB); query negotiated send cap.
 * AGAIN = no message accepted; retry with same data. No busy-loop in callback.
 * OK = SCTP accepted data, not application-level commit. text=0 binary, 1 UTF-8.
 * A channel is usable after on_channel; DCEP negotiates reliability per stream. */
int ep2p_channel_send(ep2p_peer *,uint16_t id,int text,const void *,size_t);
/* Media profile transports already packetized RTP/RTCP using SRTP/SRTCP.
 * Encoding, RTP fragmentation/reassembly, jitter buffers and RTCP feedback policy
 * belong to the application. This API does not encode or decode media. */
int ep2p_send_packet(ep2p_peer *,int rtcp,const void *,size_t);
const char *ep2p_strerror(int);

#ifdef __cplusplus
}
#endif
#endif
