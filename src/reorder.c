#include "litewebrtc_reorder.h"
#include "litewebrtc_features.h"
#include "rtp_packet.h"
#include <stdlib.h>
#include <string.h>
int litewebrtc_reorder_supported(void) { return LITEWEBRTC_HAS_REORDER; }
void litewebrtc_reorder_config_init(litewebrtc_reorder_config *c)
{ if (c) *c=(litewebrtc_reorder_config){16,1200,30}; }
#if LITEWEBRTC_HAS_REORDER
typedef struct { uint64_t at; size_t n; uint16_t seq; } entry;
struct litewebrtc_reorder {
    litewebrtc_reorder_config config;
    litewebrtc_reorder_info info;
    uint64_t now;
    uint32_t ssrc;
    uint16_t next;
    int have, busy;
    entry entries[];
};
static uint8_t *bytes(litewebrtc_reorder *r, unsigned i)
{ return (uint8_t *)(r->entries+r->config.packets)+(size_t)i*r->config.max_packet_size; }
static int clock_ok(litewebrtc_reorder *r,uint64_t now)
{ if (now<r->now) return 0; r->now=now; return 1; }
int litewebrtc_reorder_create(litewebrtc_reorder **out,const litewebrtc_reorder_config *c)
{
    if (!out) return LITEWEBRTC_P2P_INVALID;
    *out=NULL;
    if (!c || c->packets<2 || c->packets>4096 || c->max_packet_size<12 || c->max_packet_size>1500 ||
        c->packets>(SIZE_MAX-sizeof(litewebrtc_reorder))/(sizeof(entry)+c->max_packet_size))
        return LITEWEBRTC_P2P_INVALID;
    size_t n=sizeof(litewebrtc_reorder)+c->packets*(sizeof(entry)+c->max_packet_size);
    litewebrtc_reorder *r=calloc(1,n); if (!r) return LITEWEBRTC_P2P_NOMEM;
    r->config=*c; r->info.allocation_bytes=n; *out=r; return 0;
}
int litewebrtc_reorder_push(litewebrtc_reorder *r,const void *data,size_t n,uint64_t now)
{
    if (!r || !data) return LITEWEBRTC_P2P_INVALID;
    if (r->busy) return LITEWEBRTC_P2P_STATE;
    if (n>r->config.max_packet_size) return LITEWEBRTC_P2P_TOO_LARGE;
    const uint8_t *p=data;
    if (!lw_rtp_valid(p,n)) return LITEWEBRTC_P2P_PROTOCOL;
    uint32_t ssrc=lw_get32(p+8); uint16_t seq=lw_get16(p+2);
    if (r->have && r->ssrc!=ssrc) return LITEWEBRTC_P2P_PROTOCOL;
    if (!clock_ok(r,now)) return LITEWEBRTC_P2P_INVALID;
    if (!r->have) { r->have=1; r->ssrc=ssrc; r->next=seq; }
    unsigned delta=(uint16_t)(seq-r->next);
    if (delta>=32768) { ++r->info.late; return 0; }
    if (delta>=r->config.packets) { ++r->info.overflows; return LITEWEBRTC_P2P_AGAIN; }
    /* Index by relative distance via scan: sequence wrap is independent of
     * window size, including non-power-of-two windows. */
    unsigned free_slot=r->config.packets;
    for (unsigned i=0;i<r->config.packets;++i) {
        entry *e=&r->entries[i];
        if (e->n && e->seq==seq) { ++r->info.duplicates; return 0; }
        if (!e->n) free_slot=i;
    }
    if (free_slot==r->config.packets) return LITEWEBRTC_P2P_AGAIN;
    r->entries[free_slot]=(entry){now,n,seq}; memcpy(bytes(r,free_slot),data,n); ++r->info.queued; return 0;
}
int litewebrtc_reorder_pump(litewebrtc_reorder *r,uint64_t now,unsigned budget,litewebrtc_rtp_emit emit,void *u)
{
    if (!r || !emit || !budget || budget>4096) return LITEWEBRTC_P2P_INVALID;
    if (r->busy) return LITEWEBRTC_P2P_STATE;
    if (!clock_ok(r,now)) return LITEWEBRTC_P2P_INVALID;
    while (r->info.queued && budget) {
        unsigned closest=0, distance=65536;
        for (unsigned i=0;i<r->config.packets;++i) if (r->entries[i].n) {
            unsigned d=(uint16_t)(r->entries[i].seq-r->next);
            if (d<distance) { distance=d; closest=i; }
        }
        if (distance) {
            /* The gap timer belongs to the earliest buffered successor. A
             * farther packet may have waited longer, but must not age out a
             * closer packet that arrived only moments ago. */
            if (now-r->entries[closest].at<r->config.wait_ms) return LITEWEBRTC_P2P_AGAIN;
            r->info.missing+=distance; r->next=(uint16_t)(r->next+distance);
        }
        entry *e=&r->entries[closest]; r->busy=1;
        int rc=emit(bytes(r,closest),e->n,u); r->busy=0;
        if (rc) return rc;
        e->n=0; ++r->next; --r->info.queued; ++r->info.emitted; --budget;
    }
    return r->info.queued ? LITEWEBRTC_P2P_AGAIN : 0;
}
int litewebrtc_reorder_missing(const litewebrtc_reorder *r,uint16_t *out,size_t cap)
{
    if (!r || (!out && cap) || cap>4096) return LITEWEBRTC_P2P_INVALID;
    unsigned furthest=0; size_t count=0;
    for (unsigned i=0;i<r->config.packets;++i) if (r->entries[i].n) {
        unsigned d=(uint16_t)(r->entries[i].seq-r->next); if (d>furthest) furthest=d;
    }
    for (unsigned d=0;d<furthest && count<cap;++d) {
        uint16_t seq=(uint16_t)(r->next+d); int found=0;
        for (unsigned i=0;i<r->config.packets;++i) if (r->entries[i].n && r->entries[i].seq==seq) { found=1; break; }
        if (!found) out[count++]=seq;
    }
    return (int)count;
}
int litewebrtc_reorder_get_info(const litewebrtc_reorder *r,litewebrtc_reorder_info *out)
{ if (!r || !out) return LITEWEBRTC_P2P_INVALID; *out=r->info; return 0; }
int litewebrtc_reorder_reset(litewebrtc_reorder *r)
{
    if (!r) return LITEWEBRTC_P2P_INVALID;
    if (r->busy) return LITEWEBRTC_P2P_STATE;
    memset(r->entries,0,r->config.packets*sizeof(entry));
    size_t n=r->info.allocation_bytes; memset(&r->info,0,sizeof(r->info)); r->info.allocation_bytes=n;
    r->have=0; r->now=0; return 0;
}
int litewebrtc_reorder_destroy(litewebrtc_reorder *r)
{ if (!r) return LITEWEBRTC_P2P_INVALID; if (r->busy) return LITEWEBRTC_P2P_STATE; free(r); return 0; }
#else
int litewebrtc_reorder_create(litewebrtc_reorder **out,const litewebrtc_reorder_config *c)
{ (void)c; if(out)*out=NULL; return LITEWEBRTC_P2P_DISABLED; }
int litewebrtc_reorder_push(litewebrtc_reorder *r,const void *p,size_t n,uint64_t t)
{ (void)r;(void)p;(void)n;(void)t;return LITEWEBRTC_P2P_DISABLED; }
int litewebrtc_reorder_pump(litewebrtc_reorder *r,uint64_t t,unsigned n,litewebrtc_rtp_emit e,void *u)
{ (void)r;(void)t;(void)n;(void)e;(void)u;return LITEWEBRTC_P2P_DISABLED; }
int litewebrtc_reorder_missing(const litewebrtc_reorder *r,uint16_t *p,size_t n)
{ (void)r;(void)p;(void)n;return LITEWEBRTC_P2P_DISABLED; }
int litewebrtc_reorder_get_info(const litewebrtc_reorder *r,litewebrtc_reorder_info *o)
{ (void)r;if(o)memset(o,0,sizeof(*o));return LITEWEBRTC_P2P_DISABLED; }
int litewebrtc_reorder_reset(litewebrtc_reorder *r) { (void)r;return LITEWEBRTC_P2P_DISABLED; }
int litewebrtc_reorder_destroy(litewebrtc_reorder *r) { (void)r;return LITEWEBRTC_P2P_DISABLED; }
#endif
