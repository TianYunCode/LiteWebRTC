#include "rtp_codec.h"
#include <string.h>
static uint16_t get16(const uint8_t *p) { return (uint16_t)((unsigned)p[0] << 8 | p[1]); }
static const uint8_t *start_code(const uint8_t *p, const uint8_t *end, size_t *prefix)
{
    for (; end - p >= 3; ++p) {
        if (p[0] || p[1]) continue;
        if (p[2] == 1) { *prefix = 3; return p; }
        if (!p[2] && end - p >= 4 && p[3] == 1) { *prefix = 4; return p; }
    }
    *prefix = 0;
    return end;
}

int litewebrtc_rtp_h26x_packetize(litewebrtc_rtp_sender *s, uint32_t ts, const void *data, size_t size,
                                 litewebrtc_rtp_emit emit, void *user)
{
    const uint8_t *p = data, *end = p + size;
    size_t room = s->max_packet_size - 12;
    int hevc = LITEWEBRTC_HAS_H265 && (!LITEWEBRTC_HAS_H264 || s->codec == LITEWEBRTC_P2P_H265);
    size_t prefix;
    if (start_code(p, end, &prefix) != p) return LITEWEBRTC_P2P_PROTOCOL;
    while (p < end) {
        const uint8_t *nal = p + prefix;
        p = start_code(nal, end, &prefix);
        const uint8_t *last = p;
        while (last > nal && !last[-1]) --last;
        size_t length = (size_t)(last - nal), base = hevc ? 2u : 1u;
        if (length < base || (nal[0] & 128)) return LITEWEBRTC_P2P_PROTOCOL;
        unsigned type = hevc ? (nal[0] >> 1) & 63 : nal[0] & 31;
        if (hevc ? type >= 48 || !(nal[1] & 7) : !type || type >= 24) return LITEWEBRTC_P2P_PROTOCOL;
        if (length <= room) {
            int rc = litewebrtc_rtp_emit_payload(s, ts, p == end, NULL, 0, nal, length, emit, user);
            if (rc) return rc;
            continue;
        }
        uint8_t fu[3] = {hevc ? (uint8_t)((nal[0] & 0x81) | (49 << 1)) : (uint8_t)((nal[0] & 0xe0) | 28),
                         hevc ? nal[1] : 0, 0};
        size_t overhead = base + 1;
        const uint8_t *part = nal + base;
        while (part < last) {
            size_t n = (size_t)(last - part);
            if (n > room - overhead) n = room - overhead;
            int final = part + n == last;
            fu[base] = (uint8_t)(type | (part == nal + base ? 128 : 0) | (final ? 64 : 0));
            int rc = litewebrtc_rtp_emit_payload(s, ts, final && p == end, fu, overhead, part, n, emit, user);
            if (rc) return rc;
            part += n;
        }
    }
    return 0;
}

static int store(litewebrtc_rtp_receiver *r, const uint8_t *p, size_t size, int start)
{
    static const uint8_t annex[] = {0, 0, 0, 1};
    if (size + (start ? 4u : 0u) > r->limit - r->used) return LITEWEBRTC_P2P_TOO_LARGE;
    if (start) { memcpy(r->data + r->used, annex, 4); r->used += 4; }
    memcpy(r->data + r->used, p, size); r->used += size;
    return 0;
}

int litewebrtc_rtp_h26x_input(litewebrtc_rtp_receiver *r, const uint8_t *p, size_t n)
{
    int hevc = LITEWEBRTC_HAS_H265 && (!LITEWEBRTC_HAS_H264 || r->codec == LITEWEBRTC_P2P_H265);
    size_t base = hevc ? 2u : 1u;
    if (n < base || (p[0] & 128) || (hevc && !(p[1] & 7))) return LITEWEBRTC_P2P_PROTOCOL;
    unsigned type = hevc ? (p[0] >> 1) & 63 : p[0] & 31;
    if (type == (hevc ? 49u : 28u)) {
        if (n <= base + 1) return LITEWEBRTC_P2P_PROTOCOL;
        unsigned f = p[base], nal_type = hevc ? f & 63 : f & 31;
        if ((f & 192) == 192 || (!hevc && (f & 32)) ||
            (hevc ? nal_type >= 48 : !nal_type || nal_type >= 24)) return LITEWEBRTC_P2P_PROTOCOL;
        if (f & 128) {
            if (r->fu) return LITEWEBRTC_P2P_PROTOCOL;
            uint8_t nal[2] = {hevc ? (uint8_t)((p[0] & 0x81) | (nal_type << 1)) : (uint8_t)((p[0] & 0xe0) | nal_type), hevc ? p[1] : 0};
            int rc = store(r, nal, base, 1);
            if (rc) return rc;
            r->fu = 1;
        } else if (!r->fu) return LITEWEBRTC_P2P_PROTOCOL;
        if (f & 64) r->fu = 0;
        return store(r, p + base + 1, n - base - 1, 0);
    }
    if (r->fu) return LITEWEBRTC_P2P_PROTOCOL;
    if (type == (hevc ? 48u : 24u)) {
        p += base; n -= base;
        if (n < 2 + base) return LITEWEBRTC_P2P_PROTOCOL;
        while (n) {
            if (n < 2) return LITEWEBRTC_P2P_PROTOCOL;
            size_t length = get16(p);
            p += 2; n -= 2;
            if (length < base || length > n) return LITEWEBRTC_P2P_PROTOCOL;
            unsigned inner = hevc ? (p[0] >> 1) & 63 : p[0] & 31;
            if ((p[0] & 128) || (hevc ? inner >= 48 || !(p[1] & 7) : !inner || inner >= 24))
                return LITEWEBRTC_P2P_PROTOCOL;
            int rc = store(r, p, length, 1);
            if (rc) return rc;
            p += length; n -= length;
        }
        return 0;
    }
    if (hevc ? type >= 48 : !type || type >= 24) return LITEWEBRTC_P2P_PROTOCOL;
    return store(r, p, n, 1);
}
