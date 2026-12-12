#include "litewebrtc_rtcp.h"
#include "litewebrtc_features.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do {if(!(x)){fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x);exit(1);}}while(0)
typedef struct {unsigned count;litewebrtc_rtcp_event events[8];} events;
static void capture(const litewebrtc_rtcp_event *e,void *u)
{events *x=u;CHECK(x->count<8);x->events[x->count++]=*e;}
typedef struct {unsigned calls,again;uint8_t packet[32];size_t n;} emit_state;
static int emit(const void *p,size_t n,void *u)
{emit_state *s=u;++s->calls;if(s->again){--s->again;memcpy(s->packet,p,n);s->n=n;return LITEWEBRTC_P2P_AGAIN;}CHECK(!s->n || (n==s->n&&!memcmp(p,s->packet,n)));memcpy(s->packet,p,n);s->n=n;return 0;}
static void rtp(uint8_t p[16],uint16_t seq,uint32_t ts)
{memset(p,0,16);p[0]=0x80;p[1]=96;p[2]=seq>>8;p[3]=seq;p[4]=ts>>24;p[5]=ts>>16;p[6]=ts>>8;p[7]=ts;p[11]=7;p[12]=1;}
static void ignore(const litewebrtc_rtcp_event *e,void *u){(void)e;(void)u;}
static int fail_emit(const void *p,size_t n,void *u){(void)p;(void)n;(void)u;return LITEWEBRTC_P2P_SYSTEM;}
int main(void)
{
    CHECK(litewebrtc_rtcp_tools_supported()==LITEWEBRTC_HAS_RTCP_TOOLS);
    if(!litewebrtc_rtcp_tools_supported()){puts("PASS RTCP tools disabled");return 0;}
    uint8_t b[1500];litewebrtc_rtcp_report in={7,64,-3,99,12,0x12340000,65535},out;
    int n=litewebrtc_rtcp_rr(b,sizeof(b),2,&in,1);CHECK(n==32);
    events x={0};CHECK(litewebrtc_rtcp_parse(b,n,capture,&x)==0 && x.count==1);
    CHECK(x.events[0].kind==LITEWEBRTC_RTCP_RR && x.events[0].sender==2 && x.events[0].report.cumulative_lost==-3 && x.events[0].report.jitter==12);
    int sdes=litewebrtc_rtcp_sdes_cname(b+n,sizeof(b)-(size_t)n,2,"device");CHECK(sdes==20);
    memset(&x,0,sizeof(x));CHECK(litewebrtc_rtcp_parse(b,(size_t)(n+sdes),capture,&x)==0 && x.count==1);
    litewebrtc_rtcp_loss loss={100,5};n=litewebrtc_rtcp_nack(b,sizeof(b),2,7,&loss,1);
    memset(&x,0,sizeof(x));CHECK(litewebrtc_rtcp_parse(b,n,capture,&x)==0 && x.count==1 && x.events[0].fci_count==1);
    uint8_t malformed[32];memcpy(malformed,b,(size_t)n);malformed[3]=2;
    memset(&x,0,sizeof(x));CHECK(litewebrtc_rtcp_parse(malformed,(size_t)n,capture,&x)==LITEWEBRTC_P2P_PROTOCOL && x.count==0);
    uint32_t rtt;CHECK(litewebrtc_rtcp_rtt(0x00030000,0x00010000,0x00008000,&rtt)==0 && rtt==1500);
    litewebrtc_rtcp_tracker *t=NULL;CHECK(litewebrtc_rtcp_tracker_create(&t,90000)==0);
    uint8_t p[16];rtp(p,10,9000);CHECK(litewebrtc_rtcp_tracker_push(t,p,16,100)==0);
    rtp(p,12,27000);CHECK(litewebrtc_rtcp_tracker_push(t,p,16,300)==0);
    CHECK(litewebrtc_rtcp_tracker_sender_report(t,7,10,0x20000000,310)==0);
    CHECK(litewebrtc_rtcp_tracker_report(t,510,&out)==0);
    CHECK(out.ssrc==7 && out.extended_sequence==12 && out.cumulative_lost==1 && out.fraction_lost==85 && out.last_sr==0x000a2000 && out.delay_since_sr==13107);
    rtp(p,11,18000);CHECK(litewebrtc_rtcp_tracker_push(t,p,16,520)==0);
    CHECK(litewebrtc_rtcp_tracker_push(t,p,16,521)==0);
    CHECK(litewebrtc_rtcp_tracker_report(t,530,&out)==0 && out.cumulative_lost==0 && out.fraction_lost==0);
    litewebrtc_rtcp_tracker_info ti;CHECK(litewebrtc_rtcp_tracker_get_info(t,&ti)==0 && ti.received==3 && ti.duplicates_or_late==1);
    CHECK(litewebrtc_rtcp_tracker_report(t,529,&out)==LITEWEBRTC_P2P_INVALID);
    litewebrtc_rtcp_tracker_destroy(t);CHECK(litewebrtc_rtcp_tracker_create(&t,8000)==0);
    rtp(p,65535,0xfffffff0u);CHECK(litewebrtc_rtcp_tracker_push(t,p,16,1000)==0);
    rtp(p,0,144);CHECK(litewebrtc_rtcp_tracker_push(t,p,16,1020)==0);
    CHECK(litewebrtc_rtcp_tracker_report(t,1020,&out)==0 && out.extended_sequence==65536 && out.jitter==0);
    litewebrtc_rtcp_tracker_destroy(t);CHECK(litewebrtc_rtcp_tracker_create_ex(&t,90000,128)==0);
    rtp(p,100,0);CHECK(litewebrtc_rtcp_tracker_push(t,p,16,0)==0);
    for(unsigned i=102;i<=200;++i){rtp(p,(uint16_t)i,90*i);CHECK(litewebrtc_rtcp_tracker_push(t,p,16,i)==0);}
    CHECK(litewebrtc_rtcp_tracker_report(t,200,&out)==0 && out.cumulative_lost==1);
    rtp(p,101,9090);CHECK(litewebrtc_rtcp_tracker_push(t,p,16,201)==0);
    CHECK(litewebrtc_rtcp_tracker_report(t,201,&out)==0 && out.cumulative_lost==0);
    CHECK(litewebrtc_rtcp_tracker_push(t,p,16,202)==0);
    CHECK(litewebrtc_rtcp_tracker_get_info(t,&ti)==0 && ti.received==101 && ti.duplicates_or_late==1);
    litewebrtc_rtcp_feedback_config c;litewebrtc_rtcp_feedback_config_init(&c);c.sender=2;c.media=7;
    litewebrtc_rtcp_feedback *f=NULL;CHECK(litewebrtc_rtcp_feedback_create(&f,&c)==0);
    uint16_t missing[]={10,11,12,30};emit_state es={.again=1};
    CHECK(litewebrtc_rtcp_feedback_nack(f,missing,4,100,emit,&es)==LITEWEBRTC_P2P_AGAIN);
    CHECK(litewebrtc_rtcp_feedback_nack(f,missing,4,101,emit,&es)==0 && es.calls==2);
    es.n=0;CHECK(litewebrtc_rtcp_feedback_pli(f,102,emit,&es)==0);
    CHECK(litewebrtc_rtcp_feedback_pli(f,103,emit,&es)==LITEWEBRTC_P2P_AGAIN);
    CHECK(litewebrtc_rtcp_feedback_pli(f,602,fail_emit,NULL)==LITEWEBRTC_P2P_SYSTEM);
    CHECK(litewebrtc_rtcp_feedback_pli(f,603,emit,&es)==LITEWEBRTC_P2P_STATE);
    CHECK(litewebrtc_rtcp_feedback_destroy(f)==LITEWEBRTC_P2P_STATE);
    CHECK(litewebrtc_rtcp_feedback_cancel(f)==0);
    /* Parse is transactional: a malformed trailing packet must not deliver
     * the valid leading RR. Exhaust truncation and all random length fields. */
    n=litewebrtc_rtcp_rr(b,sizeof(b),2,&in,1);b[n]=0x80;b[n+1]=201;b[n+2]=0;b[n+3]=20;
    memset(&x,0,sizeof(x));CHECK(litewebrtc_rtcp_parse(b,(size_t)n+4,capture,&x)==LITEWEBRTC_P2P_PROTOCOL && !x.count);
    unsigned seed=12345;
    for(unsigned round=0;round<12000;++round){
        size_t size=round%sizeof(b);for(size_t j=0;j<size;++j){seed=seed*1664525+1013904223;b[j]=(uint8_t)(seed>>24);}
        (void)litewebrtc_rtcp_parse(b,size,ignore,NULL);
    }
    CHECK(litewebrtc_rtcp_feedback_destroy(f)==0);litewebrtc_rtcp_tracker_destroy(t);
    puts("PASS RTCP RR/parse, malformed compound, RTT, jitter/loss, SR timing, bounded NACK/PLI cooldown and retry");return 0;
}
