#include "internal.h"
#include "litewebrtc_resources.h"
#include <string.h>
int litewebrtc_p2p_estimate_resources(const litewebrtc_p2p_config *c,litewebrtc_p2p_resources *out)
{
    if(!out)return LITEWEBRTC_P2P_INVALID;
    memset(out,0,sizeof(*out));int rc=litewebrtc_p2p_validate_config(c);if(rc)return rc;
    out->config_bytes=sizeof(*c);out->context_bytes=sizeof(litewebrtc_p2p_context);
    out->peer_bytes=sizeof(litewebrtc_p2p_peer);out->datagram_bytes=sizeof(datagram);
    out->incoming_queue_bytes=c->incoming_queue_packets*sizeof(datagram);
#if LITEWEBRTC_DATA_CHANNEL
    out->outgoing_queue_bytes=c->outgoing_queue_packets*sizeof(datagram);
#endif
    out->peer_and_queues_bytes=out->peer_bytes+out->incoming_queue_bytes+out->outgoing_queue_bytes;
    out->message_limit=c->max_message_size;
    if(c->data_channels){out->sctp_send_buffer=c->sctp_send_buffer;out->sctp_receive_buffer=c->sctp_recv_buffer;}
    out->max_peers=LITEWEBRTC_P2P_MAX_PEERS;out->max_channels=LITEWEBRTC_P2P_MAX_CHANNELS;return 0;
}
int litewebrtc_p2p_get_resources(const litewebrtc_p2p_peer *p,litewebrtc_p2p_resources *out)
{if(!p || !out)return LITEWEBRTC_P2P_INVALID;return litewebrtc_p2p_estimate_resources(&p->config,out);}
