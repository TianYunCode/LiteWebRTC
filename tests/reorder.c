#include "litewebrtc_reorder.h"
#include "litewebrtc_features.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do {if(!(x)){fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x);exit(1);}}while(0)
typedef struct {uint16_t seq[16];unsigned count,again;} fixture;
static int collect(const void *p,size_t n,void *u)
{fixture *f=u;CHECK(n==16 && f->count<16);if(f->again){--f->again;return LITEWEBRTC_P2P_AGAIN;}f->seq[f->count++]=(uint16_t)(((const uint8_t*)p)[2]<<8|((const uint8_t*)p)[3]);return 0;}
static void pkt(uint8_t p[16],uint16_t seq,uint32_t ssrc)
{memset(p,0,16);p[0]=0x80;p[1]=96;p[2]=seq>>8;p[3]=seq;p[7]=1;p[8]=ssrc>>24;p[9]=ssrc>>16;p[10]=ssrc>>8;p[11]=ssrc;p[12]='t';}
int main(void)
{
    CHECK(litewebrtc_reorder_supported()==LITEWEBRTC_HAS_REORDER);
    if(!litewebrtc_reorder_supported()){litewebrtc_reorder *r=NULL;litewebrtc_reorder_config c;litewebrtc_reorder_config_init(&c);CHECK(litewebrtc_reorder_create(&r,&c)==LITEWEBRTC_P2P_DISABLED);puts("PASS reorder disabled");return 0;}
    litewebrtc_reorder_config c;litewebrtc_reorder_config_init(&c);c.packets=4;c.wait_ms=10;
    litewebrtc_reorder *r=NULL;CHECK(litewebrtc_reorder_create(&r,&c)==0);
    uint8_t p[16];pkt(p,65534,7);CHECK(litewebrtc_reorder_push(r,p,16,100)==0);
    pkt(p,0,7);CHECK(litewebrtc_reorder_push(r,p,16,101)==0);
    pkt(p,0,7);CHECK(litewebrtc_reorder_push(r,p,16,102)==0);
    uint16_t missing[4];CHECK(litewebrtc_reorder_missing(r,missing,4)==1 && missing[0]==65535);
    fixture f={.again=1};CHECK(litewebrtc_reorder_pump(r,109,4,collect,&f)==LITEWEBRTC_P2P_AGAIN && !f.count);
    CHECK(litewebrtc_reorder_pump(r,110,1,collect,&f)==LITEWEBRTC_P2P_AGAIN && f.count==1);
    CHECK(litewebrtc_reorder_pump(r,111,4,collect,&f)==0 && f.count==2 && f.seq[0]==65534 && f.seq[1]==0);
    pkt(p,1,7);CHECK(litewebrtc_reorder_push(r,p,16,111)==0);
    pkt(p,2,7);CHECK(litewebrtc_reorder_push(r,p,16,111)==0);
    CHECK(litewebrtc_reorder_pump(r,120,4,collect,&f)==0 && f.count==4 && f.seq[2]==1 && f.seq[3]==2);
    litewebrtc_reorder_info info;CHECK(litewebrtc_reorder_get_info(r,&info)==0);
    CHECK(info.emitted==4 && info.missing==1 && info.duplicates==1 && info.queued==0 && info.allocation_bytes<7000);
    pkt(p,2,7);CHECK(litewebrtc_reorder_push(r,p,16,121)==0);
    pkt(p,4,9);CHECK(litewebrtc_reorder_push(r,p,16,122)==LITEWEBRTC_P2P_PROTOCOL);
    pkt(p,7,7);CHECK(litewebrtc_reorder_push(r,p,16,122)==LITEWEBRTC_P2P_AGAIN);
    pkt(p,5,7);CHECK(litewebrtc_reorder_push(r,p,16,122)==0);
    pkt(p,4,7);CHECK(litewebrtc_reorder_push(r,p,16,130)==0);
    CHECK(litewebrtc_reorder_push(r,p,16,131)==0); /* duplicate */
    CHECK(litewebrtc_reorder_pump(r,132,4,collect,&f)==LITEWEBRTC_P2P_AGAIN);
    CHECK(litewebrtc_reorder_pump(r,140,4,collect,&f)==0 && f.seq[4]==4 && f.seq[5]==5);
    CHECK(litewebrtc_reorder_get_info(r,&info)==0 && info.late==1 && info.overflows==1 && info.missing==2);
    CHECK(litewebrtc_reorder_reset(r)==0);
    /* Exhaustive small-window permutations exercise wrap and arbitrary
     * window sizes, with no network timing or codec assumptions. */
    for(unsigned round=0;round<2000;++round) {
        uint16_t base=(uint16_t)(65530+round);f=(fixture){0};
        pkt(p,base,7);CHECK(litewebrtc_reorder_push(r,p,16,0)==0);
        for(unsigned j=3;j>0;--j){pkt(p,(uint16_t)(base+j),7);CHECK(litewebrtc_reorder_push(r,p,16,j==3?1:2)==0);}
        CHECK(litewebrtc_reorder_pump(r,3,4,collect,&f)==0 && f.count==4);
        for(unsigned j=0;j<4;++j)CHECK(f.seq[j]==(uint16_t)(base+j));
        CHECK(litewebrtc_reorder_reset(r)==0);
    }
    CHECK(litewebrtc_reorder_reset(r)==0 && litewebrtc_reorder_destroy(r)==0);
    puts("PASS fixed-window RTP reorder, wrap, duplicate, missing, timeout and retry");return 0;
}
