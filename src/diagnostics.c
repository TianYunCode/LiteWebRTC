#include "internal.h"
#include <string.h>

int litewebrtc_p2p_diagnostics_supported(void) { return LITEWEBRTC_HAS_DIAGNOSTICS; }
int litewebrtc_p2p_get_diagnostics(litewebrtc_p2p_peer *p, litewebrtc_p2p_diagnostics *out)
{
    if (!p || !out) return LITEWEBRTC_P2P_INVALID;
    memset(out, 0, sizeof(*out));
#if LITEWEBRTC_HAS_DIAGNOSTICS
    pthread_mutex_lock(&p->lock);
    out->last_error_stage = p->diagnostics.last_error_stage;
    out->last_error = p->diagnostics.last_error;
    out->incoming_high_water_packets = p->diagnostics.incoming_high_water_packets;
    out->send_backpressure = p->diagnostics.send_backpressure;
    out->send_errors = p->diagnostics.send_errors;
    out->media_packets_received = p->diagnostics.media_packets_received;
    out->media_packets_sent = p->diagnostics.media_packets_sent;
    out->state_changes = p->diagnostics.state_changes;
    uint64_t connected_at = p->connected_at;
    pthread_mutex_unlock(&p->lock);
    out->ice_state = p->ice ? (int)juice_get_state(p->ice) : (int)JUICE_STATE_DISCONNECTED;
    out->ice_state_name = juice_state_to_string((juice_state_t)out->ice_state);
    if (p->ice)
        (void)juice_get_selected_candidates(p->ice, out->local_candidate, sizeof(out->local_candidate),
                                           out->remote_candidate, sizeof(out->remote_candidate));
    if (connected_at) {
        uint64_t duration = connected_at - p->started;
        out->connect_duration_ms = duration > UINT32_MAX ? UINT32_MAX : (uint32_t)duration;
    }
    out->peer_bytes = sizeof(*p);
    out->incoming_queue_bytes = p->config.incoming_queue_packets * sizeof(datagram);
#if LITEWEBRTC_DATA_CHANNEL
    out->sctp_datagram_queue_bytes = p->config.outgoing_queue_packets * sizeof(datagram);
#endif
#if LITEWEBRTC_MEDIA
    out->media_pending_bytes = (uint32_t)p->pending_media.length;
#endif
    return 0;
#else
    return LITEWEBRTC_P2P_DISABLED;
#endif
}
