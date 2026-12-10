#include "easy_p2p.h"

#include <stdio.h>
#include <string.h>

static int failed;
static int offerer;

static void state_changed(ep2p_peer *peer, ep2p_state state, int reason, void *user)
{
    (void)user;
    fprintf(stderr, "state %d (%s)\n", state, ep2p_strerror(reason));
    if (state == EP2P_FAILED) {
        ep2p_stats stats;
        if (!ep2p_get_stats(peer, &stats))
            fprintf(stderr, "DTLS diagnostic: %d\n", stats.dtls_error);
        failed = 1;
    }
    if (state == EP2P_CONNECTED && offerer && EP2P_DATA_CHANNEL) {
        ep2p_channel_config config;
        uint16_t id;
        ep2p_channel_config_init(&config);
        failed = ep2p_channel_open(peer, "echo", &config, &id) != EP2P_OK;
    }
}

static void channel_opened(ep2p_peer *peer, uint16_t id, const char *label, void *user)
{
    (void)user;
    fprintf(stderr, "channel %u (%s) opened\n", (unsigned)id, label);
    if (offerer)
        failed = ep2p_channel_send(peer, id, 1, "hello", 5) != EP2P_OK;
}

static void message(ep2p_peer *peer, uint16_t id, int text, const void *data, size_t size, void *user)
{
    (void)user;
    fprintf(stderr, "received %zu bytes on channel %u\n", size, (unsigned)id);
    if (text && size <= 128) {
        fwrite(data, 1, size, stdout);
        putchar('\n');
        fflush(stdout);
    }
    if (!offerer)
        failed = ep2p_channel_send(peer, id, text, data, size) != EP2P_OK;
}

static int exchange(ep2p_peer *p, ep2p_description_type type, int output)
{
    char sdp[EP2P_MAX_SDP];
    if (output) {
        int rc = ep2p_get_local_description(p, type, sdp, sizeof(sdp));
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
            return ep2p_set_remote_description(p, type, sdp);
        }
        used += strlen(sdp + used);
        if (used >= sizeof(sdp) - 1)
            break;
    }
    return EP2P_PROTOCOL;
}

int main(int argc, char **argv)
{
    if (argc != 2 || (strcmp(argv[1], "offer") && strcmp(argv[1], "answer"))) {
        fprintf(stderr, "usage: %s offer|answer\n", argv[0]);
        return 1;
    }
    offerer = !strcmp(argv[1], "offer");
    ep2p_context *ctx = NULL;
    ep2p_peer *peer = NULL;
    ep2p_config config;
    ep2p_config_init(&config);
    config.on_state = state_changed;
    config.on_channel = channel_opened;
    config.on_message = message;
    int rc = ep2p_context_create(&ctx);
    if (!rc) rc = ep2p_peer_create(ctx, &peer, &config);
    if (!rc) rc = ep2p_gather(peer);
    if (!rc && !offerer) rc = exchange(peer, EP2P_OFFER, 0);
    while (!rc && !ep2p_gathering_done(peer)) rc = ep2p_poll(ctx, 10);
    if (!rc) rc = exchange(peer, offerer ? EP2P_OFFER : EP2P_ANSWER, 1);
    if (!rc && offerer) rc = exchange(peer, EP2P_ANSWER, 0);
    while (!rc && !failed && ep2p_get_state(peer) < EP2P_FAILED) rc = ep2p_poll(ctx, 10);
    if (rc) fprintf(stderr, "%s\n", ep2p_strerror(rc));
    if (peer) ep2p_peer_destroy(peer);
    if (ctx) ep2p_context_destroy(ctx);
    return rc || failed ? 1 : 0;
}
