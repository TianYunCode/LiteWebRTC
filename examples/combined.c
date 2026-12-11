#include "litewebrtc_p2p.h"
#include "litewebrtc_ws.h"
#include <stdio.h>

/* Link this program against the single liblitewebrtc.a archive. */
int main(void)
{
    litewebrtc_p2p_context *ctx = NULL;
    int rc = litewebrtc_p2p_context_create(&ctx);
    if (rc) { fprintf(stderr, "P2P: %s\n", litewebrtc_p2p_strerror(rc)); return 1; }
    litewebrtc_ws_config config;
    litewebrtc_ws_config_init(&config);
    config.url = "ws://127.0.0.1/";
    litewebrtc_ws *socket = NULL;
    rc = litewebrtc_ws_create(&socket, &config);
    if (rc) fprintf(stderr, "WS: %s\n", litewebrtc_ws_strerror(rc));
    if (socket) litewebrtc_ws_destroy(socket);
    int cleanup = litewebrtc_p2p_context_destroy(ctx);
    if (rc || cleanup) return 1;
    puts("P2P and WS initialized from one archive");
    return 0;
}
