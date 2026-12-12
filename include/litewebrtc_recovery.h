#ifndef LITEWEBRTC_RECOVERY_H
#define LITEWEBRTC_RECOVERY_H
#include "litewebrtc_p2p.h"
#ifdef __cplusplus
extern "C" {
#endif
int litewebrtc_p2p_recovery_supported(void);
/* Explicit full session rebuild, NOT transparent ICE restart/renegotiation.
 * Owning thread, outside callbacks. Destroys the old peer and creates a NEW
 * peer with fresh ICE credentials/DTLS/SRTP/SCTP. NULL config copies the old
 * snapshot; non-NULL allows codecs/directions/budgets to change via a new SDP
 * exchange. No automatic gather, signaling, retries or replay of messages.
 * After destroy succeeds *inout is NULL until create succeeds; on create
 * failure the old session is gone. Admission/RTCP/replay settings are restored, but user
 * pointers, cache objects, RTP senders and business generation IDs must be
 * rebound by the caller. Old candidates/SDP must not enter the new session.
 * Borrowed config strings must outlive the new peer. */
int litewebrtc_p2p_peer_rebuild(litewebrtc_p2p_peer **inout, const litewebrtc_p2p_config *config);
#ifdef __cplusplus
}
#endif
#endif
