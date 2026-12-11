#include "litewebrtc_rtp.h"
#include <stdlib.h>
#include <string.h>

static uint16_t get16(const uint8_t *p) { return (uint16_t)((unsigned)p[0] << 8 | p[1]); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)get16(p) << 16 | get16(p + 2); }
static void put16(uint8_t *p, uint16_t n) { p[0] = (uint8_t)(n >> 8); p[1] = (uint8_t)n; }
static void put32(uint8_t *p, uint32_t n) { put16(p, (uint16_t)(n >> 16)); put16(p + 2, (uint16_t)n); }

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

static int emit_payload(litewebrtc_rtp_sender *s, uint32_t ts, int marker, const uint8_t *prefix,
                        size_t prefix_size, const uint8_t *data, size_t size,
                        litewebrtc_rtp_emit emit, void *user)
{
    uint8_t packet[LITEWEBRTC_P2P_MAX_PACKET];
    packet[0] = 0x80;
    packet[1] = (uint8_t)(s->payload_type | (marker ? 128 : 0));
    put16(packet + 2, s->sequence); put32(packet + 4, ts); put32(packet + 8, s->ssrc);
    if (prefix_size) memcpy(packet + 12, prefix, prefix_size);
    memcpy(packet + 12 + prefix_size, data, size);
    int rc = emit(packet, 12 + prefix_size + size, user);
    if (!rc) ++s->sequence;
    return rc;
}

int litewebrtc_rtp_packetize(litewebrtc_rtp_sender *s, uint32_t ts, const void *data, size_t size,
                      litewebrtc_rtp_emit emit, void *user)
{
    if (!s || !data || !size || !emit || s->codec < LITEWEBRTC_P2P_H264 || s->codec > LITEWEBRTC_P2P_PCMU ||
        s->max_packet_size < 16 || s->max_packet_size > LITEWEBRTC_P2P_MAX_PACKET || s->payload_type > 127)
        return LITEWEBRTC_P2P_INVALID;
    size_t room = s->max_packet_size - 12;
    const uint8_t *p = data, *end = p + size;
    if (s->codec >= LITEWEBRTC_P2P_OPUS)
        return size > room ? LITEWEBRTC_P2P_TOO_LARGE : emit_payload(s, ts, 1, NULL, 0, p, size, emit, user);
    int hevc = s->codec == LITEWEBRTC_P2P_H265;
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
            int rc = emit_payload(s, ts, p == end, NULL, 0, nal, length, emit, user);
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
            int rc = emit_payload(s, ts, final && p == end, fu, overhead, part, n, emit, user);
            if (rc) return rc;
            part += n;
        }
    }
    return 0;
}

struct litewebrtc_rtp_receiver {
    litewebrtc_p2p_codec codec;
    uint8_t pt;
    int have, lost, fu;
    uint16_t sequence;
    uint32_t timestamp, ssrc;
    size_t used, limit;
    litewebrtc_rtp_frame frame;
    void *user;
    uint8_t data[];
};

int litewebrtc_rtp_receiver_create(litewebrtc_rtp_receiver **out, litewebrtc_p2p_codec codec, uint8_t pt,
                             size_t limit, litewebrtc_rtp_frame frame, void *user)
{
    if (!out) return LITEWEBRTC_P2P_INVALID;
    *out = NULL;
    if (!frame || codec < LITEWEBRTC_P2P_H264 || codec > LITEWEBRTC_P2P_PCMU || pt > 127 || !limit || limit > 16u*1024u*1024u)
        return LITEWEBRTC_P2P_INVALID;
    litewebrtc_rtp_receiver *r = calloc(1, sizeof(*r) + limit);
    if (!r) return LITEWEBRTC_P2P_NOMEM;
    r->codec = codec; r->pt = pt; r->limit = limit; r->frame = frame; r->user = user;
    *out = r;
    return 0;
}

void litewebrtc_rtp_receiver_destroy(litewebrtc_rtp_receiver *r) { free(r); }

static int store(litewebrtc_rtp_receiver *r, const uint8_t *p, size_t size, int start)
{
    static const uint8_t annex[] = {0, 0, 0, 1};
    if (size + (start ? 4u : 0u) > r->limit - r->used) return LITEWEBRTC_P2P_TOO_LARGE;
    if (start) { memcpy(r->data + r->used, annex, 4); r->used += 4; }
    memcpy(r->data + r->used, p, size); r->used += size;
    return 0;
}

static int video_payload(litewebrtc_rtp_receiver *r, const uint8_t *p, size_t n)
{
    int hevc = r->codec == LITEWEBRTC_P2P_H265;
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

int litewebrtc_rtp_push(litewebrtc_rtp_receiver *r, const void *packet, size_t size)
{
    if (!r || !packet) return LITEWEBRTC_P2P_INVALID;
    const uint8_t *p = packet;
    if (size < 12 || p[0] >> 6 != 2 || (p[1] & 127) != r->pt) return LITEWEBRTC_P2P_PROTOCOL;
    size_t offset = 12 + (p[0] & 15u) * 4;
    if (offset > size) return LITEWEBRTC_P2P_PROTOCOL;
    if (p[0] & 16) {
        if (size - offset < 4) return LITEWEBRTC_P2P_PROTOCOL;
        size_t extension = 4 + (size_t)get16(p + offset + 2) * 4;
        if (extension > size - offset) return LITEWEBRTC_P2P_PROTOCOL;
        offset += extension;
    }
    if (p[0] & 32) {
        unsigned padding = p[size - 1];
        if (!padding || padding > size - offset) return LITEWEBRTC_P2P_PROTOCOL;
        size -= padding;
    }
    if (offset == size) return LITEWEBRTC_P2P_PROTOCOL;
    uint32_t ts = get32(p + 4), ssrc = get32(p + 8);
    uint16_t seq = get16(p + 2);
    if (r->have && r->ssrc != ssrc) return LITEWEBRTC_P2P_PROTOCOL;
    if (r->have && (uint16_t)(seq - r->sequence) >= 32768) return 0;
    if (!r->have || ts != r->timestamp || r->codec >= LITEWEBRTC_P2P_OPUS) {
        r->used = 0; r->fu = r->lost = 0;
    } else if (seq != r->sequence) r->lost = 1;
    r->have = 1; r->ssrc = ssrc; r->timestamp = ts; r->sequence = (uint16_t)(seq + 1);
    if (r->lost) return 0;
    if (r->codec >= LITEWEBRTC_P2P_OPUS) {
        if (size - offset > r->limit) return LITEWEBRTC_P2P_TOO_LARGE;
        r->frame(p + offset, size - offset, ts, r->user);
        return 0;
    }
    int rc = video_payload(r, p + offset, size - offset);
    if (!rc && (p[1] & 128)) {
        if (r->fu) rc = LITEWEBRTC_P2P_PROTOCOL;
        else r->frame(r->data, r->used, ts, r->user);
        r->used = 0;
    }
    if (rc) { r->lost = 1; r->used = 0; }
    return rc;
}

static void feedback(uint8_t *p, unsigned fmt, size_t size, uint32_t sender, uint32_t media)
{
    p[0] = (uint8_t)(0x80 | fmt); p[1] = fmt == 1 ? 205 : 206;
    put16(p + 2, (uint16_t)(size / 4 - 1)); put32(p + 4, sender); put32(p + 8, media);
}

int litewebrtc_rtcp_pli(void *out, size_t capacity, uint32_t sender, uint32_t media)
{
    if (!out || capacity < 12) return LITEWEBRTC_P2P_INVALID;
    feedback(out, 1, 12, sender, media);
    ((uint8_t *)out)[1] = 206;
    return 12;
}

int litewebrtc_rtcp_nack(void *out, size_t capacity, uint32_t sender, uint32_t media,
                  const litewebrtc_rtcp_loss *loss, size_t count)
{
    if (!out || !loss || !count || capacity < 12 || count > 65533 || count > (capacity - 12) / 4)
        return LITEWEBRTC_P2P_INVALID;
    uint8_t *p = out;
    size_t size = 12 + count * 4;
    feedback(p, 1, size, sender, media);
    for (size_t i = 0; i < count; ++i) { put16(p + 12 + i * 4, loss[i].pid); put16(p + 14 + i * 4, loss[i].blp); }
    return (int)size;
}

int litewebrtc_rtcp_sr(void *out, size_t capacity, uint32_t sender, uint32_t ntp_seconds,
                 uint32_t ntp_fraction, uint32_t rtp_timestamp,
                 uint32_t packets, uint32_t payload_octets)
{
    if (!out || capacity < 28) return LITEWEBRTC_P2P_INVALID;
    uint8_t *p = out;
    p[0] = 0x80; p[1] = 200; put16(p + 2, 6);
    put32(p + 4, sender); put32(p + 8, ntp_seconds); put32(p + 12, ntp_fraction);
    put32(p + 16, rtp_timestamp); put32(p + 20, packets); put32(p + 24, payload_octets);
    return 28;
}
