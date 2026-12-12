#ifndef LITEWEBRTC_RTCP_H
#define LITEWEBRTC_RTCP_H
#include "litewebrtc_rtp.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef enum { LITEWEBRTC_RTCP_SR=200, LITEWEBRTC_RTCP_RR=201,
    LITEWEBRTC_RTCP_NACK=205, LITEWEBRTC_RTCP_PLI=206 } litewebrtc_rtcp_kind;
typedef struct {
    uint32_t ssrc;
    uint8_t fraction_lost;
    int32_t cumulative_lost; /* signed 24-bit on the wire */
    uint32_t extended_sequence, jitter, last_sr, delay_since_sr;
} litewebrtc_rtcp_report;
typedef struct {
    litewebrtc_rtcp_kind kind;
    uint32_t sender, media;
    uint32_t ntp_seconds, ntp_fraction, rtp_timestamp, packets, octets;
    const uint8_t *fci; /* borrowed NACK PID/BLP bytes, fci_count entries */
    size_t fci_count;
    litewebrtc_rtcp_report report;
    unsigned report_index, report_count;
    int has_report;
} litewebrtc_rtcp_event;
typedef void (*litewebrtc_rtcp_callback)(const litewebrtc_rtcp_event *, void *);
int litewebrtc_rtcp_tools_supported(void);
enum { LITEWEBRTC_FEEDBACK_NACK=1, LITEWEBRTC_FEEDBACK_PLI=2,
       LITEWEBRTC_FEEDBACK_REDUCED_SIZE=4 };
/* Opt-in SDP feedback capabilities. Configure only before gather/SDP. Video
 * accepts NACK/PLI/reduced-size, audio accepts NACK/reduced-size. Get returns
 * the negotiated intersection after remote SDP, never an automatic action. */
int litewebrtc_p2p_set_rtcp_feedback(litewebrtc_p2p_peer *, unsigned video, unsigned audio);
int litewebrtc_p2p_get_rtcp_feedback(const litewebrtc_p2p_peer *, unsigned *video, unsigned *audio);
/* Validate the entire compound packet before invoking callbacks. Unknown RTCP
 * packet types/FMTs are bounded/validated and skipped. SR/RR emits one event
 * per report, or one without a report when RC=0. No heap allocation. */
int litewebrtc_rtcp_parse(const void *, size_t, litewebrtc_rtcp_callback, void *);
int litewebrtc_rtcp_rr(void *, size_t, uint32_t sender, const litewebrtc_rtcp_report *, size_t count);
/* Single SDES chunk with CNAME (1..255 bytes, no embedded NUL). Append to
 * SR/RR for compound RTCP when reduced-size feedback is not negotiated. */
int litewebrtc_rtcp_sdes_cname(void *, size_t, uint32_t sender, const char *cname);
/* compact_now is the middle 32 bits of the same NTP clock used by reports.
 * Returns milliseconds, or AGAIN when LSR=0 or timing is invalid/ambiguous. */
int litewebrtc_rtcp_rtt(uint32_t compact_now, uint32_t last_sr, uint32_t delay, uint32_t *ms);
typedef struct litewebrtc_rtcp_tracker litewebrtc_rtcp_tracker;
typedef struct { uint64_t received, duplicates_or_late; uint32_t extended_sequence, jitter;
    int32_t cumulative_lost; size_t allocation_bytes; } litewebrtc_rtcp_tracker_info;
/* One validated RTP stream per tracker. arrival_ms uses caller's monotonic
 * clock. Large sequence discontinuities require an explicit reset/create;
 * tracker never decides that an SSRC/stream has restarted. */
int litewebrtc_rtcp_tracker_create(litewebrtc_rtcp_tracker **, uint32_t clock_rate);
/* Default constructor uses a 64-packet duplicate history. For a larger
 * reorder/retransmit window choose 64..4096; memory grows by 8 B/64 packets. */
int litewebrtc_rtcp_tracker_create_ex(litewebrtc_rtcp_tracker **, uint32_t clock_rate, unsigned history_packets);
int litewebrtc_rtcp_tracker_push(litewebrtc_rtcp_tracker *, const void *, size_t, uint64_t arrival_ms);
int litewebrtc_rtcp_tracker_sender_report(litewebrtc_rtcp_tracker *, uint32_t ssrc,
                                         uint32_t seconds, uint32_t fraction, uint64_t arrival_ms);
/* Snapshot interval loss and RR data; advances the interval baseline. */
int litewebrtc_rtcp_tracker_report(litewebrtc_rtcp_tracker *, uint64_t now_ms, litewebrtc_rtcp_report *);
int litewebrtc_rtcp_tracker_get_info(const litewebrtc_rtcp_tracker *, litewebrtc_rtcp_tracker_info *);
void litewebrtc_rtcp_tracker_destroy(litewebrtc_rtcp_tracker *);
typedef struct {
    uint32_t sender, media;
    uint32_t nack_interval_ms, pli_interval_ms; /* defaults 20/500; 0=no cooldown */
    uint16_t max_nack_sequences; /* default 16; 1..256 */
} litewebrtc_rtcp_feedback_config;
typedef struct litewebrtc_rtcp_feedback litewebrtc_rtcp_feedback;
void litewebrtc_rtcp_feedback_config_init(litewebrtc_rtcp_feedback_config *);
int litewebrtc_rtcp_feedback_create(litewebrtc_rtcp_feedback **, const litewebrtc_rtcp_feedback_config *);
/* Caller triggers feedback, coordinates SRTCP pending state, and supplies the
 * packet emit. No hidden periodic work. AGAIN from emit retains identical
 * RTCP bytes; retry same method/list or call cancel after discarding lower
 * transport pending state. PLI and NACK use independent cooldowns. */
/* A fatal emit error requires cancel before further sends: the lower SRTCP
 * index may already be consumed. Destroy refuses an unresolved pending send. */
int litewebrtc_rtcp_feedback_nack(litewebrtc_rtcp_feedback *, const uint16_t *, size_t,
                                 uint64_t now_ms, litewebrtc_rtp_emit, void *);
int litewebrtc_rtcp_feedback_pli(litewebrtc_rtcp_feedback *, uint64_t now_ms, litewebrtc_rtp_emit, void *);
int litewebrtc_rtcp_feedback_cancel(litewebrtc_rtcp_feedback *);
int litewebrtc_rtcp_feedback_destroy(litewebrtc_rtcp_feedback *);
#ifdef __cplusplus
}
#endif
#endif
