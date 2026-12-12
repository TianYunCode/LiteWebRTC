#ifndef LITEWEBRTC_RTP_PACKET_INTERNAL_H
#define LITEWEBRTC_RTP_PACKET_INTERNAL_H
#include <stddef.h>
#include <stdint.h>
static inline uint16_t lw_get16(const uint8_t *p) { return (uint16_t)((unsigned)p[0] << 8 | p[1]); }
static inline uint32_t lw_get32(const uint8_t *p) { return (uint32_t)lw_get16(p) << 16 | lw_get16(p+2); }
static inline void lw_put16(uint8_t *p, uint16_t n) { p[0]=(uint8_t)(n>>8); p[1]=(uint8_t)n; }
static inline void lw_put32(uint8_t *p, uint32_t n) { lw_put16(p,(uint16_t)(n>>16)); lw_put16(p+2,(uint16_t)n); }
static inline int lw_rtp_valid(const uint8_t *p, size_t n)
{
    if (!p || n < 12 || p[0] >> 6 != 2 || (p[1] >= 192 && p[1] <= 223)) return 0;
    size_t at=12+(p[0]&15u)*4;
    if (at>n) return 0;
    if (p[0]&16) {
        if (n-at<4) return 0;
        size_t extra=4+(size_t)lw_get16(p+at+2)*4;
        if (extra>n-at) return 0;
        at+=extra;
    }
    if (p[0]&32) {
        unsigned pad=p[n-1]; if (!pad || pad>n-at) return 0; n-=pad;
    }
    return at<n;
}
#endif
