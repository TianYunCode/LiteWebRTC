#include "rtp_codec.h"
#include <string.h>

/* RFC 7741. Sender uses a minimal descriptor, partition 0 for the entire
 * encoded frame. Receiver accepts optional I/L/T/K extensions from browsers. */
int litewebrtc_rtp_vp8_packetize(litewebrtc_rtp_sender *s, uint32_t ts, const void *data,
                                size_t size, litewebrtc_rtp_emit emit, void *user)
{
    const uint8_t *p = data;
    size_t offset = 0, room = s->max_packet_size - 13;
    while (offset < size) {
        size_t n = size - offset;
        if (n > room) n = room;
        uint8_t descriptor = offset ? 0 : 0x10;
        int rc = litewebrtc_rtp_emit_payload(s, ts, offset + n == size, &descriptor, 1, p + offset, n, emit, user);
        if (rc) return rc;
        offset += n;
    }
    return 0;
}

int litewebrtc_rtp_vp8_input(litewebrtc_rtp_receiver *r, const uint8_t *p, size_t n)
{
    if (!n || (p[0] & 0x40) || (p[0] & 15) > 8) return LITEWEBRTC_P2P_PROTOCOL;
    unsigned first = p[0];
    size_t at = 1;
    if (first & 0x80) {
        if (at >= n) return LITEWEBRTC_P2P_PROTOCOL;
        unsigned ext = p[at++];
        if (ext & 15) return LITEWEBRTC_P2P_PROTOCOL;
        if (ext & 0x80) {
            if (at >= n) return LITEWEBRTC_P2P_PROTOCOL;
            if (p[at++] & 0x80) { if (at >= n) return LITEWEBRTC_P2P_PROTOCOL; ++at; }
        }
        if (ext & 0x40) { if (at >= n) return LITEWEBRTC_P2P_PROTOCOL; ++at; }
        if (ext & 0x30) { if (at >= n) return LITEWEBRTC_P2P_PROTOCOL; ++at; }
    }
    if (at >= n) return LITEWEBRTC_P2P_PROTOCOL;
    if ((first & 0x10) && !(first & 15)) {
        if (r->started || r->used) return LITEWEBRTC_P2P_PROTOCOL;
        r->started = 1;
    }
    if (!r->started) return LITEWEBRTC_P2P_PROTOCOL;
    if (n - at > r->limit - r->used) return LITEWEBRTC_P2P_TOO_LARGE;
    memcpy(r->data + r->used, p + at, n - at);
    r->used += n - at;
    return 0;
}
