#define _POSIX_C_SOURCE 200809L
#include "litewebrtc_retransmit.h"
#include "litewebrtc_features.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define CHECK(x) do { if(!(x)){fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x);exit(1);} } while(0)
static uint64_t now(void)
{struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;}
static unsigned received;
static void packet(litewebrtc_p2p_peer *p,int rtcp,const void *b,size_t n,void *u)
{(void)p;(void)u;CHECK(!rtcp && n==16 && !memcmp((const uint8_t*)b+12,"test",4));++received;}
int main(void)
{
    CHECK(litewebrtc_retransmit_supported()==LITEWEBRTC_HAS_RETRANSMIT);
    litewebrtc_retransmit_config cfg;litewebrtc_retransmit_config_init(&cfg);litewebrtc_retransmit *cache=NULL;
    if(!litewebrtc_retransmit_supported()){
        CHECK(litewebrtc_retransmit_create(&cache,NULL,&cfg)==LITEWEBRTC_P2P_DISABLED && !cache);
        puts("PASS retransmit disabled");return 0;
    }
    litewebrtc_p2p_config c;litewebrtc_p2p_config_init(&c);
    if(!litewebrtc_p2p_codec_supported(c.video_codec)){puts("SKIP no video codec");return 77;}
    c.data_channels=c.audio=0;c.media=1;c.bind_address="127.0.0.1";c.on_packet=packet;
    litewebrtc_p2p_context *ctx=NULL;litewebrtc_p2p_peer *a=NULL,*b=NULL;
    CHECK(litewebrtc_p2p_context_create(&ctx)==0);
    CHECK(litewebrtc_p2p_peer_create(ctx,&a,&c)==0 && litewebrtc_p2p_peer_create(ctx,&b,&c)==0);
    cfg.packets=2;cfg.max_age_ms=10000;CHECK(litewebrtc_p2p_set_srtp_replay_window(a,128)==0);
    unsigned replay;CHECK(litewebrtc_p2p_get_srtp_replay_window(a,&replay)==0 && replay==128);
    CHECK(litewebrtc_retransmit_create(&cache,a,&cfg)==0);
    litewebrtc_retransmit *duplicate=NULL;
    CHECK(litewebrtc_retransmit_create(&duplicate,a,&cfg)==LITEWEBRTC_P2P_STATE && !duplicate);
    CHECK(litewebrtc_p2p_gather(a)==0 && litewebrtc_p2p_gather(b)==0);
    uint64_t end=now()+4000;
    while((!litewebrtc_p2p_gathering_done(a)||!litewebrtc_p2p_gathering_done(b)) && now()<end)CHECK(litewebrtc_p2p_poll(ctx,2)==0);
    char offer[LITEWEBRTC_P2P_MAX_SDP],answer[LITEWEBRTC_P2P_MAX_SDP];
    CHECK(litewebrtc_p2p_get_local_description(a,LITEWEBRTC_P2P_OFFER,offer,sizeof(offer))==0);
    CHECK(litewebrtc_p2p_set_remote_description(b,LITEWEBRTC_P2P_OFFER,offer)==0);
    CHECK(litewebrtc_p2p_get_local_description(b,LITEWEBRTC_P2P_ANSWER,answer,sizeof(answer))==0);
    CHECK(litewebrtc_p2p_set_remote_description(a,LITEWEBRTC_P2P_ANSWER,answer)==0);
    end=now()+4000;
    while((litewebrtc_p2p_get_state(a)!=LITEWEBRTC_P2P_CONNECTED||litewebrtc_p2p_get_state(b)!=LITEWEBRTC_P2P_CONNECTED) && now()<end)CHECK(litewebrtc_p2p_poll(ctx,2)==0);
    CHECK(litewebrtc_p2p_get_state(a)==LITEWEBRTC_P2P_CONNECTED && litewebrtc_p2p_get_state(b)==LITEWEBRTC_P2P_CONNECTED);
    uint8_t rtp[16]={0x80,96,0,1,0,0,0,1,0,0,0,7,'t','e','s','t'};
    CHECK(litewebrtc_p2p_send_packet(a,0,rtp,sizeof(rtp))==0);
    end=now()+1000;while(received<1 && now()<end)CHECK(litewebrtc_p2p_poll(ctx,2)==0);CHECK(received==1);
    /* Already authenticated packet is intentionally a replay at the receiver;
     * retransmit send succeeds without a second SRTP protect, while libSRTP
     * correctly suppresses duplicate delivery. Lost-packet recovery is tested
     * separately in media_repair before authentication. */
    CHECK(litewebrtc_retransmit_send(cache,7,1)==0);
    for(unsigned i=0;i<20;++i)CHECK(litewebrtc_p2p_poll(ctx,2)==0);
    CHECK(received==1);
    rtp[3]=2;CHECK(litewebrtc_p2p_send_packet(a,0,rtp,sizeof(rtp))==0);
    rtp[3]=3;CHECK(litewebrtc_p2p_send_packet(a,0,rtp,sizeof(rtp))==0);
    CHECK(litewebrtc_retransmit_send(cache,7,1)==LITEWEBRTC_P2P_INVALID);
    litewebrtc_retransmit_info info;
    CHECK(litewebrtc_retransmit_get_info(cache,&info)==0 && info.stored==3 && info.resent==1 && info.cached_packets==2 && info.overwritten==1);
    CHECK(litewebrtc_p2p_close(a)==0);
    CHECK(litewebrtc_retransmit_send(cache,7,3)==LITEWEBRTC_P2P_STATE);
    CHECK(litewebrtc_retransmit_destroy(cache)==0);
    CHECK(litewebrtc_p2p_peer_destroy(a)==0 && litewebrtc_p2p_peer_destroy(b)==0 && litewebrtc_p2p_context_destroy(ctx)==0);
    puts("PASS independent ciphertext cache, replay protection, bounded eviction and detach");return 0;
}
