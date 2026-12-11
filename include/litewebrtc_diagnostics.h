#ifndef LITEWEBRTC_DIAGNOSTICS_H
#define LITEWEBRTC_DIAGNOSTICS_H
#include "litewebrtc_p2p.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef enum { LITEWEBRTC_STAGE_NONE, LITEWEBRTC_STAGE_ICE, LITEWEBRTC_STAGE_DTLS,
    LITEWEBRTC_STAGE_SCTP, LITEWEBRTC_STAGE_MEDIA } litewebrtc_p2p_stage;
typedef struct {
    litewebrtc_p2p_stage last_error_stage;
    int last_error; /* original callback/libjuice/mbedTLS/libSRTP result; interpreted with stage */
    uint32_t incoming_high_water_packets;
    uint32_t media_pending_bytes;
    uint64_t send_backpressure, send_errors, media_packets_received, media_packets_sent;
    uint64_t state_changes;
    int ice_state; /* live libjuice state; remains DISCONNECTED after close */
    const char *ice_state_name; /* static libjuice string, valid for process lifetime */
    size_t peer_bytes, incoming_queue_bytes, sctp_datagram_queue_bytes;
    uint32_t connect_duration_ms;
    char local_candidate[1024], remote_candidate[1024]; /* copied SDP strings; owned by this result */
    /* Above is library allocation capacity only, excludes dependency heaps,
     * message queues, kernel sockets, TLS/SCTP/SRTP internal allocations. */
} litewebrtc_p2p_diagnostics;
int litewebrtc_p2p_diagnostics_supported(void);
/* Call on the peer's owning thread, including read-only poll callbacks. As with
 * every peer API this must not race send/close/destroy. No logging, allocation,
 * callbacks or automatic network policy. After close,
 * counters and last error remain readable until peer_destroy. */
int litewebrtc_p2p_get_diagnostics(litewebrtc_p2p_peer *, litewebrtc_p2p_diagnostics *);
#ifdef __cplusplus
}
#endif
#endif
