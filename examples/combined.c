#include "easy_p2p.h"
#include "easy_ws.h"
#include <stdio.h>

/* Link this program against the single liblitewebrtc.a archive. */
int main(void)
{
    ep2p_context *ctx = NULL;
    int rc = ep2p_context_create(&ctx);
    if (rc) { fprintf(stderr, "P2P: %s\n", ep2p_strerror(rc)); return 1; }
    ews_config config;
    ews_config_init(&config);
    config.url = "ws://127.0.0.1/";
    ews *socket = NULL;
    rc = ews_create(&socket, &config);
    if (rc) fprintf(stderr, "WS: %s\n", ews_strerror(rc));
    if (socket) ews_destroy(socket);
    int cleanup = ep2p_context_destroy(ctx);
    if (rc || cleanup) return 1;
    puts("P2P and WS initialized from one archive");
    return 0;
}
