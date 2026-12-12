#ifndef LITEWEBRTC_P2P_INTERNAL_H
#define LITEWEBRTC_P2P_INTERNAL_H

#include "litewebrtc_p2p.h"
#include "codec.h"
#include "litewebrtc_diagnostics.h"
#if LITEWEBRTC_HAS_DIAGNOSTICS
#define DIAG(p, expression) do { pthread_mutex_lock(&(p)->lock); expression; pthread_mutex_unlock(&(p)->lock); } while (0)
#define DIAG_ERROR(p, stage, code) do { pthread_mutex_lock(&(p)->lock); (p)->diagnostics.last_error_stage = (stage); (p)->diagnostics.last_error = (code); pthread_mutex_unlock(&(p)->lock); } while (0)
#else
#define DIAG(p, expression) ((void)0)
#define DIAG_ERROR(p, stage, code) ((void)0)
#endif
#include <juice/juice.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ssl.h>
#include <pthread.h>
#if LITEWEBRTC_MEDIA
#include <srtp.h>
#endif

#define ICE_QUEUE 16
#define SCTP_QUEUE 8
#define MAX_LABEL 63
#define WIRE_MTU 1400
#define LITEWEBRTC_P2P_PEER_CLOSE_NOTIFY 1

typedef struct {
    size_t length;
    uint8_t bytes[LITEWEBRTC_P2P_MAX_PACKET];
} datagram;

typedef struct {
    uint16_t id;
    unsigned state; /* 0 free, 1 pending OPEN, 2 awaiting ACK, 3 open, 4 pending ACK, 5 closing */
    unsigned reset_flags;
    char label[MAX_LABEL + 1];
    litewebrtc_p2p_channel_config options;
} data_channel;

typedef struct litewebrtc_p2p_send_item {
    struct litewebrtc_p2p_send_item *next;
    size_t size;
    uint16_t id;
    int text;
    uint8_t data[];
} litewebrtc_p2p_send_item;

int litewebrtc_admission_register(unsigned);
void litewebrtc_admission_unregister(unsigned);
int litewebrtc_admission_attach(unsigned, litewebrtc_p2p_peer *);
int litewebrtc_admission_set(unsigned, litewebrtc_p2p_peer *, const litewebrtc_p2p_datagram_admission *);
int litewebrtc_admission_get(unsigned, const litewebrtc_p2p_peer *, litewebrtc_p2p_datagram_admission *);
int litewebrtc_admission_send(const litewebrtc_p2p_peer *, const void *, size_t);
int litewebrtc_admission_busy(const litewebrtc_p2p_peer *);
void litewebrtc_retransmit_record(litewebrtc_p2p_peer *, const void *, size_t);
void litewebrtc_retransmit_detach(litewebrtc_p2p_peer *);
int litewebrtc_p2p_validate_config(const litewebrtc_p2p_config *);

struct litewebrtc_p2p_context {
    litewebrtc_p2p_peer *peers[LITEWEBRTC_P2P_MAX_PEERS];
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context rng;
    mbedtls_pk_context key;
    mbedtls_x509_crt cert;
    uint8_t fingerprint[32];
    uint64_t timer_ms;
    int busy;
};


struct litewebrtc_p2p_peer {
    litewebrtc_p2p_context *context;
    litewebrtc_p2p_config config;
    juice_agent_t *ice;
    pthread_mutex_t lock;
    juice_state_t ice_state;
    datagram *incoming;
    unsigned read_index, queued;
    int gathered, gathering;
    litewebrtc_p2p_state state;
    litewebrtc_p2p_stats stats;
#if LITEWEBRTC_HAS_DIAGNOSTICS
    struct {
        litewebrtc_p2p_stage last_error_stage;
        int last_error;
        uint32_t incoming_high_water_packets;
        uint64_t send_backpressure, send_errors, media_packets_received, media_packets_sent, state_changes;
    } diagnostics;
    uint64_t connected_at;
#endif
    uint64_t started;
    int local_set, remote_set, offerer, client, tls_started, tls_ready;
    int negotiated_data, negotiated_media, negotiated_audio;
    unsigned media_order[3], media_count;
    uint16_t remote_sctp_port;
    uint32_t remote_message_size;
    unsigned video_pt, audio_pt;
    unsigned video_receive_pt;
#if LITEWEBRTC_HAS_RTCP_TOOLS
    unsigned feedback_video, feedback_audio, negotiated_feedback_video, negotiated_feedback_audio;
#endif
    litewebrtc_p2p_codec video_codec, video_receive_codec, audio_codec;
    uint8_t offered_video[LITEWEBRTC_P2P_CODEC_COUNT], offered_audio[LITEWEBRTC_P2P_CODEC_COUNT];
    litewebrtc_p2p_direction video_direction, audio_direction;
    char data_mid[32], video_mid[32], audio_mid[32];
    char bundle[128];
    uint8_t remote_fingerprint[32];
    mbedtls_ssl_context tls;
    mbedtls_ssl_config tls_config;
    uint64_t flight_start;
    uint32_t flight_intermediate, flight_final;
    datagram tls_input;
#if LITEWEBRTC_DATA_CHANNEL
    struct socket *sctp;
    int registered, associated;
    uint16_t outgoing_streams;
    data_channel channels[LITEWEBRTC_P2P_MAX_CHANNELS];
    datagram *outgoing;
    int was_above_low;
    uint32_t blocked_charge;
    uint32_t send_buffer, receive_buffer, buffered;
    litewebrtc_p2p_send_item *send_head, *send_tail;
    unsigned out_index, out_count;
    uint8_t *partial;
    size_t partial_length;
    uint32_t partial_ppid;
    uint16_t partial_stream;
    int discard_partial;
#endif
#if LITEWEBRTC_MEDIA
    srtp_t send_srtp, receive_srtp;
#if LITEWEBRTC_HAS_RETRANSMIT
    unsigned replay_window;
#endif
    uint8_t srtp_keys[60];
    int srtp_keys_ready;
    datagram pending_media;
    uint8_t pending_plain[WIRE_MTU];
    size_t pending_plain_size;
    int pending_rtcp;
#endif
};

uint64_t litewebrtc_p2p_now(void);
void litewebrtc_p2p_state_change(litewebrtc_p2p_peer *peer, litewebrtc_p2p_state state, int reason);
int litewebrtc_p2p_wire_send(litewebrtc_p2p_peer *peer, const void *data, size_t length);
int litewebrtc_p2p_identity_init(litewebrtc_p2p_context *context);
void litewebrtc_p2p_identity_free(litewebrtc_p2p_context *context);
int litewebrtc_tls_start(litewebrtc_p2p_peer *peer);
int litewebrtc_tls_step(litewebrtc_p2p_peer *peer);
int litewebrtc_tls_write(litewebrtc_p2p_peer *peer, const uint8_t *data, size_t length);
int litewebrtc_sctp_init(void);
int litewebrtc_sctp_finish(void);
void litewebrtc_sctp_timers(uint32_t elapsed);
int litewebrtc_sctp_start(litewebrtc_p2p_peer *peer);
void litewebrtc_sctp_stop(litewebrtc_p2p_peer *peer);
int litewebrtc_sctp_step(litewebrtc_p2p_peer *peer);
void litewebrtc_sctp_input(litewebrtc_p2p_peer *peer, const uint8_t *data, size_t size);
int litewebrtc_p2p_media_init(void);
void litewebrtc_p2p_media_finish(void);
int litewebrtc_p2p_media_start(litewebrtc_p2p_peer *peer);
void litewebrtc_p2p_media_stop(litewebrtc_p2p_peer *peer);
void litewebrtc_p2p_media_input(litewebrtc_p2p_peer *peer, datagram *packet);
#endif
