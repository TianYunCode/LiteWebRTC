/* Public API recipe: call from your owning event loop. This standalone sample
 * injects a gap/reorder, generates NACK, then accepts a recovered packet.
 * A real peer connects reorder_push to on_packet, emits RTCP through
 * send_packet(peer,1,...), parses inbound NACK and calls retransmit_send.
 * Do not simulate loss after SRTP authentication to test wire retransmission:
 * authenticated duplicate indexes are correctly rejected by libSRTP. */
#include "litewebrtc_reorder.h"
#include "litewebrtc_rtcp.h"
#include <stdio.h>
#include <string.h>
static litewebrtc_rtcp_tracker *tracker;
static uint64_t clock_ms;
static int output(const void *data,size_t size,void *user)
{
    (void)user;const uint8_t *p=data;
    printf("deliver RTP sequence=%u bytes=%zu\n",(unsigned)p[2]*256+p[3],size);return 0;
}
static void report(const litewebrtc_rtcp_event *e,void *u)
{(void)u;printf("RTCP type=%u sender=%u media=%u nack_entries=%zu\n",(unsigned)e->kind,e->sender,e->media,e->fci_count);}
static int control(const void *p,size_t n,void *u)
{(void)u;return litewebrtc_rtcp_parse(p,n,report,NULL);}
static int feed(litewebrtc_reorder *q,uint16_t seq,uint32_t timestamp)
{
    uint8_t p[16]={0x80,96,0,0,0,0,0,0,0,0,0,7,'d','a','t','a'};
    p[2]=(uint8_t)(seq>>8);p[3]=(uint8_t)seq;
    p[4]=(uint8_t)(timestamp>>24);p[5]=(uint8_t)(timestamp>>16);p[6]=(uint8_t)(timestamp>>8);p[7]=(uint8_t)timestamp;
    int rc=litewebrtc_rtcp_tracker_push(tracker,p,sizeof(p),clock_ms);
    return rc?rc:litewebrtc_reorder_push(q,p,sizeof(p),clock_ms);
}
int main(void)
{
    if(!litewebrtc_reorder_supported() || !litewebrtc_rtcp_tools_supported()){
        puts("Enable LITEWEBRTC_REORDER and LITEWEBRTC_RTCP_TOOLS for this example");return 0;
    }
    litewebrtc_reorder_config qc;litewebrtc_reorder_config_init(&qc);qc.packets=8;qc.wait_ms=50;
    litewebrtc_reorder *q=NULL;litewebrtc_rtcp_feedback *f=NULL;
    litewebrtc_rtcp_feedback_config fc;litewebrtc_rtcp_feedback_config_init(&fc);fc.sender=8;fc.media=7;
    int rc=litewebrtc_reorder_create(&q,&qc);
    if(!rc)rc=litewebrtc_rtcp_tracker_create(&tracker,90000);
    if(!rc)rc=litewebrtc_rtcp_feedback_create(&f,&fc);
    clock_ms=100;
    if(!rc)rc=feed(q,100,9000);
    if(!rc)rc=litewebrtc_reorder_pump(q,clock_ms,4,output,NULL);
    clock_ms=120;
    if(!rc)rc=feed(q,102,12600);
    uint16_t missing[8];int count=rc?rc:litewebrtc_reorder_missing(q,missing,8);
    if(count>0)rc=litewebrtc_rtcp_feedback_nack(f,missing,(size_t)count,clock_ms,control,NULL);
    clock_ms=125;
    if(!rc)rc=feed(q,101,10800);
    if(!rc)rc=litewebrtc_reorder_pump(q,clock_ms,4,output,NULL);
    /* Your event loop selects the report period (e.g. 1000 ms), feeds SR
     * timing into tracker_sender_report, and supplies actual NTP for SR.
     * If reduced-size RTCP wasn't negotiated, append SDES/CNAME and follow
     * compound RTCP rules; the library never silently advertises feedback. */
    litewebrtc_rtcp_report rr;uint8_t packet[64];
    if(!rc)rc=litewebrtc_rtcp_tracker_report(tracker,clock_ms,&rr);
    int n=rc?rc:litewebrtc_rtcp_rr(packet,sizeof(packet),8,&rr,1);
    if(n>0){
        int sdes=litewebrtc_rtcp_sdes_cname(packet+n,sizeof(packet)-(size_t)n,8,"sample");
        rc=sdes<0?sdes:control(packet,(size_t)(n+sdes),NULL);
    }
    litewebrtc_reorder_info info;
    if(q && !litewebrtc_reorder_get_info(q,&info))printf("reorder allocation=%zu bytes, queued=%u\n",info.allocation_bytes,info.queued);
    if(f){(void)litewebrtc_rtcp_feedback_cancel(f);(void)litewebrtc_rtcp_feedback_destroy(f);}
    if(q)(void)litewebrtc_reorder_destroy(q);
    litewebrtc_rtcp_tracker_destroy(tracker);
    if(rc)fprintf(stderr,"error=%d\n",rc);
    return rc?1:0;
}
