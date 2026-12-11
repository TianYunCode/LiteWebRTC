#include "litewebrtc_p2p.h"

#include <stdio.h>
#include <string.h>

static int failed;
static int offerer;

static void state_changed(litewebrtc_p2p_peer *peer, litewebrtc_p2p_state state, int reason, void *user)
{
    (void)user;
    fprintf(stderr, "state %d (%s)\n", state, litewebrtc_p2p_strerror(reason));
    if (state == LITEWEBRTC_P2P_FAILED) {
        litewebrtc_p2p_stats stats;
        if (!litewebrtc_p2p_get_stats(peer, &stats))
            fprintf(stderr, "DTLS diagnostic: %d\n", stats.dtls_error);
        failed = 1;
    }
    if (state == LITEWEBRTC_P2P_CONNECTED && offerer && LITEWEBRTC_DATA_CHANNEL) {
        litewebrtc_p2p_channel_config config;
        uint16_t id;
        litewebrtc_p2p_channel_config_init(&config);
        failed = litewebrtc_p2p_channel_open(peer, "echo", &config, &id) != LITEWEBRTC_P2P_OK;
    }
}

static void channel_opened(litewebrtc_p2p_peer *peer, uint16_t id, const char *label, void *user)
{
    (void)user;
    fprintf(stderr, "channel %u (%s) opened\n", (unsigned)id, label);
    if (offerer)
        failed = litewebrtc_p2p_channel_send(peer, id, 1, "hello", 5) != LITEWEBRTC_P2P_OK;
}

static void message(litewebrtc_p2p_peer *peer, uint16_t id, int text, const void *data, size_t size, void *user)
{
    (void)user;
    fprintf(stderr, "received %zu bytes on channel %u\n", size, (unsigned)id);
    if (text && size <= 128) {
        fwrite(data, 1, size, stdout);
        putchar('\n');
        fflush(stdout);
    }
    if (!offerer)
        failed = litewebrtc_p2p_channel_send(peer, id, text, data, size) != LITEWEBRTC_P2P_OK;
}

static int exchange(litewebrtc_p2p_peer *p, litewebrtc_p2p_description_type type, int output)
{
    char sdp[LITEWEBRTC_P2P_MAX_SDP];
    if (output) {
        int rc = litewebrtc_p2p_get_local_description(p, type, sdp, sizeof(sdp));
        if (!rc) {
            printf("%s.\n", sdp);
            fflush(stdout);
        }
        return rc;
    }
    fputs("Paste remote SDP, then a line containing only a dot.\n", stderr);
    size_t used = 0;
    while (fgets(sdp + used, (int)(sizeof(sdp) - used), stdin)) {
        if (!strcmp(sdp + used, ".\n") || !strcmp(sdp + used, ".\r\n")) {
            sdp[used] = 0;
            return litewebrtc_p2p_set_remote_description(p, type, sdp);
        }
        used += strlen(sdp + used);
        if (used >= sizeof(sdp) - 1)
            break;
    }
    return LITEWEBRTC_P2P_PROTOCOL;
}

int main(int argc, char **argv)
{
    if (argc != 2 || (strcmp(argv[1], "offer") && strcmp(argv[1], "answer"))) {
        fprintf(stderr, "usage: %s offer|answer\n", argv[0]);
        return 1;
    }
    offerer = !strcmp(argv[1], "offer");
    litewebrtc_p2p_context *ctx = NULL;
    litewebrtc_p2p_peer *peer = NULL;
    litewebrtc_p2p_config config;
    litewebrtc_p2p_config_init(&config);
    config.on_state = state_changed;
    config.on_channel = channel_opened;
    config.on_message = message;
    int rc = litewebrtc_p2p_context_create(&ctx);
    if (!rc) rc = litewebrtc_p2p_peer_create(ctx, &peer, &config);
    if (!rc) rc = litewebrtc_p2p_gather(peer);
    if (!rc && !offerer) rc = exchange(peer, LITEWEBRTC_P2P_OFFER, 0);
    while (!rc && !litewebrtc_p2p_gathering_done(peer)) rc = litewebrtc_p2p_poll(ctx, 10);
    if (!rc) rc = exchange(peer, offerer ? LITEWEBRTC_P2P_OFFER : LITEWEBRTC_P2P_ANSWER, 1);
    if (!rc && offerer) rc = exchange(peer, LITEWEBRTC_P2P_ANSWER, 0);
    while (!rc && !failed && litewebrtc_p2p_get_state(peer) < LITEWEBRTC_P2P_FAILED) rc = litewebrtc_p2p_poll(ctx, 10);
    if (rc) fprintf(stderr, "%s\n", litewebrtc_p2p_strerror(rc));
    if (peer) litewebrtc_p2p_peer_destroy(peer);
    if (ctx) litewebrtc_p2p_context_destroy(ctx);
    return rc || failed ? 1 : 0;
}
