#ifndef LITEWEBRTC_RETRANSMIT_H
#define LITEWEBRTC_RETRANSMIT_H
#include "litewebrtc_p2p.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct litewebrtc_retransmit litewebrtc_retransmit;
typedef struct {
    unsigned packets; /* 1..4096; default 16; bounded ciphertext ring */
    size_t max_packet_size; /* 22..1500 incl. SRTP tag; default 1200 */
    uint32_t max_age_ms; /* default 300; 0=no expiry */
} litewebrtc_retransmit_config;
typedef struct {
    size_t allocation_bytes;
    unsigned cached_packets;
    uint64_t stored, overwritten, too_large, hits, misses, expired, resent;
} litewebrtc_retransmit_info;
int litewebrtc_retransmit_supported(void);
void litewebrtc_retransmit_config_init(litewebrtc_retransmit_config *);
/* Receiver replay window for delayed retransmissions: default 64, 64..4096.
 * Set before gather/SDP; copied into libSRTP when the session starts. Larger
 * windows cost dependency memory and never accept duplicate authenticated
 * indexes. Sender cache depth does not enlarge the remote replay window. */
int litewebrtc_p2p_set_srtp_replay_window(litewebrtc_p2p_peer *, unsigned packets);
int litewebrtc_p2p_get_srtp_replay_window(const litewebrtc_p2p_peer *, unsigned *packets);
/* One cache per peer; owning thread, outside callbacks. Records only RTP
 * ciphertext successfully submitted to libjuice, never RTCP. Close/destroy
 * detaches and empties the cache; caller must destroy the cache separately.
 * Explicitly bounded allocation, no allocation in record/send. */
int litewebrtc_retransmit_create(litewebrtc_retransmit **, litewebrtc_p2p_peer *, const litewebrtc_retransmit_config *);
/* Resend exact SRTP ciphertext: never call protect twice for the same index.
 * OK=submitted to ICE, AGAIN=retry explicitly, TIMEOUT=expired, STATE=detached
 * or disconnected, INVALID=not cached. Application validates NACK media SSRC,
 * sets retry budgets/cooldowns and coordinates stale requests. Not RFC4588 RTX.
 * May be called from on_packet for NACK processing; never from admission. */
int litewebrtc_retransmit_send(litewebrtc_retransmit *, uint32_t ssrc, uint16_t sequence);
int litewebrtc_retransmit_get_info(const litewebrtc_retransmit *, litewebrtc_retransmit_info *);
int litewebrtc_retransmit_destroy(litewebrtc_retransmit *);
#ifdef __cplusplus
}
#endif
#endif
