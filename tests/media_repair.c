#define _POSIX_C_SOURCE 200809L
#include "internal.h"
#include "litewebrtc_reorder.h"
#include "litewebrtc_rtcp.h"
#include "litewebrtc_retransmit.h"
#include "litewebrtc_recovery.h"
#include "rtp_packet.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define CHECK(x) do{if(!(x)){fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x);exit(1);}}while(0)
static litewebrtc_reorder *reorder;
static litewebrtc_retransmit *cache;
static unsigned delivered,feedbacks,rtp_received;
static uint16_t expected;
static uint8_t saved_cipher[1500];static size_t cipher_size;static int verify_cipher;static unsigned blocks;
static int admit(const litewebrtc_p2p_peer *p,const void *b,size_t n,uint16_t hint,void *u)
{
    (void)p;(void)hint;(void)u;const uint8_t *v=b;
    if(n>=12 && v[0]>>6==2 && lw_get16(v+2)==100) {
        if(verify_cipher)CHECK(n==cipher_size && !memcmp(saved_cipher,b,n));
        else{memcpy(saved_cipher,b,n);cipher_size=n;}
        if(blocks){--blocks;return LITEWEBRTC_P2P_AGAIN;}
    }
    return 0;
}
static int ordered(const void *p,size_t n,void *u)
{(void)u;CHECK(n==16 && lw_get16((const uint8_t*)p+2)==expected);++expected;++delivered;return 0;}
static void feedback(const litewebrtc_rtcp_event *e,void *u)
{
    (void)u;if(e->kind!=LITEWEBRTC_RTCP_NACK)return;
    CHECK(e->media==7);++feedbacks;
    for(size_t i=0;i<e->fci_count;++i) {
        uint16_t seq=lw_get16(e->fci+4*i),mask=lw_get16(e->fci+4*i+2);
        CHECK(litewebrtc_retransmit_send(cache,e->media,seq)==0);
        for(unsigned j=0;j<16;++j)if(mask&(1u<<j))CHECK(litewebrtc_retransmit_send(cache,e->media,(uint16_t)(seq+j+1))==0);
    }
}
static void received(litewebrtc_p2p_peer *p,int rtcp,const void *data,size_t n,void *u)
{
    (void)p;(void)u;
    if(rtcp){CHECK(litewebrtc_rtcp_parse(data,n,feedback,NULL)==0);return;}
    ++rtp_received;
    CHECK(litewebrtc_reorder_push(reorder,data,n,litewebrtc_p2p_now())==0);
}
static int send_feedback(const void *p,size_t n,void *u){return litewebrtc_p2p_send_packet(u,1,p,n);}
static void connect_pair(litewebrtc_p2p_context *ctx,litewebrtc_p2p_peer *a,litewebrtc_p2p_peer *b,char *offer)
{
    CHECK(litewebrtc_p2p_gather(a)==0 && litewebrtc_p2p_gather(b)==0);
    uint64_t end=litewebrtc_p2p_now()+4000;
    while((!litewebrtc_p2p_gathering_done(a)||!litewebrtc_p2p_gathering_done(b)) && litewebrtc_p2p_now()<end)CHECK(litewebrtc_p2p_poll(ctx,2)==0);
    char answer[LITEWEBRTC_P2P_MAX_SDP];
    CHECK(litewebrtc_p2p_get_local_description(a,LITEWEBRTC_P2P_OFFER,offer,LITEWEBRTC_P2P_MAX_SDP)==0);
    CHECK(litewebrtc_p2p_set_remote_description(b,LITEWEBRTC_P2P_OFFER,offer)==0);
    CHECK(litewebrtc_p2p_get_local_description(b,LITEWEBRTC_P2P_ANSWER,answer,sizeof(answer))==0);
    CHECK(litewebrtc_p2p_set_remote_description(a,LITEWEBRTC_P2P_ANSWER,answer)==0);
    end=litewebrtc_p2p_now()+5000;
    while((a->state!=LITEWEBRTC_P2P_CONNECTED||b->state!=LITEWEBRTC_P2P_CONNECTED) && litewebrtc_p2p_now()<end)CHECK(litewebrtc_p2p_poll(ctx,2)==0);
    CHECK(a->state==LITEWEBRTC_P2P_CONNECTED && b->state==LITEWEBRTC_P2P_CONNECTED);
}
static void send_rtp(litewebrtc_p2p_peer *p,uint16_t seq)
{uint8_t b[16]={0x80,96,0,0,0,0,0,1,0,0,0,7,'t','e','s','t'};lw_put16(b+2,seq);CHECK(litewebrtc_p2p_send_packet(p,0,b,16)==0);}
int main(void)
{
    CHECK(litewebrtc_retransmit_supported()==LITEWEBRTC_HAS_RETRANSMIT);
    CHECK(litewebrtc_p2p_recovery_supported()==LITEWEBRTC_HAS_RECOVERY);
    if(!LITEWEBRTC_HAS_REORDER || !LITEWEBRTC_HAS_RTCP_TOOLS || !LITEWEBRTC_HAS_RETRANSMIT || !LITEWEBRTC_HAS_RECOVERY) {
        puts("SKIP combined media repair requires four optional tools");return 77;
    }
    litewebrtc_p2p_config c;litewebrtc_p2p_config_init(&c);
    if(!litewebrtc_p2p_codec_supported(c.video_codec)){puts("SKIP no video codec");return 77;}
    c.data_channels=0;c.media=1;c.audio=0;c.bind_address="127.0.0.1";c.on_packet=received;c.incoming_queue_packets=8;
    litewebrtc_p2p_context *ctx=NULL;litewebrtc_p2p_peer *a=NULL,*b=NULL;
    CHECK(litewebrtc_p2p_context_create(&ctx)==0);
    CHECK(litewebrtc_p2p_peer_create(ctx,&a,&c)==0 && litewebrtc_p2p_peer_create(ctx,&b,&c)==0);
    CHECK(litewebrtc_p2p_set_rtcp_feedback(a,7,0)==0 && litewebrtc_p2p_set_rtcp_feedback(b,5,0)==0);
    CHECK(litewebrtc_p2p_set_srtp_replay_window(a,128)==0 && litewebrtc_p2p_set_srtp_replay_window(b,128)==0);
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    litewebrtc_p2p_datagram_admission hook={admit,NULL,0};CHECK(litewebrtc_p2p_set_datagram_admission(a,&hook)==0);
#else
    (void)admit;
#endif
    char offer[LITEWEBRTC_P2P_MAX_SDP],old_offer[LITEWEBRTC_P2P_MAX_SDP];connect_pair(ctx,a,b,offer);strcpy(old_offer,offer);
    unsigned v,au;CHECK(litewebrtc_p2p_get_rtcp_feedback(a,&v,&au)==0 && v==5 && au==0);
    CHECK(strstr(offer,"a=rtcp-fb:96 nack") && strstr(offer,"a=rtcp-rsize"));
    litewebrtc_reorder_config rc;litewebrtc_reorder_config_init(&rc);rc.wait_ms=1000;rc.packets=128;
    CHECK(litewebrtc_reorder_create(&reorder,&rc)==0);
    litewebrtc_retransmit_config cc;litewebrtc_retransmit_config_init(&cc);cc.packets=128;cc.max_age_ms=3000;
    CHECK(litewebrtc_retransmit_create(&cache,a,&cc)==0);
    expected=99;send_rtp(a,99);uint64_t end=litewebrtc_p2p_now()+1000;
    while(!delivered && litewebrtc_p2p_now()<end){CHECK(litewebrtc_p2p_poll(ctx,2)==0);int r=litewebrtc_reorder_pump(reorder,litewebrtc_p2p_now(),8,ordered,NULL);CHECK(r==0||r==LITEWEBRTC_P2P_AGAIN);}
    CHECK(delivered==1);
    send_rtp(a,100);
    /* Deterministic network loss before SRTP authentication, in the real ICE
     * receive queue. No production test hook or linker wrappers. */
    end=litewebrtc_p2p_now()+1000;int dropped=0;
    while(!dropped && litewebrtc_p2p_now()<end){
        pthread_mutex_lock(&b->lock);
        if(b->queued){datagram *d=&b->incoming[b->read_index];CHECK(lw_get16(d->bytes+2)==100);b->read_index=(b->read_index+1)%b->config.incoming_queue_packets;--b->queued;dropped=1;}
        pthread_mutex_unlock(&b->lock);struct timespec t={0,1000000};nanosleep(&t,NULL);
    }
    CHECK(dropped);send_rtp(a,101);
    uint16_t missing[4];int n=0;end=litewebrtc_p2p_now()+1000;
    while(!n && litewebrtc_p2p_now()<end){CHECK(litewebrtc_p2p_poll(ctx,2)==0);n=litewebrtc_reorder_missing(reorder,missing,4);}
    CHECK(n==1 && missing[0]==100);verify_cipher=1;
    litewebrtc_rtcp_feedback_config fc;litewebrtc_rtcp_feedback_config_init(&fc);fc.sender=8;fc.media=7;
    litewebrtc_rtcp_feedback *fb=NULL;CHECK(litewebrtc_rtcp_feedback_create(&fb,&fc)==0);
    CHECK(litewebrtc_rtcp_feedback_nack(fb,missing,(size_t)n,litewebrtc_p2p_now(),send_feedback,b)==0);
    end=litewebrtc_p2p_now()+1000;
    while(delivered<3 && litewebrtc_p2p_now()<end){CHECK(litewebrtc_p2p_poll(ctx,2)==0);int r=litewebrtc_reorder_pump(reorder,litewebrtc_p2p_now(),8,ordered,NULL);CHECK(r==0||r==LITEWEBRTC_P2P_AGAIN);}
    CHECK(delivered==3 && feedbacks==1);
    /* Delay a lost ciphertext beyond libSRTP's default 64-packet replay
     * window, but inside the explicitly configured 128-packet window. */
    send_rtp(a,102);dropped=0;end=litewebrtc_p2p_now()+1000;
    while(!dropped && litewebrtc_p2p_now()<end){
        pthread_mutex_lock(&b->lock);
        if(b->queued){datagram *d=&b->incoming[b->read_index];CHECK(lw_get16(d->bytes+2)==102);b->read_index=(b->read_index+1)%b->config.incoming_queue_packets;--b->queued;dropped=1;}
        pthread_mutex_unlock(&b->lock);struct timespec t={0,1000000};nanosleep(&t,NULL);
    }
    CHECK(dropped);
    unsigned callbacks_before=rtp_received;
    for(unsigned i=103;i<173;++i){
        send_rtp(a,(uint16_t)i);uint64_t end_packet=litewebrtc_p2p_now()+1000;
        while(rtp_received<callbacks_before+i-102 && litewebrtc_p2p_now()<end_packet)CHECK(litewebrtc_p2p_poll(ctx,2)==0);
        CHECK(rtp_received==callbacks_before+i-102);
    }
    CHECK(rtp_received==callbacks_before+70);
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    blocks=1;
    /* Use sequence 100 to exercise identical ciphertext AGAIN retry; already
     * authenticated duplicates remain rejected at the receiver. */
    CHECK(litewebrtc_retransmit_send(cache,7,100)==LITEWEBRTC_P2P_AGAIN);
    CHECK(litewebrtc_retransmit_send(cache,7,100)==0);
#endif
    CHECK(litewebrtc_retransmit_send(cache,7,102)==0);
    uint64_t end_late=litewebrtc_p2p_now()+1000;
    while(rtp_received==callbacks_before+70 && litewebrtc_p2p_now()<end_late)CHECK(litewebrtc_p2p_poll(ctx,2)==0);
    CHECK(rtp_received==callbacks_before+71);
    litewebrtc_reorder_info ri;CHECK(litewebrtc_reorder_get_info(reorder,&ri)==0 && ri.queued==71);
    litewebrtc_retransmit_info ci;CHECK(litewebrtc_retransmit_get_info(cache,&ci)==0 && ci.resent==(LITEWEBRTC_HAS_DATAGRAM_ADMISSION?3u:2u) && ci.stored==74);
    CHECK(litewebrtc_retransmit_send(cache,7,90)==LITEWEBRTC_P2P_INVALID);
    CHECK(litewebrtc_retransmit_destroy(cache)==0);cache=NULL;
    cc.max_age_ms=1;CHECK(litewebrtc_retransmit_create(&cache,a,&cc)==0);
    send_rtp(a,173);struct timespec pause={0,4000000};nanosleep(&pause,NULL);
    CHECK(litewebrtc_retransmit_send(cache,7,173)==LITEWEBRTC_P2P_TIMEOUT);
    litewebrtc_p2p_config invalid=c;invalid.incoming_queue_packets=0;
    CHECK(litewebrtc_p2p_peer_rebuild(&a,&invalid)==LITEWEBRTC_P2P_INVALID && a->state==LITEWEBRTC_P2P_CONNECTED);
    CHECK(litewebrtc_p2p_peer_rebuild(&a,NULL)==0 && litewebrtc_p2p_peer_rebuild(&b,NULL)==0);
    CHECK(litewebrtc_retransmit_send(cache,7,100)==LITEWEBRTC_P2P_STATE);
    connect_pair(ctx,a,b,offer);
    char *old=strstr(old_offer,"a=ice-ufrag:"),*fresh=strstr(offer,"a=ice-ufrag:");CHECK(old && fresh);
    CHECK(strncmp(old,fresh,strcspn(old,"\r\n")));
    CHECK(litewebrtc_p2p_get_rtcp_feedback(a,&v,&au)==0 && v==5);
    /* Rebuild after explicit close, codec/direction replacement, and fresh
     * repeated sessions. No cache or old media sequence is carried over. */
    for(unsigned i=0;i<8;++i){
        CHECK(litewebrtc_p2p_close(a)==0 && litewebrtc_p2p_close(b)==0);
        c.video_direction=(i&1)?LITEWEBRTC_P2P_SENDRECV:LITEWEBRTC_P2P_INACTIVE;
        CHECK(litewebrtc_p2p_peer_rebuild(&a,&c)==0 && litewebrtc_p2p_peer_rebuild(&b,&c)==0);
        connect_pair(ctx,a,b,offer);
    }
    CHECK(litewebrtc_rtcp_feedback_destroy(fb)==0 && litewebrtc_retransmit_destroy(cache)==0 && litewebrtc_reorder_destroy(reorder)==0);
    CHECK(litewebrtc_p2p_peer_destroy(a)==0 && litewebrtc_p2p_peer_destroy(b)==0 && litewebrtc_p2p_context_destroy(ctx)==0);
    puts("PASS authenticated NACK, exact SRTP retransmit, reorder recovery, feedback SDP and explicit peer rebuild");return 0;
}
