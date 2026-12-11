#include "rtp_codec.h"
#include <stdlib.h>
#include <string.h>

static uint16_t get16(const uint8_t *p) { return (uint16_t)((unsigned)p[0] << 8 | p[1]); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)get16(p) << 16 | get16(p + 2); }
static void put16(uint8_t *p, uint16_t n) { p[0] = (uint8_t)(n >> 8); p[1] = (uint8_t)n; }
static void put32(uint8_t *p, uint32_t n) { put16(p, (uint16_t)(n >> 16)); put16(p + 2, (uint16_t)n); }

int litewebrtc_rtp_emit_payload(litewebrtc_rtp_sender *s, uint32_t ts, int marker, const uint8_t *prefix,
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
    if (!s || !data || !size || !emit || s->codec < LITEWEBRTC_P2P_H264 || (unsigned)s->codec >= LITEWEBRTC_P2P_CODEC_COUNT ||
        s->max_packet_size < 16 || s->max_packet_size > LITEWEBRTC_P2P_MAX_PACKET || s->payload_type > 127)
        return LITEWEBRTC_P2P_INVALID;
    if (!litewebrtc_p2p_codec_supported(s->codec)) return LITEWEBRTC_P2P_DISABLED;
    size_t room = s->max_packet_size - 12;
    const uint8_t *p = data;
    if (!litewebrtc_codec_video(s->codec))
        return size > room ? LITEWEBRTC_P2P_TOO_LARGE : litewebrtc_rtp_emit_payload(s, ts, 1, NULL, 0, p, size, emit, user);
    switch (s->codec) {
#if LITEWEBRTC_HAS_H264 || LITEWEBRTC_HAS_H265
    case LITEWEBRTC_P2P_H264: case LITEWEBRTC_P2P_H265:
        return litewebrtc_rtp_h26x_packetize(s, ts, data, size, emit, user);
#endif
#if LITEWEBRTC_HAS_VP8
    case LITEWEBRTC_P2P_VP8:
        return litewebrtc_rtp_vp8_packetize(s, ts, data, size, emit, user);
#endif
    default: return LITEWEBRTC_P2P_DISABLED;
    }
}

int litewebrtc_rtp_receiver_create(litewebrtc_rtp_receiver **out, litewebrtc_p2p_codec codec, uint8_t pt,
                             size_t limit, litewebrtc_rtp_frame frame, void *user)
{
    if (!out) return LITEWEBRTC_P2P_INVALID;
    *out = NULL;
    if (!frame || codec < LITEWEBRTC_P2P_H264 || (unsigned)codec >= LITEWEBRTC_P2P_CODEC_COUNT || pt > 127 || !limit || limit > 16u*1024u*1024u)
        return LITEWEBRTC_P2P_INVALID;
    if (!litewebrtc_p2p_codec_supported(codec)) return LITEWEBRTC_P2P_DISABLED;
    litewebrtc_rtp_receiver *r = calloc(1, sizeof(*r) + limit);
    if (!r) return LITEWEBRTC_P2P_NOMEM;
    r->codec = codec; r->pt = pt; r->limit = limit; r->frame = frame; r->user = user;
    *out = r;
    return 0;
}

void litewebrtc_rtp_receiver_destroy(litewebrtc_rtp_receiver *r) { free(r); }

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
    if (offset >= size) return LITEWEBRTC_P2P_PROTOCOL;
    uint32_t ts = get32(p + 4), ssrc = get32(p + 8);
    uint16_t seq = get16(p + 2);
    if (r->have && r->ssrc != ssrc) return LITEWEBRTC_P2P_PROTOCOL;
    if (r->have && (uint16_t)(seq - r->sequence) >= 32768) return 0;
    if (!r->have || ts != r->timestamp || !litewebrtc_codec_video(r->codec)) {
        r->used = 0; r->fu = r->lost = r->started = 0;
    } else if (seq != r->sequence) r->lost = 1;
    r->have = 1; r->ssrc = ssrc; r->timestamp = ts; r->sequence = (uint16_t)(seq + 1);
    if (r->lost) return 0;
    if (!litewebrtc_codec_video(r->codec)) {
        if (size - offset > r->limit) return LITEWEBRTC_P2P_TOO_LARGE;
        r->frame(p + offset, size - offset, ts, r->user);
        return 0;
    }
    int rc = LITEWEBRTC_P2P_DISABLED;
    switch (r->codec) {
#if LITEWEBRTC_HAS_H264 || LITEWEBRTC_HAS_H265
    case LITEWEBRTC_P2P_H264: case LITEWEBRTC_P2P_H265:
        rc = litewebrtc_rtp_h26x_input(r, p + offset, size - offset); break;
#endif
#if LITEWEBRTC_HAS_VP8
    case LITEWEBRTC_P2P_VP8:
        rc = litewebrtc_rtp_vp8_input(r, p + offset, size - offset); break;
#endif
    default: break;
    }
    if (!rc && (p[1] & 128)) {
        if (r->fu || !r->used) rc = LITEWEBRTC_P2P_PROTOCOL;
        else r->frame(r->data, r->used, ts, r->user);
        r->used = 0; r->started = 0;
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
