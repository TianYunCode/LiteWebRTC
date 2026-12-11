#include "litewebrtc_ws.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void state(litewebrtc_ws *w, litewebrtc_ws_state s, int reason, void *user)
{
    (void)user;
    if (litewebrtc_ws_destroy(w) != LITEWEBRTC_WS_STATE || litewebrtc_ws_poll(w, 0) != LITEWEBRTC_WS_STATE) abort();
    fprintf(stderr, "state=%d reason=%d\n", s, reason);
    if (s == LITEWEBRTC_WS_OPEN) fprintf(stderr, "subprotocol=%s\n", litewebrtc_ws_get_subprotocol(w));
}

static void message(litewebrtc_ws *w, litewebrtc_ws_message_type type, const void *p, size_t n, void *user)
{
    (void)w; (void)user;
    printf("message %d %zu ", type, n);
    for (size_t i = 0; i < n; ++i) printf("%02x", ((const unsigned char *)p)[i]);
    putchar('\n');
    fflush(stdout);
}

static void pong(litewebrtc_ws *w, const void *p, size_t n, void *user)
{
    (void)w; (void)p; (void)user;
    fprintf(stderr, "pong=%zu\n", n);
}

static void writable(litewebrtc_ws *w, void *user)
{
    (void)w; (void)user;
    fprintf(stderr, "writable\n");
}

static void closed(litewebrtc_ws *w, uint16_t code, const void *p, size_t n, void *user)
{
    (void)w; (void)p; (void)n; (void)user;
    fprintf(stderr, "peer_close=%u\n", code);
}

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 5) {
        fprintf(stderr, "Usage: %s URL [TEXT|-] [CA_FILE|-] [MODE]\n", argv[0]);
        return 2;
    }
    const char *mode = argc > 4 ? argv[4] : "";
    litewebrtc_ws_config c;
    litewebrtc_ws_config_init(&c);
    c.url = argv[1];
    if (argc > 3 && strcmp(argv[3], "-")) c.ca_file = argv[3];
    c.connect_timeout_ms = c.idle_timeout_ms = 3500;
    c.close_timeout_ms = 500;
    c.on_state = state; c.on_message = message; c.on_pong = pong;
    c.on_writable = writable; c.on_close = closed;
    litewebrtc_ws_header header = {"X-Example", "LiteWebRTC"};
    c.headers = &header; c.header_count = 1;
    if (!strcmp(mode, "protocol")) c.subprotocol = "sample.v1";
    if (!strcmp(mode, "small")) c.max_message_size = 64;
    if (!strcmp(mode, "timeout")) c.connect_timeout_ms = c.idle_timeout_ms = 100;
    if (!strcmp(mode, "backpressure")) { c.max_send_queue = 256; c.buffered_low_threshold = 0; }

    litewebrtc_ws *w = NULL;
    int rc = litewebrtc_ws_create(&w, &c), sent = 0;
    if (rc) { fprintf(stderr, "%s\n", litewebrtc_ws_strerror(rc)); return -rc; }
    while (litewebrtc_ws_get_state(w) < LITEWEBRTC_WS_CLOSED && !rc) {
        rc = litewebrtc_ws_poll(w, 10);
        if (!rc && !sent && litewebrtc_ws_get_state(w) == LITEWEBRTC_WS_OPEN) {
            sent = 1;
            if (!strcmp(mode, "backpressure")) {
                char bin[160] = {0};
                if (litewebrtc_ws_send(w, LITEWEBRTC_WS_BINARY, bin, sizeof(bin)) ||
                    litewebrtc_ws_send(w, LITEWEBRTC_WS_BINARY, bin, sizeof(bin)) != LITEWEBRTC_WS_AGAIN ||
                    litewebrtc_ws_send(w, LITEWEBRTC_WS_BINARY, bin, 4096) != LITEWEBRTC_WS_TOO_LARGE) rc = LITEWEBRTC_WS_STATE;
            } else if (!strcmp(mode, "ping")) rc = litewebrtc_ws_ping(w, "hello", 5);
            else if (!strcmp(mode, "close")) rc = litewebrtc_ws_close(w, 1000, "done");
            else if (argc > 2 && strcmp(argv[2], "-")) rc = litewebrtc_ws_send(w, LITEWEBRTC_WS_TEXT, argv[2], strlen(argv[2]));
        }
    }
    litewebrtc_ws_stats stats;
    if (!litewebrtc_ws_get_stats(w, &stats)) fprintf(stderr, "messages=%llu/%llu queued=%u\n",
        (unsigned long long)stats.messages_sent, (unsigned long long)stats.messages_received, stats.queued_bytes);
    litewebrtc_ws_destroy(w);
    if (rc) { fprintf(stderr, "%s\n", litewebrtc_ws_strerror(rc)); return -rc; }
    return 0;
}
