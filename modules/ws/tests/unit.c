#include "internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x); exit(1); } } while(0)

static void ignore(ews *w, ews_message_type type, const void *p, size_t n, void *u)
{ (void)w; (void)type; (void)p; (void)n; (void)u; }

static void cleanup(ews *w)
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
        ews_config c; ews_config_init(&c); c.url=invalid[i];
        ews *w=NULL;
        CHECK(ews_create(&w,&c)==EWS_INVALID);
        CHECK(!w);
    }
    ews_config c; ews_config_init(&c); c.url="ws://localhost:12345/";
    const ews_header bad[]={{"Host","other"},{"Authorization","Bearer x\r\nX:y"},
        {"Sec-WebSocket-Extensions","permessage-deflate"},{"bad key","v"}};
    c.header_count=1;
    for(unsigned i=0;i<sizeof(bad)/sizeof(*bad);++i) {
        c.headers=&bad[i];
        ews *w=NULL;
        CHECK(ews_create(&w,&c)==EWS_INVALID);
        CHECK(!w);
    }
    c.headers=NULL; c.header_count=0;
    ews *w=NULL;
    CHECK(ews_create(&w,&c)==0);
    CHECK(ews_send(w,EWS_TEXT,"x",1)==EWS_STATE);
    CHECK(ews_destroy(w)==0);
}

static void http_vector(void)
{
    ews w={0};
    w.http=malloc(1024);
    CHECK(w.http);
    strcpy(w.accept,"s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    strcpy(w.http,"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n");
    CHECK(ews_parse_upgrade(&w)==0);
    free(w.http);
}

static void frames(void)
{
    uint8_t bytes[1024]; unsigned seed=912345;
    for(unsigned i=0;i<15000;++i) {
        ews w={0}; ews_config_init(&w.config);
        w.config.max_message_size=256;
        w.config.on_message=ignore;
        w.state=EWS_OPEN; w.head_need=2;
        size_t n=i%sizeof(bytes);
        for(size_t j=0;j<n;++j) { seed=seed*1664525+1013904223; bytes[j]=(uint8_t)(seed>>24); }
        for(size_t j=0;j<n;) {
            size_t chunk=1+(seed%23);
            if(chunk>n-j)chunk=n-j;
            int rc=ews_frame_input(&w,bytes+j,chunk);
            j+=chunk;
            if(rc || w.close_received) break;
        }
        cleanup(&w);
    }
}

int main(void)
{
    arguments(); http_vector(); frames();
    CHECK(ews_utf8((const unsigned char *)"\xe4\xb8\xad\xe6\x96\x87",6));
    CHECK(!ews_utf8((const unsigned char *)"\xed\xa0\x80",3));
    CHECK(!ews_utf8((const unsigned char *)"\xf4\x90\x80\x80",4));
    CHECK(!ews_utf8((const unsigned char *)"\xe2\x82",2));
    puts("PASS URL/header injection guards / HTTP RFC vector / UTF8 boundaries / 15000 split-frame corpus cases");
    return 0;
}
