#ifndef LITEWEBRTC_RTP_TX_H
#define LITEWEBRTC_RTP_TX_H
#include "litewebrtc_rtp.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Optional bounded, resumable packetizer. One borrowed encoded frame and one
 * packet per instance; no frame copy, background thread or automatic policy.
 * "No frame copy" refers to the packetizer; SRTP and the network stack still
 * copy/protect datagrams. The owner must keep the encoded frame immutable.
 * All calls belong to one thread; callbacks cannot reenter this instance. */
typedef struct litewebrtc_rtp_tx litewebrtc_rtp_tx;
typedef struct {
    uint64_t packets_sent, payload_bytes_sent, backpressure_events, frames_completed, frames_cancelled;
    size_t allocation_bytes, borrowed_frame_bytes, pending_packet_bytes;
    uint16_t next_sequence;
    int active;
} litewebrtc_rtp_tx_info;
int litewebrtc_rtp_tx_supported(void);
/* sender is copied; query next_sequence before replacing this sender. The
 * maximum frame size is a caller limit, not an allocation size (<=16 MiB). */
int litewebrtc_rtp_tx_create(litewebrtc_rtp_tx **, const litewebrtc_rtp_sender *, size_t max_frame_size);
int litewebrtc_rtp_tx_destroy(litewebrtc_rtp_tx *);
/* Required for emit callbacks that may leave an encrypted transport packet
 * pending. On cancel/TTL/fatal emit error this callback synchronously discards
 * that lower-layer packet. Return 0 only if no matching pending ciphertext
 * remains; other results keep the packetizer/frame active. Set before begin;
 * a missing hook may also be attached while blocked for safe cleanup. */
int litewebrtc_rtp_tx_set_discard(litewebrtc_rtp_tx *, int (*discard)(void *), void *user);
/* data must remain valid and immutable until complete/cancel. now_ms and later
 * pump times use the SAME caller-supplied monotonic clock. ttl_ms=0: no expiry.
 * begin refuses a second frame with AGAIN; it never replaces queued data. */
int litewebrtc_rtp_tx_begin(litewebrtc_rtp_tx *, uint32_t timestamp,
                           const void *data, size_t size, uint64_t now_ms, uint32_t ttl_ms);
/* TTL uses the caller's monotonic clock and is checked only on pump(). Expiry
 * therefore cannot preempt a blocked caller. Expiry attempts synchronous
 * discard/cancellation and returns TIMEOUT only after success.
 * Destroy while a frame is active returns STATE.
 * At most packet_budget emits (1..1024); AGAIN means active, either budget or
 * downstream backpressure. Emit=0 accepts the whole packet; AGAIN accepts no
 * packet. Fatal emit errors attempt synchronous discard/cancellation; if
 * cleanup fails, the frame, pending packet and sequence remain unchanged.
 * Poll the transport between pumps. Never restart packetize() on a partial AU. */
int litewebrtc_rtp_tx_pump(litewebrtc_rtp_tx *, uint64_t now_ms, unsigned packet_budget,
                          litewebrtc_rtp_emit, void *);
/* With a pending lower-layer packet and no discard hook, returns STATE and
 * retains the frame. */
int litewebrtc_rtp_tx_cancel(litewebrtc_rtp_tx *);
int litewebrtc_rtp_tx_get_info(const litewebrtc_rtp_tx *, litewebrtc_rtp_tx_info *);

#ifdef __cplusplus
}
#endif
#endif
