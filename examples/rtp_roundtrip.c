#include "litewebrtc_rtp.h"
#include <stdio.h>
#include <string.h>

static int frames;
static void received(const void *data, size_t size, uint32_t timestamp, void *user)
{
    (void)user;
    printf("H265 access unit: %zu bytes, timestamp=%u, Annex-B=%d\n", size, timestamp,
           size >= 4 && !memcmp(data, "\0\0\0\1", 4));
    frames++;
}

static int packet(const void *data, size_t size, void *receiver)
{
    /* A network application would use litewebrtc_p2p_send_packet() here and forward its
     * on_packet callback to the receiver. This example loops back locally. */
    return litewebrtc_rtp_push(receiver, data, size);
}

int main(void)
{
    uint8_t encoded[8192];
    memset(encoded, 0x55, sizeof(encoded));
    memcpy(encoded, "\0\0\0\1\x26\x01", 6);
    litewebrtc_rtp_receiver *receiver = NULL;
    int rc = litewebrtc_rtp_receiver_create(&receiver, LITEWEBRTC_P2P_H265, 105, 65536, received, NULL);
    if (rc) return 1;
    litewebrtc_rtp_sender sender = {LITEWEBRTC_P2P_H265, 0x12345678, 1000, 105, 1100};
    rc = litewebrtc_rtp_packetize(&sender, 90000, encoded, sizeof(encoded), packet, receiver);
    litewebrtc_rtp_receiver_destroy(receiver);
    return rc || frames != 1;
}
