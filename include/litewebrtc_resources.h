#ifndef LITEWEBRTC_RESOURCES_H
#define LITEWEBRTC_RESOURCES_H
#include "litewebrtc_p2p.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    size_t config_bytes, context_bytes, peer_bytes, datagram_bytes;
    size_t incoming_queue_bytes, outgoing_queue_bytes, peer_and_queues_bytes;
    uint32_t message_limit, sctp_send_buffer, sctp_receive_buffer;
    unsigned max_peers, max_channels;
} litewebrtc_p2p_resources;
/* Validate config and report capacities of THIS loaded build. No allocations,
 * no context required. Internal peer layout is opaque and may vary by feature
 * switches. These sizes exclude dependency heaps, certificates, RTP helper
 * objects, malloc metadata and kernel/socket memory; not a total RAM bound.
 * Library message FIFO and SCTP each have a separate send-buffer budget. */
int litewebrtc_p2p_estimate_resources(const litewebrtc_p2p_config *, litewebrtc_p2p_resources *);
/* Snapshot actual config capacities of a peer; valid after close. */
int litewebrtc_p2p_get_resources(const litewebrtc_p2p_peer *, litewebrtc_p2p_resources *);
#ifdef __cplusplus
}
#endif
#endif
