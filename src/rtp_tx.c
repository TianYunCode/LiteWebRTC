#include "litewebrtc_rtp_tx.h"
#include "codec.h"
#include <stdlib.h>
#include <string.h>

int litewebrtc_rtp_tx_supported(void) { return LITEWEBRTC_HAS_RTP_TX; }

#if LITEWEBRTC_HAS_RTP_TX
struct litewebrtc_rtp_tx {
    litewebrtc_rtp_sender sender;
    litewebrtc_rtp_tx_info info;
    const uint8_t *data;
    size_t size, limit, offset, nal_start, nal_end, nal_after, pending, payload;
    uint64_t begun, last_now;
    uint32_t timestamp, ttl;
    int active, busy, transport_pending, submitting, aborting, abort_reason;
    int (*discard)(void *);
    void *discard_user;
    uint8_t packet[LITEWEBRTC_P2P_MAX_PACKET];
};

static size_t start_code(const uint8_t *p, size_t n, size_t at, size_t *prefix)
{
    for (; n - at >= 3; ++at) {
        if (p[at] || p[at + 1]) continue;
        if (p[at + 2] == 1) { *prefix = 3; return at; }
        if (n - at >= 4 && !p[at + 2] && p[at + 3] == 1) { *prefix = 4; return at; }
    }
    *prefix = 0; return n;
}
static void put16(uint8_t *p, uint16_t n) { p[0] = (uint8_t)(n >> 8); p[1] = (uint8_t)n; }
static void put32(uint8_t *p, uint32_t n) { put16(p, (uint16_t)(n >> 16)); put16(p + 2, (uint16_t)n); }

static int standard_error(int rc)
{ return rc <= LITEWEBRTC_P2P_INVALID && rc >= LITEWEBRTC_P2P_TOO_LARGE ? rc : LITEWEBRTC_P2P_SYSTEM; }
static int abort_frame(litewebrtc_rtp_tx *t, int reason)
{
    t->aborting = 1; t->abort_reason = reason;
    if (t->transport_pending) {
        if (!t->discard) return LITEWEBRTC_P2P_STATE;
        t->busy = 1;
        int rc = t->discard(t->discard_user);
        t->busy = 0;
        if (rc) return standard_error(rc);
    }
    if (t->pending) ++t->sender.sequence;
    if (t->active) ++t->info.frames_cancelled;
    t->transport_pending = 0; t->pending = t->size = 0;
    t->active = 0; t->data = NULL; t->aborting = 0;
    return reason ? standard_error(reason) : 0;
}

/* Validate the whole Annex-B AU before emitting any portion. This prevents a
 * malformed later NAL from causing an accidental half-frame on the network. */
static int validate_nals(const litewebrtc_rtp_tx *t, const uint8_t *p, size_t n)
{
    size_t prefix = 0, at = start_code(p, n, 0, &prefix);
    if (at || !prefix) return LITEWEBRTC_P2P_PROTOCOL;
    int hevc = t->sender.codec == LITEWEBRTC_P2P_H265;
    while (at < n) {
        size_t nal = at + prefix;
        at = start_code(p, n, nal, &prefix);
        size_t end = at;
        while (end > nal && !p[end - 1]) --end;
        if (end - nal < (hevc ? 2u : 1u) || (p[nal] & 128)) return LITEWEBRTC_P2P_PROTOCOL;
        unsigned type = hevc ? (p[nal] >> 1) & 63 : p[nal] & 31;
        if (hevc ? type >= 48 || !(p[nal + 1] & 7) : !type || type >= 24) return LITEWEBRTC_P2P_PROTOCOL;
    }
    return 0;
}

int litewebrtc_rtp_tx_create(litewebrtc_rtp_tx **out, const litewebrtc_rtp_sender *s, size_t limit)
{
    if (!out) return LITEWEBRTC_P2P_INVALID;
    *out = NULL;
    if (!s || (unsigned)s->codec >= LITEWEBRTC_P2P_CODEC_COUNT || s->max_packet_size < 16 ||
        s->max_packet_size > LITEWEBRTC_P2P_MAX_PACKET || s->payload_type > 127 || !limit || limit > 16u*1024u*1024u)
        return LITEWEBRTC_P2P_INVALID;
    if (!litewebrtc_p2p_codec_supported(s->codec)) return LITEWEBRTC_P2P_DISABLED;
    litewebrtc_rtp_tx *t = calloc(1, sizeof(*t));
    if (!t) return LITEWEBRTC_P2P_NOMEM;
    t->sender = *s; t->limit = limit;
    t->info.allocation_bytes = sizeof(*t);
    *out = t; return 0;
}
int litewebrtc_rtp_tx_destroy(litewebrtc_rtp_tx *t)
{
    if (!t) return LITEWEBRTC_P2P_INVALID;
    if (t->busy || t->active) return LITEWEBRTC_P2P_STATE;
    free(t); return 0;
}
int litewebrtc_rtp_tx_set_discard(litewebrtc_rtp_tx *t, int (*discard)(void *), void *user)
{
    if (!t) return LITEWEBRTC_P2P_INVALID;
    if (t->busy || (t->active && (t->discard || !discard))) return LITEWEBRTC_P2P_STATE;
    t->discard = discard; t->discard_user = user; return 0;
}
int litewebrtc_rtp_tx_begin(litewebrtc_rtp_tx *t, uint32_t ts, const void *data, size_t n, uint64_t now, uint32_t ttl)
{
    if (!t || !data || !n) return LITEWEBRTC_P2P_INVALID;
    if (t->busy) return LITEWEBRTC_P2P_STATE;
    if (t->active) return LITEWEBRTC_P2P_AGAIN;
    if (n > t->limit || (!litewebrtc_codec_video(t->sender.codec) && n > t->sender.max_packet_size - 12u))
        return LITEWEBRTC_P2P_TOO_LARGE;
    if (t->sender.codec == LITEWEBRTC_P2P_H264 || t->sender.codec == LITEWEBRTC_P2P_H265) {
        int rc = validate_nals(t, data, n); if (rc) return rc;
    }
    t->data = data; t->size = n; t->timestamp = ts; t->begun = t->last_now = now; t->ttl = ttl;
    t->offset = t->nal_start = t->nal_end = t->nal_after = t->pending = 0; t->transport_pending = 0;
    t->active = 1; return 0;
}

static void next_packet(litewebrtc_rtp_tx *t)
{
    uint8_t *out = t->packet, *payload = out + 12;
    const uint8_t *p = t->data;
    size_t n, room = t->sender.max_packet_size - 12u, prefix = 0;
    int marker = 0;
    if (!litewebrtc_codec_video(t->sender.codec)) {
        n = t->size; memcpy(payload, p, n); t->offset = n; marker = 1;
    } else if (t->sender.codec == LITEWEBRTC_P2P_VP8) {
        n = t->size - t->offset; if (n > room - 1) n = room - 1;
        payload[0] = t->offset ? 0 : 0x10;
        memcpy(payload + 1, p + t->offset, n); t->offset += n; ++n; marker = t->offset == t->size;
    } else {
        int hevc = t->sender.codec == LITEWEBRTC_P2P_H265;
        size_t base = hevc ? 2u : 1u;
        if (!t->nal_end || t->offset == t->nal_end) {
            size_t at = start_code(p, t->size, t->nal_after, &prefix);
            t->nal_start = at + prefix;
            t->nal_after = start_code(p, t->size, t->nal_start, &prefix);
            t->nal_end = t->nal_after;
            while (t->nal_end > t->nal_start && !p[t->nal_end - 1]) --t->nal_end;
            t->offset = t->nal_start;
        }
        if (t->nal_end - t->nal_start <= room) {
            n = t->nal_end - t->nal_start;
            memcpy(payload, p + t->nal_start, n); t->offset = t->nal_end;
        } else {
            int first = t->offset == t->nal_start;
            if (first) t->offset += base;
            n = t->nal_end - t->offset; if (n > room - base - 1) n = room - base - 1;
            unsigned type = hevc ? (p[t->nal_start] >> 1) & 63 : p[t->nal_start] & 31;
            payload[0] = hevc ? (uint8_t)((p[t->nal_start] & 0x81) | 98) : (uint8_t)((p[t->nal_start] & 0xe0) | 28);
            if (hevc) payload[1] = p[t->nal_start + 1];
            payload[base] = (uint8_t)(type | (first ? 128 : 0) | (t->offset + n == t->nal_end ? 64 : 0));
            memcpy(payload + base + 1, p + t->offset, n); t->offset += n; n += base + 1;
        }
        marker = t->offset == t->nal_end && t->nal_after == t->size;
        if (marker) t->offset = t->size;
    }
    out[0] = 0x80; out[1] = (uint8_t)(t->sender.payload_type | (marker ? 128 : 0));
    put16(out + 2, t->sender.sequence); put32(out + 4, t->timestamp); put32(out + 8, t->sender.ssrc);
    t->pending = 12 + n; t->payload = n;
}

int litewebrtc_rtp_tx_pump(litewebrtc_rtp_tx *t, uint64_t now, unsigned budget, litewebrtc_rtp_emit emit, void *user)
{
    if (!t || !emit || !budget || budget > 1024) return LITEWEBRTC_P2P_INVALID;
    if (t->busy) return LITEWEBRTC_P2P_STATE;
    if (!t->active) return 0;
    if (t->aborting) return abort_frame(t, t->abort_reason);
    if (now < t->last_now) return LITEWEBRTC_P2P_INVALID;
    t->last_now = now;
    if (t->ttl && now - t->begun >= t->ttl) return abort_frame(t, LITEWEBRTC_P2P_TIMEOUT);
    while (budget--) {
        if (!t->pending) next_packet(t);
        t->busy = t->submitting = 1;
        int rc = emit(t->packet, t->pending, user);
        t->submitting = t->busy = 0;
        if (rc == LITEWEBRTC_P2P_AGAIN) {
            ++t->info.backpressure_events;
            t->transport_pending = 1;
            return rc;
        }
        if (rc) { t->transport_pending = 1; return abort_frame(t, rc); }
        t->transport_pending = 0;
        ++t->sender.sequence; ++t->info.packets_sent; t->info.payload_bytes_sent += t->payload;
        t->pending = 0;
        if (t->offset == t->size) {
            ++t->info.frames_completed; t->active = 0; t->data = NULL; t->size = 0; return 0;
        }
    }
    return LITEWEBRTC_P2P_AGAIN;
}
int litewebrtc_rtp_tx_cancel(litewebrtc_rtp_tx *t)
{
    if (!t) return LITEWEBRTC_P2P_INVALID;
    if (t->busy) return LITEWEBRTC_P2P_STATE;
    return abort_frame(t, 0);
}
int litewebrtc_rtp_tx_get_info(const litewebrtc_rtp_tx *t, litewebrtc_rtp_tx_info *out)
{
    if (!t || !out) return LITEWEBRTC_P2P_INVALID;
    *out = t->info; out->active = t->active;
    out->borrowed_frame_bytes = t->size; out->pending_packet_bytes = t->pending; out->next_sequence = t->sender.sequence;
    return 0;
}
#else
int litewebrtc_rtp_tx_create(litewebrtc_rtp_tx **out, const litewebrtc_rtp_sender *s, size_t n)
{ (void)s; (void)n; if (out) *out = NULL; return LITEWEBRTC_P2P_DISABLED; }
int litewebrtc_rtp_tx_destroy(litewebrtc_rtp_tx *t) { (void)t; return LITEWEBRTC_P2P_DISABLED; }
int litewebrtc_rtp_tx_set_discard(litewebrtc_rtp_tx *t, int (*discard)(void *), void *u)
{ (void)t; (void)discard; (void)u; return LITEWEBRTC_P2P_DISABLED; }
int litewebrtc_rtp_tx_begin(litewebrtc_rtp_tx *t, uint32_t ts, const void *p, size_t n, uint64_t now, uint32_t ttl)
{ (void)t; (void)ts; (void)p; (void)n; (void)now; (void)ttl; return LITEWEBRTC_P2P_DISABLED; }
int litewebrtc_rtp_tx_pump(litewebrtc_rtp_tx *t, uint64_t now, unsigned budget, litewebrtc_rtp_emit emit, void *u)
{ (void)t; (void)now; (void)budget; (void)emit; (void)u; return LITEWEBRTC_P2P_DISABLED; }
int litewebrtc_rtp_tx_cancel(litewebrtc_rtp_tx *t) { (void)t; return LITEWEBRTC_P2P_DISABLED; }
int litewebrtc_rtp_tx_get_info(const litewebrtc_rtp_tx *t, litewebrtc_rtp_tx_info *out)
{ (void)t; if (out) memset(out, 0, sizeof(*out)); return LITEWEBRTC_P2P_DISABLED; }
#endif
