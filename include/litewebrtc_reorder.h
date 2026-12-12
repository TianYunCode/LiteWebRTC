#ifndef LITEWEBRTC_REORDER_H
#define LITEWEBRTC_REORDER_H
#include "litewebrtc_rtp.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct litewebrtc_reorder litewebrtc_reorder;
typedef struct {
    unsigned packets; /* 2..4096; default 16; sequence window, not frame count */
    size_t max_packet_size; /* 12..1500; default 1200 */
    uint32_t wait_ms; /* gap timeout, default 30; 0 skips gaps on next pump */
} litewebrtc_reorder_config;
typedef struct {
    uint64_t emitted, duplicates, late, missing, overflows;
    size_t allocation_bytes;
    unsigned queued;
} litewebrtc_reorder_info;
int litewebrtc_reorder_supported(void);
void litewebrtc_reorder_config_init(litewebrtc_reorder_config *);
int litewebrtc_reorder_create(litewebrtc_reorder **, const litewebrtc_reorder_config *);
/* Single owning thread. Callback must not mutate/destroy this object. Push
 * copies a packet and never invokes callbacks. The first accepted packet sets
 * sequence/SSRC; reset between streams. No heap allocation after create.
 * Window overflow returns AGAIN without accepting the packet; pump or reset.
 * Late/duplicate packets return OK and are counted. */
int litewebrtc_reorder_push(litewebrtc_reorder *, const void *, size_t, uint64_t now_ms);
/* Emit in sequence order, at most budget callbacks (1..4096). Callback AGAIN
 * or error retains the current packet. A gap expires when the nearest queued
 * successor in sequence order has waited wait_ms; missed numbers are counted. */
int litewebrtc_reorder_pump(litewebrtc_reorder *, uint64_t now_ms, unsigned budget,
                           litewebrtc_rtp_emit, void *);
/* Copy earliest missing sequences, up to capacity; returns count or error.
 * Query before expiry to generate optional NACKs. A zero capacity is valid. */
int litewebrtc_reorder_missing(const litewebrtc_reorder *, uint16_t *, size_t capacity);
int litewebrtc_reorder_get_info(const litewebrtc_reorder *, litewebrtc_reorder_info *);
int litewebrtc_reorder_reset(litewebrtc_reorder *);
int litewebrtc_reorder_destroy(litewebrtc_reorder *);
#ifdef __cplusplus
}
#endif
#endif
