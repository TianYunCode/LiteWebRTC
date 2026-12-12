#include "internal.h"
#include "litewebrtc_recovery.h"
#include "litewebrtc_rtcp.h"
#include "litewebrtc_retransmit.h"
int litewebrtc_p2p_recovery_supported(void) { return LITEWEBRTC_HAS_RECOVERY; }
int litewebrtc_p2p_peer_rebuild(litewebrtc_p2p_peer **inout,const litewebrtc_p2p_config *config)
{
#if LITEWEBRTC_HAS_RECOVERY
    if(!inout || !*inout)return LITEWEBRTC_P2P_INVALID;
    litewebrtc_p2p_peer *p=*inout;litewebrtc_p2p_context *ctx=p->context;
    if(ctx->busy || litewebrtc_admission_busy(p))return LITEWEBRTC_P2P_STATE;
    litewebrtc_p2p_config snapshot=config?*config:p->config;
#if LITEWEBRTC_HAS_RTCP_TOOLS
    unsigned feedback_video=p->feedback_video,feedback_audio=p->feedback_audio;
#endif
#if LITEWEBRTC_HAS_RETRANSMIT
    unsigned replay_window=p->replay_window?p->replay_window:64;
#endif
    litewebrtc_p2p_datagram_admission admission={0};
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    int rc=litewebrtc_p2p_get_datagram_admission(p,&admission);if(rc)return rc;
#else
    int rc;
#endif
    /* Reject invalid replacement configuration without touching a live peer.
     * The creation call remains authoritative for allocation/OS errors. */
    rc=litewebrtc_p2p_validate_config(&snapshot);if(rc)return rc;
    rc=litewebrtc_p2p_peer_destroy(p);if(rc)return rc;
    *inout=NULL;rc=litewebrtc_p2p_peer_create(ctx,inout,&snapshot);
    if(!rc && admission.callback)rc=litewebrtc_p2p_set_datagram_admission(*inout,&admission);
#if LITEWEBRTC_HAS_RTCP_TOOLS
    if(!rc)rc=litewebrtc_p2p_set_rtcp_feedback(*inout,feedback_video,feedback_audio);
#endif
#if LITEWEBRTC_HAS_RETRANSMIT
    if(!rc)rc=litewebrtc_p2p_set_srtp_replay_window(*inout,replay_window);
#endif
    return rc;
#else
    (void)inout;(void)config;return LITEWEBRTC_P2P_DISABLED;
#endif
}
