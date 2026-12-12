#include "internal.h"

#if LITEWEBRTC_MEDIA
#include <mbedtls/platform_util.h>
#include <string.h>

int litewebrtc_p2p_media_init(void)
{
    return srtp_init() == srtp_err_status_ok ? 0 : LITEWEBRTC_P2P_CRYPTO;
}

void litewebrtc_p2p_media_finish(void)
{
    (void)srtp_shutdown();
}

int litewebrtc_p2p_set_srtp_replay_window(litewebrtc_p2p_peer *p,unsigned packets)
{
#if LITEWEBRTC_HAS_RETRANSMIT
    if(!p || packets<64 || packets>4096)return LITEWEBRTC_P2P_INVALID;
    if(p->context->busy || litewebrtc_admission_busy(p) || !p->ice || p->state!=LITEWEBRTC_P2P_NEW || p->gathering || p->local_set || p->remote_set)
        return LITEWEBRTC_P2P_STATE;
    p->replay_window=packets;return 0;
#else
    (void)p;(void)packets;return LITEWEBRTC_P2P_DISABLED;
#endif
}
int litewebrtc_p2p_get_srtp_replay_window(const litewebrtc_p2p_peer *p,unsigned *packets)
{
    if(!p || !packets)return LITEWEBRTC_P2P_INVALID;
#if LITEWEBRTC_HAS_RETRANSMIT
    *packets=p->replay_window?p->replay_window:64;return 0;
#else
    *packets=64;return LITEWEBRTC_P2P_DISABLED;
#endif
}

static int setup(srtp_t *session, uint8_t key[30], srtp_ssrc_type_t direction, unsigned window)
{
    srtp_policy_t policy = {0};
    srtp_crypto_policy_set_aes_cm_128_hmac_sha1_80(&policy.rtp);
    srtp_crypto_policy_set_aes_cm_128_hmac_sha1_80(&policy.rtcp);
    policy.ssrc.type = direction;
    policy.key = key;
    policy.window_size = window;
    return srtp_create(session, &policy) == srtp_err_status_ok ? 0 : LITEWEBRTC_P2P_CRYPTO;
}

int litewebrtc_p2p_media_start(litewebrtc_p2p_peer *p)
{
    mbedtls_dtls_srtp_info info;
    mbedtls_ssl_get_dtls_srtp_negotiation_result(&p->tls, &info);
    if (info.MBEDTLS_PRIVATE(chosen_dtls_srtp_profile) != MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80 ||
        !p->srtp_keys_ready)
        return LITEWEBRTC_P2P_CRYPTO;
    const uint8_t *material = p->srtp_keys;
    uint8_t client[30], server[30];
    memcpy(client, material, 16);
    memcpy(server, material + 16, 16);
    memcpy(client + 16, material + 32, 14);
    memcpy(server + 16, material + 46, 14);
    unsigned window=64;
#if LITEWEBRTC_HAS_RETRANSMIT
    if(p->replay_window)window=p->replay_window;
#endif
    int rc = setup(&p->send_srtp, p->client ? client : server, ssrc_any_outbound, window);
    if (!rc)
        rc = setup(&p->receive_srtp, p->client ? server : client, ssrc_any_inbound, window);
    mbedtls_platform_zeroize(p->srtp_keys, sizeof(p->srtp_keys));
    p->srtp_keys_ready = 0;
    mbedtls_platform_zeroize(client, sizeof(client));
    mbedtls_platform_zeroize(server, sizeof(server));
    return rc;
}

void litewebrtc_p2p_media_stop(litewebrtc_p2p_peer *p)
{
    mbedtls_platform_zeroize(p->srtp_keys, sizeof(p->srtp_keys));
    p->srtp_keys_ready = 0;
    if (p->send_srtp)
        (void)srtp_dealloc(p->send_srtp);
    if (p->receive_srtp)
        (void)srtp_dealloc(p->receive_srtp);
    p->send_srtp = p->receive_srtp = NULL;
    p->pending_media.length = p->pending_plain_size = 0;
}

static int is_rtcp(const uint8_t *bytes)
{
    return bytes[1] >= 192 && bytes[1] <= 223;
}

int litewebrtc_p2p_send_packet(litewebrtc_p2p_peer *p, int rtcp, const void *data, size_t size)
{
    const uint8_t *bytes = data;
    /* The only configured profile uses a 10-byte tag, no MKI or EKT.
       SRTCP additionally appends a 4-byte index. Reserve libSRTP's maximum
       in the scratch array, not in the on-wire MTU budget. */
    if (!p || !data || size < (rtcp ? 8u : 12u) || size > (size_t)p->config.mtu - (rtcp ? 14u : 10u) ||
        bytes[0] >> 6 != 2 || is_rtcp(bytes) != !!rtcp)
        return LITEWEBRTC_P2P_INVALID;
    if (litewebrtc_admission_busy(p)) return LITEWEBRTC_P2P_STATE;
    if (p->state != LITEWEBRTC_P2P_CONNECTED || !p->send_srtp)
        return LITEWEBRTC_P2P_STATE;
    /* SRTP advances sequence/replay state at protect(). Preserve ciphertext on
     * EAGAIN so retrying the same RTP packet never protects its index twice. */
    if (p->pending_media.length) {
        if (p->pending_plain_size != size || p->pending_rtcp != !!rtcp ||
            memcmp(p->pending_plain, data, size))
            return LITEWEBRTC_P2P_AGAIN;
        int pending_rc = litewebrtc_p2p_wire_send(p, p->pending_media.bytes, p->pending_media.length);
        if (!pending_rc) {
            DIAG(p, ++p->diagnostics.media_packets_sent);
#if LITEWEBRTC_HAS_RETRANSMIT
            if (!rtcp) litewebrtc_retransmit_record(p, p->pending_media.bytes, p->pending_media.length);
#endif
        }
        if (pending_rc != LITEWEBRTC_P2P_AGAIN)
            p->pending_media.length = p->pending_plain_size = 0;
        return pending_rc;
    }
    uint32_t buffer[(LITEWEBRTC_P2P_MAX_PACKET + SRTP_MAX_TRAILER_LEN + 7) / sizeof(uint32_t)];
    memcpy(buffer, data, size);
    int length = (int)size;
    srtp_err_status_t rc = rtcp ? srtp_protect_rtcp(p->send_srtp, buffer, &length)
                              : srtp_protect(p->send_srtp, buffer, &length);
    if (rc != srtp_err_status_ok) {
        DIAG_ERROR(p, LITEWEBRTC_STAGE_MEDIA, (int)rc);
        return LITEWEBRTC_P2P_PROTOCOL;
    }
    int result = litewebrtc_p2p_wire_send(p, buffer, (size_t)length);
    if (!result) { DIAG(p, ++p->diagnostics.media_packets_sent); }
#if LITEWEBRTC_HAS_RETRANSMIT
    if (!result && !rtcp) litewebrtc_retransmit_record(p, buffer, (size_t)length);
#endif
    if (result == LITEWEBRTC_P2P_AGAIN) {
        p->pending_media.length = (size_t)length;
        memcpy(p->pending_media.bytes, buffer, (size_t)length);
        memcpy(p->pending_plain, data, size);
        p->pending_plain_size = size;
        p->pending_rtcp = !!rtcp;
    }
    return result;
}

int litewebrtc_p2p_discard_pending_packet(litewebrtc_p2p_peer *p)
{
    if (!p) return LITEWEBRTC_P2P_INVALID;
    if (p->context->busy || litewebrtc_admission_busy(p)) return LITEWEBRTC_P2P_STATE;
    p->pending_media.length = p->pending_plain_size = 0;
    p->pending_rtcp = 0;
    return 0;
}

void litewebrtc_p2p_media_input(litewebrtc_p2p_peer *p, datagram *packet)
{
    if (!p->receive_srtp || packet->length < 12)
        return;
    int length = (int)packet->length;
    int rtcp = is_rtcp(packet->bytes);
    uint32_t buffer[LITEWEBRTC_P2P_MAX_PACKET / sizeof(uint32_t)];
    memcpy(buffer, packet->bytes, packet->length);
    srtp_err_status_t rc = rtcp ? srtp_unprotect_rtcp(p->receive_srtp, buffer, &length)
                              : srtp_unprotect(p->receive_srtp, buffer, &length);
    if (rc != srtp_err_status_ok) {
        p->stats.auth_failures++;
        DIAG_ERROR(p, LITEWEBRTC_STAGE_MEDIA, (int)rc);
        return;
    }
    DIAG(p, ++p->diagnostics.media_packets_received);
    if (p->config.on_packet)
        p->config.on_packet(p, rtcp, buffer, (size_t)length, p->config.user);
}
#else
int litewebrtc_p2p_media_init(void) { return 0; }
void litewebrtc_p2p_media_finish(void) {}
int litewebrtc_p2p_media_start(litewebrtc_p2p_peer *p) { (void)p; return LITEWEBRTC_P2P_DISABLED; }
void litewebrtc_p2p_media_stop(litewebrtc_p2p_peer *p) { (void)p; }
void litewebrtc_p2p_media_input(litewebrtc_p2p_peer *p, datagram *data) { (void)p; (void)data; }
int litewebrtc_p2p_send_packet(litewebrtc_p2p_peer *p, int rtcp, const void *data, size_t size)
{
    (void)p; (void)rtcp; (void)data; (void)size;
    return LITEWEBRTC_P2P_DISABLED;
}
int litewebrtc_p2p_discard_pending_packet(litewebrtc_p2p_peer *p)
{ (void)p; return p ? LITEWEBRTC_P2P_DISABLED : LITEWEBRTC_P2P_INVALID; }
int litewebrtc_p2p_set_srtp_replay_window(litewebrtc_p2p_peer *p,unsigned n)
{(void)n;return p?LITEWEBRTC_P2P_DISABLED:LITEWEBRTC_P2P_INVALID;}
int litewebrtc_p2p_get_srtp_replay_window(const litewebrtc_p2p_peer *p,unsigned *n)
{if(!p || !n)return LITEWEBRTC_P2P_INVALID;*n=64;return LITEWEBRTC_P2P_DISABLED;}
#endif
