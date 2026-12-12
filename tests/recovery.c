#define _POSIX_C_SOURCE 200809L
#include "internal.h"
#include "litewebrtc_recovery.h"
#include "litewebrtc_resources.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#define CHECK(x) do{if(!(x)){fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x);exit(1);}}while(0)
static unsigned messages,channels;
static void channel(litewebrtc_p2p_peer *p,uint16_t id,const char *label,void *u)
{(void)p;(void)id;(void)u;CHECK(!strcmp(label,"rebuild"));++channels;}
static void message(litewebrtc_p2p_peer *p,uint16_t id,int text,const void *data,size_t n,void *u)
{(void)p;(void)id;(void)u;CHECK(!text && n==5 && !memcmp(data,"fresh",5));++messages;}
static void connect_pair(litewebrtc_p2p_context *ctx,litewebrtc_p2p_peer *a,litewebrtc_p2p_peer *b)
{
    CHECK(litewebrtc_p2p_gather(a)==0 && litewebrtc_p2p_gather(b)==0);
    uint64_t end=litewebrtc_p2p_now()+5000;
    while((!litewebrtc_p2p_gathering_done(a)||!litewebrtc_p2p_gathering_done(b)) && litewebrtc_p2p_now()<end)CHECK(litewebrtc_p2p_poll(ctx,2)==0);
    char offer[LITEWEBRTC_P2P_MAX_SDP],answer[LITEWEBRTC_P2P_MAX_SDP];
    CHECK(litewebrtc_p2p_get_local_description(a,LITEWEBRTC_P2P_OFFER,offer,sizeof(offer))==0);
    CHECK(litewebrtc_p2p_set_remote_description(b,LITEWEBRTC_P2P_OFFER,offer)==0);
    CHECK(litewebrtc_p2p_get_local_description(b,LITEWEBRTC_P2P_ANSWER,answer,sizeof(answer))==0);
    CHECK(litewebrtc_p2p_set_remote_description(a,LITEWEBRTC_P2P_ANSWER,answer)==0);
    end=litewebrtc_p2p_now()+5000;
    while((a->state!=LITEWEBRTC_P2P_CONNECTED||b->state!=LITEWEBRTC_P2P_CONNECTED) && litewebrtc_p2p_now()<end)CHECK(litewebrtc_p2p_poll(ctx,2)==0);
    CHECK(a->state==LITEWEBRTC_P2P_CONNECTED && b->state==LITEWEBRTC_P2P_CONNECTED);
}
int main(int argc,char **argv)
{
    juice_set_log_level(JUICE_LOG_LEVEL_ERROR);
    unsigned cycles=argc==2?(unsigned)strtoul(argv[1],NULL,10):4;CHECK(cycles>0&&cycles<=10000);
    litewebrtc_p2p_config c;litewebrtc_p2p_config_init(&c);
    CHECK(sizeof(void*)!=8 || sizeof(c)==296);
    litewebrtc_p2p_resources r;int rc=litewebrtc_p2p_estimate_resources(&c,&r);
    if(rc==LITEWEBRTC_P2P_DISABLED){puts("SKIP no usable default transport/codec");return 77;}
    CHECK(rc==0 && r.config_bytes==sizeof(c) && r.peer_bytes==sizeof(litewebrtc_p2p_peer));
    CHECK(r.peer_and_queues_bytes==r.peer_bytes+r.incoming_queue_bytes+r.outgoing_queue_bytes);
    printf("resources config=%zu context=%zu peer=%zu datagram=%zu peer+queues=%zu\n",r.config_bytes,r.context_bytes,r.peer_bytes,r.datagram_bytes,r.peer_and_queues_bytes);
    if(!litewebrtc_p2p_recovery_supported()){puts("PASS recovery disabled; resource estimate");return 0;}
    c.bind_address="127.0.0.1";c.incoming_queue_packets=c.outgoing_queue_packets=4;
    c.on_channel=channel;c.on_message=message;
    litewebrtc_p2p_context *ctx=NULL;litewebrtc_p2p_peer *a=NULL,*b=NULL;
    CHECK(litewebrtc_p2p_context_create(&ctx)==0 && litewebrtc_p2p_peer_create(ctx,&a,&c)==0 && litewebrtc_p2p_peer_create(ctx,&b,&c)==0);
    uint64_t start=litewebrtc_p2p_now();
    for(unsigned i=0;i<cycles;++i){
        connect_pair(ctx,a,b);
        if(c.data_channels){
            channels=messages=0;uint16_t id;litewebrtc_p2p_channel_config cc;litewebrtc_p2p_channel_config_init(&cc);
            CHECK(litewebrtc_p2p_channel_open(a,"rebuild",&cc,&id)==0);uint64_t end=litewebrtc_p2p_now()+2000;
            while(channels<2 && litewebrtc_p2p_now()<end)CHECK(litewebrtc_p2p_poll(ctx,2)==0);
            CHECK(channels==2 && litewebrtc_p2p_channel_send(a,id,0,"fresh",5)==0);
            while(!messages && litewebrtc_p2p_now()<end) { CHECK(litewebrtc_p2p_poll(ctx,2)==0); }
            CHECK(messages==1);
        }
        CHECK(litewebrtc_p2p_close(a)==0 && litewebrtc_p2p_close(b)==0);
        CHECK(litewebrtc_p2p_get_resources(a,&r)==0);
        CHECK(litewebrtc_p2p_peer_rebuild(&a,NULL)==0 && litewebrtc_p2p_peer_rebuild(&b,NULL)==0);
    }
    CHECK(litewebrtc_p2p_peer_destroy(a)==0 && litewebrtc_p2p_peer_destroy(b)==0);
    rc=LITEWEBRTC_P2P_AGAIN;uint64_t end=litewebrtc_p2p_now()+3000;
    while(rc==LITEWEBRTC_P2P_AGAIN && litewebrtc_p2p_now()<end){rc=litewebrtc_p2p_context_destroy(ctx);if(rc==LITEWEBRTC_P2P_AGAIN)CHECK(litewebrtc_p2p_poll(ctx,2)==0);}
    CHECK(rc==0);struct rusage usage;CHECK(getrusage(RUSAGE_SELF,&usage)==0);
    long long cpu_ms=(long long)usage.ru_utime.tv_sec*1000+usage.ru_utime.tv_usec/1000+
        (long long)usage.ru_stime.tv_sec*1000+usage.ru_stime.tv_usec/1000;
    printf("PASS rebuild cycles=%u wall_ms=%llu cpu_ms=%lld peak_rss_kib=%ld\n",cycles,(unsigned long long)(litewebrtc_p2p_now()-start),
        cpu_ms,(long)usage.ru_maxrss);
    return 0;
}
