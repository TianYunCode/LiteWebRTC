#define _POSIX_C_SOURCE 200809L
#include "litewebrtc_p2p.h"
#include "litewebrtc_diagnostics.h"
#include "litewebrtc_features.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x); exit(1); } } while (0)
typedef struct {
    litewebrtc_p2p_peer *peer;
    unsigned blocks, received, reenter;
    int error;
    size_t size;
    uint8_t ciphertext[1500];
} fixture;
static uint64_t now(void)
{ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000; }
static int admit(const litewebrtc_p2p_peer *p,const void *data,size_t size,uint16_t hint,void *user)
{
    fixture *f=user; CHECK(p && hint==3 && size<=sizeof(f->ciphertext));
    if (f->reenter) {
        f->reenter=0;
        uint8_t nested[16]={0x80,96,0,20,0,0,0,1,0,0,0,7,'t','e','s','t'};
        CHECK(litewebrtc_p2p_send_packet(f->peer,0,nested,sizeof(nested))==LITEWEBRTC_P2P_STATE);
        CHECK(litewebrtc_p2p_close(f->peer)==LITEWEBRTC_P2P_STATE);
        CHECK(litewebrtc_p2p_peer_destroy(f->peer)==LITEWEBRTC_P2P_STATE);
        CHECK(litewebrtc_p2p_set_datagram_admission(f->peer,NULL)==LITEWEBRTC_P2P_STATE);
    }
    if (f->size) CHECK(size==f->size && !memcmp(data,f->ciphertext,size));
    if (f->blocks) {
        --f->blocks; memcpy(f->ciphertext,data,size); f->size=size;
        return LITEWEBRTC_P2P_AGAIN;
    }
    f->size=0; return f->error;
}
static void packet(litewebrtc_p2p_peer *p,int rtcp,const void *data,size_t size,void *user)
{
    (void)p; CHECK(!rtcp && size==16 && !memcmp((const uint8_t*)data+12,"test",4));
    ++((fixture*)user)->received;
}
static void wait_packets(litewebrtc_p2p_context *ctx,fixture *f,unsigned count)
{
    uint64_t end=now()+2000;
    while(f->received<count && now()<end) CHECK(litewebrtc_p2p_poll(ctx,2)==0);
    CHECK(f->received==count);
}
int main(void)
{
    litewebrtc_p2p_config c; litewebrtc_p2p_config_init(&c);
    CHECK(sizeof(void*)!=8 || sizeof(c)==296);
    litewebrtc_p2p_context *ctx=NULL; litewebrtc_p2p_peer *a=NULL,*b=NULL;
    CHECK(litewebrtc_p2p_context_create(&ctx)==0);
    if (!LITEWEBRTC_HAS_DATAGRAM_ADMISSION) {
        CHECK(litewebrtc_p2p_peer_create(ctx,&a,&c)==0);
        litewebrtc_p2p_datagram_admission hook={admit,NULL,3}, out;
        CHECK(!litewebrtc_p2p_datagram_admission_supported());
        CHECK(litewebrtc_p2p_set_datagram_admission(a,&hook)==LITEWEBRTC_P2P_DISABLED);
        CHECK(litewebrtc_p2p_set_datagram_admission(a,NULL)==0);
        CHECK(litewebrtc_p2p_get_datagram_admission(a,&out)==LITEWEBRTC_P2P_DISABLED && !out.callback);
        CHECK(litewebrtc_p2p_peer_destroy(a)==0);
        CHECK(litewebrtc_p2p_context_destroy(ctx)==0);
        puts("PASS disabled admission; config ABI unchanged"); return 0;
    }
    if (!LITEWEBRTC_MEDIA || !litewebrtc_p2p_codec_supported(c.video_codec)) {
        CHECK(litewebrtc_p2p_context_destroy(ctx)==0);
        puts("PASS admission enabled without video"); return 0;
    }
    fixture f={0}; c.data_channels=c.audio=0; c.media=1;
    c.bind_address="127.0.0.1"; c.incoming_queue_packets=4; c.on_packet=packet; c.user=&f;
    litewebrtc_p2p_datagram_admission hook={admit,&f,3}, saved;
    CHECK(litewebrtc_p2p_peer_create(ctx,&a,&c)==0);
    CHECK(litewebrtc_p2p_set_datagram_admission(a,&hook)==0);
    CHECK(litewebrtc_p2p_close(a)==0);
    CHECK(litewebrtc_p2p_get_datagram_admission(a,&saved)==0 && saved.callback==admit && saved.user==&f && saved.burst_hint_packets==3);
    CHECK(litewebrtc_p2p_peer_create(ctx,&b,&c)==0);
    CHECK(litewebrtc_p2p_set_datagram_admission(b,&hook)==0);
    CHECK(litewebrtc_p2p_peer_destroy(a)==0);
    litewebrtc_p2p_peer *reused=NULL;
    CHECK(litewebrtc_p2p_peer_create(ctx,&reused,&c)==0);
    CHECK(litewebrtc_p2p_get_datagram_admission(reused,&saved)==0 && !saved.callback && !saved.user);
    CHECK(litewebrtc_p2p_peer_destroy(reused)==0);
    a=b; b=NULL; f.peer=a;
    CHECK(litewebrtc_p2p_peer_create(ctx,&b,&c)==0);
    CHECK(litewebrtc_p2p_set_datagram_admission(b,NULL)==0);
    litewebrtc_p2p_config copied;
    CHECK(litewebrtc_p2p_get_config(a,&copied)==0 && copied.user==c.user && copied.mtu==c.mtu);
    CHECK(litewebrtc_p2p_gather(a)==0 && litewebrtc_p2p_gather(b)==0);
    CHECK(litewebrtc_p2p_set_datagram_admission(a,NULL)==LITEWEBRTC_P2P_STATE);
    uint64_t end=now()+4000;
    while ((!litewebrtc_p2p_gathering_done(a)||!litewebrtc_p2p_gathering_done(b)) && now()<end) CHECK(litewebrtc_p2p_poll(ctx,2)==0);
    char offer[LITEWEBRTC_P2P_MAX_SDP],answer[LITEWEBRTC_P2P_MAX_SDP];
    CHECK(litewebrtc_p2p_get_local_description(a,LITEWEBRTC_P2P_OFFER,offer,sizeof(offer))==0);
    CHECK(litewebrtc_p2p_set_remote_description(b,LITEWEBRTC_P2P_OFFER,offer)==0);
    CHECK(litewebrtc_p2p_get_local_description(b,LITEWEBRTC_P2P_ANSWER,answer,sizeof(answer))==0);
    CHECK(litewebrtc_p2p_set_remote_description(a,LITEWEBRTC_P2P_ANSWER,answer)==0);
    end=now()+4000;
    while ((litewebrtc_p2p_get_state(a)!=LITEWEBRTC_P2P_CONNECTED||litewebrtc_p2p_get_state(b)!=LITEWEBRTC_P2P_CONNECTED) && now()<end) CHECK(litewebrtc_p2p_poll(ctx,2)==0);
    CHECK(litewebrtc_p2p_get_state(a)==LITEWEBRTC_P2P_CONNECTED && litewebrtc_p2p_get_state(b)==LITEWEBRTC_P2P_CONNECTED);
    uint8_t rtp[16]={0x80,96,0,1,0,0,0,1,0,0,0,7,'t','e','s','t'};
    f.blocks=2; f.reenter=1;
    CHECK(litewebrtc_p2p_send_packet(a,0,rtp,sizeof(rtp))==LITEWEBRTC_P2P_AGAIN);
    CHECK(litewebrtc_p2p_send_packet(a,0,rtp,sizeof(rtp))==LITEWEBRTC_P2P_AGAIN);
    litewebrtc_p2p_diagnostics d;
    CHECK(litewebrtc_p2p_get_diagnostics(a,&d)==(LITEWEBRTC_HAS_DIAGNOSTICS?0:LITEWEBRTC_P2P_DISABLED));
#if LITEWEBRTC_HAS_DIAGNOSTICS
    CHECK(d.send_backpressure==2 && d.media_pending_bytes==26 && !d.media_packets_sent && !d.send_errors);
#endif
    CHECK(litewebrtc_p2p_send_packet(a,0,rtp,sizeof(rtp))==0); wait_packets(ctx,&f,1);
    rtp[3]=2; f.blocks=1;
    CHECK(litewebrtc_p2p_send_packet(a,0,rtp,sizeof(rtp))==LITEWEBRTC_P2P_AGAIN);
    CHECK(litewebrtc_p2p_discard_pending_packet(a)==0); f.size=0;
    rtp[3]=3; CHECK(litewebrtc_p2p_send_packet(a,0,rtp,sizeof(rtp))==0);
    f.error=LITEWEBRTC_P2P_SYSTEM; rtp[3]=4;
    CHECK(litewebrtc_p2p_send_packet(a,0,rtp,sizeof(rtp))==LITEWEBRTC_P2P_SYSTEM);
    f.error=LITEWEBRTC_P2P_NOMEM; rtp[3]=5;
    CHECK(litewebrtc_p2p_send_packet(a,0,rtp,sizeof(rtp))==LITEWEBRTC_P2P_NOMEM);
    f.error=12345; rtp[3]=6;
    CHECK(litewebrtc_p2p_send_packet(a,0,rtp,sizeof(rtp))==LITEWEBRTC_P2P_SYSTEM);
    f.error=0; rtp[3]=7;
    CHECK(litewebrtc_p2p_send_packet(a,0,rtp,sizeof(rtp))==0); wait_packets(ctx,&f,3);
    CHECK(litewebrtc_p2p_get_diagnostics(a,&d)==(LITEWEBRTC_HAS_DIAGNOSTICS?0:LITEWEBRTC_P2P_DISABLED));
#if LITEWEBRTC_HAS_DIAGNOSTICS
    CHECK(d.send_errors==3 && d.send_backpressure==3 && d.media_packets_sent==3 && !d.media_pending_bytes);
    CHECK(d.last_error_stage==LITEWEBRTC_STAGE_ICE && d.last_error==12345 && d.state_changes==2);
    CHECK(d.ice_state_name && d.peer_bytes && d.incoming_queue_bytes );
    CHECK(strnlen(d.local_candidate,sizeof(d.local_candidate)) < sizeof(d.local_candidate));
    CHECK(strnlen(d.remote_candidate,sizeof(d.remote_candidate)) < sizeof(d.remote_candidate));
    CHECK(litewebrtc_p2p_get_diagnostics(b,&d)==0 && d.media_packets_received==3 && d.incoming_high_water_packets<=4);
#endif
    CHECK(litewebrtc_p2p_close(a)==0 && litewebrtc_p2p_close(a)==0);
    CHECK(litewebrtc_p2p_get_datagram_admission(a,&saved)==0 && saved.callback==admit && saved.user==&f);
    CHECK(litewebrtc_p2p_get_config(a,&copied)==0 && copied.user==c.user);
    CHECK(litewebrtc_p2p_peer_destroy(a)==0 && litewebrtc_p2p_peer_destroy(b)==0);
    CHECK(litewebrtc_p2p_context_destroy(ctx)==0);
    puts("PASS admission retry, reentry, errors, close/slot reuse, diagnostics and config ABI"); return 0;
}
