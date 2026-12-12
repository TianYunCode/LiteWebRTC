#include "internal.h"
#include "litewebrtc_retransmit.h"
#include "rtp_packet.h"
#include <stdlib.h>
#include <string.h>
int litewebrtc_retransmit_supported(void) { return LITEWEBRTC_HAS_RETRANSMIT; }
void litewebrtc_retransmit_config_init(litewebrtc_retransmit_config *c)
{ if(c)*c=(litewebrtc_retransmit_config){16,1200,300}; }
#if LITEWEBRTC_HAS_RETRANSMIT
typedef struct { uint64_t at; size_t n; uint32_t ssrc; uint16_t seq; } cached;
struct litewebrtc_retransmit {
    litewebrtc_p2p_peer *peer;
    litewebrtc_retransmit_config config;
    litewebrtc_retransmit_info info;
    unsigned next;
    int busy;
    cached entries[];
};
static litewebrtc_retransmit *caches[LITEWEBRTC_P2P_MAX_PEERS];
static uint8_t *packet(litewebrtc_retransmit *c,unsigned i)
{ return (uint8_t *)(c->entries+c->config.packets)+(size_t)i*c->config.max_packet_size; }
void litewebrtc_retransmit_record(litewebrtc_p2p_peer *p,const void *data,size_t n)
{
    for(unsigned i=0;i<LITEWEBRTC_P2P_MAX_PEERS;++i) {
        litewebrtc_retransmit *c=caches[i];if(!c || c->peer!=p)continue;
        if(n>c->config.max_packet_size){++c->info.too_large;return;}
        const uint8_t *b=data;unsigned at=c->next;
        if(c->entries[at].n)++c->info.overwritten;else ++c->info.cached_packets;
        c->entries[at]=(cached){litewebrtc_p2p_now(),n,lw_get32(b+8),lw_get16(b+2)};
        memcpy(packet(c,at),data,n);c->next=(at+1)%c->config.packets;++c->info.stored;return;
    }
}
void litewebrtc_retransmit_detach(litewebrtc_p2p_peer *p)
{
    for(unsigned i=0;i<LITEWEBRTC_P2P_MAX_PEERS;++i)if(caches[i] && caches[i]->peer==p) {
        litewebrtc_retransmit *c=caches[i];c->peer=NULL;c->info.cached_packets=0;
        memset(c->entries,0,c->config.packets*sizeof(cached));caches[i]=NULL;
    }
}
int litewebrtc_retransmit_create(litewebrtc_retransmit **out,litewebrtc_p2p_peer *p,const litewebrtc_retransmit_config *cfg)
{
    if(!out)return LITEWEBRTC_P2P_INVALID;
    *out=NULL;
    if(!p || !cfg || !cfg->packets || cfg->packets>4096 || cfg->max_packet_size<22 || cfg->max_packet_size>1500)
        return LITEWEBRTC_P2P_INVALID;
    if(p->context->busy || litewebrtc_admission_busy(p) || !p->ice || p->state>=LITEWEBRTC_P2P_FAILED)
        return LITEWEBRTC_P2P_STATE;
    unsigned slot=LITEWEBRTC_P2P_MAX_PEERS;
    for(unsigned i=0;i<LITEWEBRTC_P2P_MAX_PEERS;++i) {
        if(caches[i] && caches[i]->peer==p)return LITEWEBRTC_P2P_STATE;
        if(!caches[i])slot=i;
    }
    if(slot==LITEWEBRTC_P2P_MAX_PEERS)return LITEWEBRTC_P2P_AGAIN;
    size_t n=sizeof(litewebrtc_retransmit)+cfg->packets*(sizeof(cached)+cfg->max_packet_size);
    litewebrtc_retransmit *c=calloc(1,n);if(!c)return LITEWEBRTC_P2P_NOMEM;
    c->peer=p;c->config=*cfg;c->info.allocation_bytes=n;caches[slot]=c;*out=c;return 0;
}
int litewebrtc_retransmit_send(litewebrtc_retransmit *c,uint32_t ssrc,uint16_t seq)
{
    if(!c)return LITEWEBRTC_P2P_INVALID;
    litewebrtc_p2p_peer *p=c->peer;
    if(c->busy || !p || litewebrtc_admission_busy(p) || p->state!=LITEWEBRTC_P2P_CONNECTED || !p->ice || p->pending_media.length)
        return LITEWEBRTC_P2P_STATE;
    for(unsigned offset=1;offset<=c->config.packets;++offset) {
        unsigned i=(c->next+c->config.packets-offset)%c->config.packets;cached *e=&c->entries[i];
        if(!e->n || e->ssrc!=ssrc || e->seq!=seq)continue;
        if(c->config.max_age_ms && litewebrtc_p2p_now()-e->at>=c->config.max_age_ms) {
            ++c->info.expired;return LITEWEBRTC_P2P_TIMEOUT;
        }
        ++c->info.hits;c->busy=1;int rc=litewebrtc_p2p_wire_send(p,packet(c,i),e->n);c->busy=0;
        if(!rc){++c->info.resent;DIAG(p,++p->diagnostics.media_packets_sent);}
        return rc;
    }
    ++c->info.misses;return LITEWEBRTC_P2P_INVALID;
}
int litewebrtc_retransmit_get_info(const litewebrtc_retransmit *c,litewebrtc_retransmit_info *o)
{ if(!c || !o)return LITEWEBRTC_P2P_INVALID;*o=c->info;return 0; }
int litewebrtc_retransmit_destroy(litewebrtc_retransmit *c)
{
    if(!c)return LITEWEBRTC_P2P_INVALID;
    if(c->busy || (c->peer && (c->peer->context->busy || litewebrtc_admission_busy(c->peer))))return LITEWEBRTC_P2P_STATE;
    for(unsigned i=0;i<LITEWEBRTC_P2P_MAX_PEERS;++i)if(caches[i]==c)caches[i]=NULL;
    free(c);return 0;
}
#else
void litewebrtc_retransmit_record(litewebrtc_p2p_peer *p,const void *b,size_t n) {(void)p;(void)b;(void)n;}
void litewebrtc_retransmit_detach(litewebrtc_p2p_peer *p){(void)p;}
int litewebrtc_retransmit_create(litewebrtc_retransmit **o,litewebrtc_p2p_peer *p,const litewebrtc_retransmit_config *c)
{(void)p;(void)c;if(o)*o=NULL;return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_retransmit_send(litewebrtc_retransmit *c,uint32_t s,uint16_t n)
{(void)c;(void)s;(void)n;return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_retransmit_get_info(const litewebrtc_retransmit *c,litewebrtc_retransmit_info *o)
{(void)c;if(o)memset(o,0,sizeof(*o));return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_retransmit_destroy(litewebrtc_retransmit *c){(void)c;return LITEWEBRTC_P2P_DISABLED;}
#endif
