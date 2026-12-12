#include "litewebrtc_rtcp.h"
#include "litewebrtc_features.h"
#include "rtp_packet.h"
#include "internal.h"
#include <stdlib.h>
#include <string.h>
int litewebrtc_rtcp_tools_supported(void) { return LITEWEBRTC_HAS_RTCP_TOOLS; }
void litewebrtc_rtcp_feedback_config_init(litewebrtc_rtcp_feedback_config *c)
{ if(c)*c=(litewebrtc_rtcp_feedback_config){0,0,20,500,16}; }
#if LITEWEBRTC_HAS_RTCP_TOOLS
int litewebrtc_p2p_set_rtcp_feedback(litewebrtc_p2p_peer *p,unsigned video,unsigned audio)
{
    if(!p || video>7 || (audio&~5u))return LITEWEBRTC_P2P_INVALID;
    if(p->context->busy || litewebrtc_admission_busy(p) || !p->ice || p->state!=LITEWEBRTC_P2P_NEW || p->gathering || p->local_set || p->remote_set)
        return LITEWEBRTC_P2P_STATE;
    p->feedback_video=video;p->feedback_audio=audio;return 0;
}
int litewebrtc_p2p_get_rtcp_feedback(const litewebrtc_p2p_peer *p,unsigned *video,unsigned *audio)
{
    if(!p || !video || !audio)return LITEWEBRTC_P2P_INVALID;
    *video=*audio=0;if(!p->remote_set)return LITEWEBRTC_P2P_STATE;
    *video=p->negotiated_feedback_video;*audio=p->negotiated_feedback_audio;return 0;
}
static int validate(const uint8_t *p,size_t n)
{
    if (!p || !n || n%4) return LITEWEBRTC_P2P_PROTOCOL;
    while(n) {
        if(n<4 || p[0]>>6!=2 || p[1]<192 || p[1]>223) return LITEWEBRTC_P2P_PROTOCOL;
        size_t full=((size_t)lw_get16(p+2)+1)*4, size=full;
        unsigned count=p[0]&31;
        if(full>n) return LITEWEBRTC_P2P_PROTOCOL;
        if(p[0]&32) {
            unsigned pad=p[full-1];
            if(full!=n || !pad || pad>full-4) return LITEWEBRTC_P2P_PROTOCOL;
            size-=pad;
        }
        if ((p[1]==200 && size!=28+count*24u) || (p[1]==201 && size!=8+count*24u) ||
            ((p[1]==205 || p[1]==206) && (size<12 || size%4)) ||
            (p[1]==205 && count==1 && size<16) || (p[1]==206 && count==1 && size!=12))
            return LITEWEBRTC_P2P_PROTOCOL;
        p+=full; n-=full;
    }
    return 0;
}
static litewebrtc_rtcp_report read_report(const uint8_t *p)
{
    int32_t lost=(int32_t)((uint32_t)p[5]<<16|(uint32_t)p[6]<<8|p[7]);
    if(lost&0x800000)lost-=0x1000000;
    return (litewebrtc_rtcp_report){lw_get32(p),p[4],lost,lw_get32(p+8),lw_get32(p+12),lw_get32(p+16),lw_get32(p+20)};
}
int litewebrtc_rtcp_parse(const void *data,size_t n,litewebrtc_rtcp_callback cb,void *u)
{
    if(!data || !cb)return LITEWEBRTC_P2P_INVALID;
    const uint8_t *p=data; int rc=validate(p,n); if(rc)return rc;
    while(n) {
        size_t full=((size_t)lw_get16(p+2)+1)*4, size=full;
        if(p[0]&32)size-=p[full-1];
        unsigned count=p[0]&31;
        litewebrtc_rtcp_event e={0}; e.kind=(litewebrtc_rtcp_kind)p[1];
        if(p[1]==200 || p[1]==201) {
            e.sender=lw_get32(p+4); e.report_count=count;
            size_t offset=p[1]==200?28:8;
            if(p[1]==200) { e.ntp_seconds=lw_get32(p+8);e.ntp_fraction=lw_get32(p+12);
                e.rtp_timestamp=lw_get32(p+16);e.packets=lw_get32(p+20);e.octets=lw_get32(p+24); }
            if(!count)cb(&e,u);
            for(unsigned i=0;i<count;++i) { e.has_report=1;e.report_index=i;e.report=read_report(p+offset+24*i);cb(&e,u); }
        } else if((p[1]==205 || p[1]==206) && count==1) {
            e.sender=lw_get32(p+4);e.media=lw_get32(p+8);
            if(p[1]==205) { e.fci=p+12;e.fci_count=(size-12)/4; }
            cb(&e,u);
        }
        p+=full;n-=full;
    }
    return 0;
}
int litewebrtc_rtcp_rr(void *out,size_t cap,uint32_t sender,const litewebrtc_rtcp_report *r,size_t count)
{
    if(!out || count>31 || (!r&&count) || cap<8+count*24)return LITEWEBRTC_P2P_INVALID;
    for(size_t i=0;i<count;++i)if(r[i].cumulative_lost < -8388608 || r[i].cumulative_lost>8388607)return LITEWEBRTC_P2P_INVALID;
    uint8_t *p=out;size_t n=8+count*24;p[0]=(uint8_t)(128|count);p[1]=201;lw_put16(p+2,(uint16_t)(n/4-1));lw_put32(p+4,sender);
    for(size_t i=0;i<count;++i) {
        uint8_t *b=p+8+24*i;uint32_t lost=(uint32_t)r[i].cumulative_lost;
        lw_put32(b,r[i].ssrc);b[4]=r[i].fraction_lost;b[5]=(uint8_t)(lost>>16);b[6]=(uint8_t)(lost>>8);b[7]=(uint8_t)lost;
        lw_put32(b+8,r[i].extended_sequence);lw_put32(b+12,r[i].jitter);lw_put32(b+16,r[i].last_sr);lw_put32(b+20,r[i].delay_since_sr);
    }
    return (int)n;
}
int litewebrtc_rtcp_rtt(uint32_t now,uint32_t lsr,uint32_t delay,uint32_t *ms)
{
    if(!ms)return LITEWEBRTC_P2P_INVALID;
    *ms=0;uint32_t elapsed=now-lsr;
    if(!lsr || elapsed>=0x80000000u || delay>elapsed)return LITEWEBRTC_P2P_AGAIN;
    *ms=(uint32_t)((uint64_t)(elapsed-delay)*1000/65536);return 0;
}
int litewebrtc_rtcp_sdes_cname(void *out,size_t cap,uint32_t sender,const char *cname)
{
    if(!out || !cname)return LITEWEBRTC_P2P_INVALID;
    size_t len=strnlen(cname,256);if(!len || len>255)return LITEWEBRTC_P2P_INVALID;
    size_t n=(11+len+3)&~(size_t)3;
    if(cap<n)return LITEWEBRTC_P2P_TOO_LARGE;
    uint8_t *p=out;memset(p,0,n);p[0]=0x81;p[1]=202;lw_put16(p+2,(uint16_t)(n/4-1));lw_put32(p+4,sender);
    p[8]=1;p[9]=(uint8_t)len;memcpy(p+10,cname,len);return (int)n;
}
struct litewebrtc_rtcp_tracker {
    uint32_t rate,ssrc,base,highest,lsr,previous_expected;
    uint64_t received,previous_received,late,now,sr_at;
    int64_t transit;
    uint64_t jitter16;
    int have,have_transit,have_sr;
    unsigned history,words;
    uint64_t seen[];
};
int litewebrtc_rtcp_tracker_create(litewebrtc_rtcp_tracker **out,uint32_t rate)
{ return litewebrtc_rtcp_tracker_create_ex(out,rate,64); }
int litewebrtc_rtcp_tracker_create_ex(litewebrtc_rtcp_tracker **out,uint32_t rate,unsigned history)
{
    if(!out)return LITEWEBRTC_P2P_INVALID;
    *out=NULL;if(!rate || rate>1000000 || history<64 || history>4096)return LITEWEBRTC_P2P_INVALID;
    unsigned words=(history+63)/64;
    litewebrtc_rtcp_tracker *t=calloc(1,sizeof(*t)+words*sizeof(uint64_t));if(!t)return LITEWEBRTC_P2P_NOMEM;
    t->rate=rate;t->history=history;t->words=words;*out=t;return 0;
}
static void advance_history(litewebrtc_rtcp_tracker *t,unsigned delta)
{
    if(delta>=t->history){memset(t->seen,0,t->words*sizeof(uint64_t));}
    else {
        unsigned whole=delta/64,bits=delta%64;
        for(unsigned at=t->words;at-- >0;) {
            uint64_t value=0;
            if(at>=whole){value=t->seen[at-whole]<<bits;if(bits && at>whole)value|=t->seen[at-whole-1]>>(64-bits);}
            t->seen[at]=value;
        }
    }
    t->seen[0]|=1;
}
static int tracker_time(litewebrtc_rtcp_tracker *t,uint64_t now)
{ if(now<t->now || now>UINT64_MAX/1000000)return 0;t->now=now;return 1; }
int litewebrtc_rtcp_tracker_push(litewebrtc_rtcp_tracker *t,const void *data,size_t n,uint64_t now)
{
    if(!t || !data)return LITEWEBRTC_P2P_INVALID;
    const uint8_t *p=data;if(!lw_rtp_valid(p,n))return LITEWEBRTC_P2P_PROTOCOL;
    uint32_t ssrc=lw_get32(p+8);uint16_t seq=lw_get16(p+2);
    if(t->have && t->ssrc!=ssrc)return LITEWEBRTC_P2P_PROTOCOL;
    if(!tracker_time(t,now))return LITEWEBRTC_P2P_INVALID;
    if(!t->have) { t->have=1;t->ssrc=ssrc;t->base=t->highest=seq;t->seen[0]=1; }
    else {
        unsigned delta=(uint16_t)(seq-(uint16_t)t->highest);
        if(delta && delta<32768) {
            if(UINT32_MAX-t->highest<=delta)return LITEWEBRTC_P2P_TOO_LARGE;
            t->highest+=delta;advance_history(t,delta);
        } else {
            unsigned back=(uint16_t)((uint16_t)t->highest-seq);
            if(back>=t->history || back>t->highest-t->base || (t->seen[back/64]&(UINT64_C(1)<<(back%64)))) { ++t->late;return 0; }
            t->seen[back/64]|=UINT64_C(1)<<(back%64);
        }
    }
    ++t->received;
    uint32_t arrival=(uint32_t)(now*t->rate/1000);
    uint32_t raw=arrival-lw_get32(p+4);
    int64_t transit=raw<0x80000000u?(int64_t)raw:(int64_t)raw-INT64_C(4294967296);
    if(t->have_transit) {
        int64_t d=transit-t->transit;
        if(d>INT32_MAX)d-=INT64_C(4294967296);else if(d<INT32_MIN)d+=INT64_C(4294967296);
        uint64_t magnitude=(uint64_t)(d<0?-d:d);
        t->jitter16=t->jitter16-((t->jitter16+8)>>4)+magnitude;
    }
    t->transit=transit;t->have_transit=1;return 0;
}
int litewebrtc_rtcp_tracker_sender_report(litewebrtc_rtcp_tracker *t,uint32_t ssrc,uint32_t sec,uint32_t frac,uint64_t now)
{
    if(!t)return LITEWEBRTC_P2P_INVALID;
    if(!t->have || t->ssrc!=ssrc)return LITEWEBRTC_P2P_STATE;
    if(!tracker_time(t,now))return LITEWEBRTC_P2P_INVALID;
    t->lsr=(sec<<16)|(frac>>16);t->sr_at=now;t->have_sr=1;return 0;
}
static int32_t total_lost(const litewebrtc_rtcp_tracker *t)
{
    int64_t lost=(int64_t)t->highest-t->base+1-(int64_t)t->received;
    return lost>8388607?8388607:lost< -8388608?-8388608:(int32_t)lost;
}
int litewebrtc_rtcp_tracker_report(litewebrtc_rtcp_tracker *t,uint64_t now,litewebrtc_rtcp_report *r)
{
    if(!t || !r)return LITEWEBRTC_P2P_INVALID;
    memset(r,0,sizeof(*r));if(!t->have)return LITEWEBRTC_P2P_STATE;
    if(!tracker_time(t,now))return LITEWEBRTC_P2P_INVALID;
    uint32_t expected=t->highest-t->base+1, interval=expected-t->previous_expected;
    int64_t lost=(int64_t)interval-(int64_t)(t->received-t->previous_received);
    uint64_t fraction=interval && lost>0?(uint64_t)lost*256/interval:0;
    r->ssrc=t->ssrc;r->fraction_lost=(uint8_t)(fraction>255?255:fraction);
    r->cumulative_lost=total_lost(t);r->extended_sequence=t->highest;r->jitter=(uint32_t)(t->jitter16>>4);
    r->last_sr=t->lsr;
    if(t->have_sr) { uint64_t delay=(now-t->sr_at)*65536/1000;r->delay_since_sr=delay>UINT32_MAX?UINT32_MAX:(uint32_t)delay; }
    t->previous_expected=expected;t->previous_received=t->received;return 0;
}
int litewebrtc_rtcp_tracker_get_info(const litewebrtc_rtcp_tracker *t,litewebrtc_rtcp_tracker_info *out)
{
    if(!t || !out)return LITEWEBRTC_P2P_INVALID;
    *out=(litewebrtc_rtcp_tracker_info){t->received,t->late,t->highest,(uint32_t)(t->jitter16>>4),t->have?total_lost(t):0,sizeof(*t)+t->words*sizeof(uint64_t)};return 0;
}
void litewebrtc_rtcp_tracker_destroy(litewebrtc_rtcp_tracker *t) { free(t); }
struct litewebrtc_rtcp_feedback {
    litewebrtc_rtcp_feedback_config config;
    uint64_t now,last_nack,last_pli;
    int have_nack,have_pli,busy,pending,aborting;
    size_t n;
    uint8_t packet[];
};
int litewebrtc_rtcp_feedback_create(litewebrtc_rtcp_feedback **out,const litewebrtc_rtcp_feedback_config *c)
{
    if(!out)return LITEWEBRTC_P2P_INVALID;
    *out=NULL;if(!c || !c->max_nack_sequences || c->max_nack_sequences>256)return LITEWEBRTC_P2P_INVALID;
    litewebrtc_rtcp_feedback *f=calloc(1,sizeof(*f)+12+c->max_nack_sequences*4u);
    if(!f)return LITEWEBRTC_P2P_NOMEM;
    f->config=*c;*out=f;return 0;
}
static int send_feedback(litewebrtc_rtcp_feedback *f,int kind,const uint8_t *p,size_t n,uint64_t now,litewebrtc_rtp_emit emit,void *u)
{
    if(f->busy)return LITEWEBRTC_P2P_STATE;
    if(f->aborting)return LITEWEBRTC_P2P_STATE;
    if(now<f->now)return LITEWEBRTC_P2P_INVALID;
    f->now=now;
    if(f->pending) {
        if(f->pending!=kind || f->n!=n || memcmp(f->packet,p,n))return LITEWEBRTC_P2P_STATE;
    } else {
        uint64_t last=kind==1?f->last_nack:f->last_pli;
        int have=kind==1?f->have_nack:f->have_pli;
        uint32_t interval=kind==1?f->config.nack_interval_ms:f->config.pli_interval_ms;
        if(have && now-last<interval)return LITEWEBRTC_P2P_AGAIN;
        memcpy(f->packet,p,n);f->n=n;f->pending=kind;
    }
    f->busy=1;int rc=emit(f->packet,f->n,u);f->busy=0;
    /* Even fatal emit may have consumed an SRTCP index. Keep pending until
     * caller explicitly cancels after synchronizing lower transport cleanup. */
    if(rc){if(rc!=LITEWEBRTC_P2P_AGAIN)f->aborting=1;return rc;}
    f->pending=0;
    if(kind==1){f->last_nack=now;f->have_nack=1;}else{f->last_pli=now;f->have_pli=1;}
    return 0;
}
int litewebrtc_rtcp_feedback_nack(litewebrtc_rtcp_feedback *f,const uint16_t *seq,size_t count,uint64_t now,litewebrtc_rtp_emit emit,void *u)
{
    if(!f || !seq || !emit || !count || count>f->config.max_nack_sequences)return LITEWEBRTC_P2P_INVALID;
    litewebrtc_rtcp_loss loss[256];size_t used=0;
    for(size_t i=0;i<count;++i) {
        int present=0;
        for(size_t j=0;j<used;++j) {
            unsigned d=(uint16_t)(seq[i]-loss[j].pid);
            if(!d){present=1;break;}
            if(d<=16){loss[j].blp|=(uint16_t)(1u<<(d-1));present=1;break;}
        }
        if(!present)loss[used++]=(litewebrtc_rtcp_loss){seq[i],0};
    }
    uint8_t packet[12+256*4];int n=litewebrtc_rtcp_nack(packet,sizeof(packet),f->config.sender,f->config.media,loss,used);
    return n<0?n:send_feedback(f,1,packet,(size_t)n,now,emit,u);
}
int litewebrtc_rtcp_feedback_pli(litewebrtc_rtcp_feedback *f,uint64_t now,litewebrtc_rtp_emit emit,void *u)
{
    if(!f || !emit)return LITEWEBRTC_P2P_INVALID;
    uint8_t p[12];int n=litewebrtc_rtcp_pli(p,sizeof(p),f->config.sender,f->config.media);
    return n<0?n:send_feedback(f,2,p,(size_t)n,now,emit,u);
}
int litewebrtc_rtcp_feedback_cancel(litewebrtc_rtcp_feedback *f)
{ if(!f)return LITEWEBRTC_P2P_INVALID;if(f->busy)return LITEWEBRTC_P2P_STATE;f->pending=f->aborting=0;return 0; }
int litewebrtc_rtcp_feedback_destroy(litewebrtc_rtcp_feedback *f)
{ if(!f)return LITEWEBRTC_P2P_INVALID;if(f->busy || f->pending)return LITEWEBRTC_P2P_STATE;free(f);return 0; }
#else
int litewebrtc_p2p_set_rtcp_feedback(litewebrtc_p2p_peer *p,unsigned v,unsigned a)
{(void)p;(void)v;(void)a;return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_p2p_get_rtcp_feedback(const litewebrtc_p2p_peer *p,unsigned *v,unsigned *a)
{(void)p;if(v)*v=0;if(a)*a=0;return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_rtcp_parse(const void *p,size_t n,litewebrtc_rtcp_callback cb,void *u)
{(void)p;(void)n;(void)cb;(void)u;return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_rtcp_rr(void *p,size_t n,uint32_t s,const litewebrtc_rtcp_report *r,size_t c)
{(void)p;(void)n;(void)s;(void)r;(void)c;return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_rtcp_rtt(uint32_t n,uint32_t l,uint32_t d,uint32_t *m)
{(void)n;(void)l;(void)d;if(m)*m=0;return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_rtcp_sdes_cname(void *o,size_t c,uint32_t s,const char *n)
{(void)o;(void)c;(void)s;(void)n;return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_rtcp_tracker_create(litewebrtc_rtcp_tracker **o,uint32_t r)
{(void)r;if(o)*o=NULL;return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_rtcp_tracker_create_ex(litewebrtc_rtcp_tracker **o,uint32_t r,unsigned h)
{(void)r;(void)h;if(o)*o=NULL;return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_rtcp_tracker_push(litewebrtc_rtcp_tracker *t,const void *p,size_t n,uint64_t a)
{(void)t;(void)p;(void)n;(void)a;return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_rtcp_tracker_sender_report(litewebrtc_rtcp_tracker *t,uint32_t s,uint32_t a,uint32_t f,uint64_t n)
{(void)t;(void)s;(void)a;(void)f;(void)n;return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_rtcp_tracker_report(litewebrtc_rtcp_tracker *t,uint64_t n,litewebrtc_rtcp_report *r)
{(void)t;(void)n;if(r)memset(r,0,sizeof(*r));return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_rtcp_tracker_get_info(const litewebrtc_rtcp_tracker *t,litewebrtc_rtcp_tracker_info *r)
{(void)t;if(r)memset(r,0,sizeof(*r));return LITEWEBRTC_P2P_DISABLED;}
void litewebrtc_rtcp_tracker_destroy(litewebrtc_rtcp_tracker *t){(void)t;}
int litewebrtc_rtcp_feedback_create(litewebrtc_rtcp_feedback **o,const litewebrtc_rtcp_feedback_config *c)
{(void)c;if(o)*o=NULL;return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_rtcp_feedback_nack(litewebrtc_rtcp_feedback *f,const uint16_t *s,size_t n,uint64_t t,litewebrtc_rtp_emit e,void *u)
{(void)f;(void)s;(void)n;(void)t;(void)e;(void)u;return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_rtcp_feedback_pli(litewebrtc_rtcp_feedback *f,uint64_t t,litewebrtc_rtp_emit e,void *u)
{(void)f;(void)t;(void)e;(void)u;return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_rtcp_feedback_cancel(litewebrtc_rtcp_feedback *f){(void)f;return LITEWEBRTC_P2P_DISABLED;}
int litewebrtc_rtcp_feedback_destroy(litewebrtc_rtcp_feedback *f){(void)f;return LITEWEBRTC_P2P_DISABLED;}
#endif
