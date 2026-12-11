#include "internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x); exit(1); } } while(0)

static void ignore(litewebrtc_ws *w, litewebrtc_ws_message_type type, const void *p, size_t n, void *u)
{ (void)w; (void)type; (void)p; (void)n; (void)u; }

static void cleanup(litewebrtc_ws *w)
{
    free(w->message);
    free(w->http);
    while(w->head) { wire *next=w->head->next; free(w->head); w->head=next; }
}

static void arguments(void)
{
    static const char *invalid[] = {
        "http://localhost/", "ws://", "ws://a@localhost/", "ws://localhost/#x",
        "ws://localhost:65536/", "ws://localhost:/", "ws://localhost:0/",
        "ws://[:::]/", "ws://localhost/x\r\nX:y", "ws://localhost/ ",
        "ws://localhost/\\", "wss://localhost:1/\t"
    };
    for (unsigned i=0;i<sizeof(invalid)/sizeof(*invalid);++i) {
        litewebrtc_ws_config c; litewebrtc_ws_config_init(&c); c.url=invalid[i];
        litewebrtc_ws *w=NULL;
        CHECK(litewebrtc_ws_create(&w,&c)==LITEWEBRTC_WS_INVALID);
        CHECK(!w);
    }
    litewebrtc_ws_config c; litewebrtc_ws_config_init(&c); c.url="ws://localhost:12345/";
    const litewebrtc_ws_header bad[]={{"Host","other"},{"Authorization","Bearer x\r\nX:y"},
        {"Sec-WebSocket-Extensions","permessage-deflate"},{"bad key","v"}};
    c.header_count=1;
    for(unsigned i=0;i<sizeof(bad)/sizeof(*bad);++i) {
        c.headers=&bad[i];
        litewebrtc_ws *w=NULL;
        CHECK(litewebrtc_ws_create(&w,&c)==LITEWEBRTC_WS_INVALID);
        CHECK(!w);
    }
    c.headers=NULL; c.header_count=0;
    litewebrtc_ws *w=NULL;
    CHECK(litewebrtc_ws_create(&w,&c)==0);
    CHECK(litewebrtc_ws_send(w,LITEWEBRTC_WS_TEXT,"x",1)==LITEWEBRTC_WS_STATE);
    CHECK(litewebrtc_ws_destroy(w)==0);
}

static void http_vector(void)
{
    litewebrtc_ws w={0};
    w.http=malloc(1024);
    CHECK(w.http);
    strcpy(w.accept,"s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    strcpy(w.http,"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n");
    CHECK(litewebrtc_ws_parse_upgrade(&w)==0);
    free(w.http);
}

static void frames(void)
{
    uint8_t bytes[1024]; unsigned seed=912345;
    for(unsigned i=0;i<15000;++i) {
        litewebrtc_ws w={0}; litewebrtc_ws_config_init(&w.config);
        w.config.max_message_size=256;
        w.config.on_message=ignore;
        w.state=LITEWEBRTC_WS_OPEN; w.head_need=2;
        size_t n=i%sizeof(bytes);
        for(size_t j=0;j<n;++j) { seed=seed*1664525+1013904223; bytes[j]=(uint8_t)(seed>>24); }
        for(size_t j=0;j<n;) {
            size_t chunk=1+(seed%23);
            if(chunk>n-j)chunk=n-j;
            int rc=litewebrtc_ws_frame_input(&w,bytes+j,chunk);
            j+=chunk;
            if(rc || w.close_received) break;
        }
        cleanup(&w);
    }
}

int main(void)
{
    arguments(); http_vector(); frames();
    CHECK(litewebrtc_ws_utf8((const unsigned char *)"\xe4\xb8\xad\xe6\x96\x87",6));
    CHECK(!litewebrtc_ws_utf8((const unsigned char *)"\xed\xa0\x80",3));
    CHECK(!litewebrtc_ws_utf8((const unsigned char *)"\xf4\x90\x80\x80",4));
    CHECK(!litewebrtc_ws_utf8((const unsigned char *)"\xe2\x82",2));
    puts("PASS URL/header injection guards / HTTP RFC vector / UTF8 boundaries / 15000 split-frame corpus cases");
    return 0;
}
