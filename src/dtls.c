#include "internal.h"

#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include <string.h>
#if LITEWEBRTC_DEBUG_DTLS
#include <mbedtls/debug.h>
#include <stdio.h>
static void debug(void *user, int level, const char *file, int line, const char *message)
{
    (void)user; (void)level;
    fprintf(stderr, "%s:%d %s", file, line, message);
}
#endif

int litewebrtc_p2p_identity_init(litewebrtc_p2p_context *ctx)
{
    static const unsigned char personalization[] = "LiteWebRTC DTLS identity";
    uint8_t der[768], serial[16];
    mbedtls_x509write_cert writer;
    mbedtls_entropy_init(&ctx->entropy);
    mbedtls_ctr_drbg_init(&ctx->rng);
    mbedtls_pk_init(&ctx->key);
    mbedtls_x509_crt_init(&ctx->cert);
    mbedtls_x509write_crt_init(&writer);
    int rc = mbedtls_ctr_drbg_seed(&ctx->rng, mbedtls_entropy_func, &ctx->entropy,
                                  personalization, sizeof(personalization) - 1);
    if (!rc)
        rc = mbedtls_pk_setup(&ctx->key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    if (!rc)
        rc = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(ctx->key),
                                mbedtls_ctr_drbg_random, &ctx->rng);
    if (!rc)
        rc = mbedtls_ctr_drbg_random(&ctx->rng, serial, sizeof(serial));
    if (!rc) {
        serial[0] = (serial[0] & 0x7f) | 1;
        rc = mbedtls_x509write_crt_set_serial_raw(&writer, serial, sizeof(serial));
    }
    if (!rc)
        rc = mbedtls_x509write_crt_set_subject_name(&writer, "CN=LiteWebRTC");
    if (!rc)
        rc = mbedtls_x509write_crt_set_issuer_name(&writer, "CN=LiteWebRTC");
    if (!rc)
        rc = mbedtls_x509write_crt_set_validity(&writer, "20200101000000", "20491231235959");
    if (!rc) {
        mbedtls_x509write_crt_set_subject_key(&writer, &ctx->key);
        mbedtls_x509write_crt_set_issuer_key(&writer, &ctx->key);
        mbedtls_x509write_crt_set_md_alg(&writer, MBEDTLS_MD_SHA256);
        int size = mbedtls_x509write_crt_der(&writer, der, sizeof(der),
                                            mbedtls_ctr_drbg_random, &ctx->rng);
        if (size < 0) {
            rc = size;
        } else {
            const uint8_t *certificate = der + sizeof(der) - (size_t)size;
            rc = mbedtls_x509_crt_parse_der(&ctx->cert, certificate, (size_t)size);
            if (!rc)
                rc = mbedtls_sha256(certificate, (size_t)size, ctx->fingerprint, 0);
        }
    }
    mbedtls_x509write_crt_free(&writer);
    return rc ? LITEWEBRTC_P2P_CRYPTO : 0;
}

void litewebrtc_p2p_identity_free(litewebrtc_p2p_context *ctx)
{
    mbedtls_x509_crt_free(&ctx->cert);
    mbedtls_pk_free(&ctx->key);
    mbedtls_ctr_drbg_free(&ctx->rng);
    mbedtls_entropy_free(&ctx->entropy);
}

static int tls_send(void *user, const unsigned char *data, size_t size)
{
    int rc = litewebrtc_p2p_wire_send(user, data, size);
    if (!rc)
        return (int)size;
    return rc == LITEWEBRTC_P2P_AGAIN ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int tls_receive(void *user, unsigned char *data, size_t size)
{
    litewebrtc_p2p_peer *p = user;
    if (!p->tls_input.length)
        return MBEDTLS_ERR_SSL_WANT_READ;
    size_t length = p->tls_input.length;
    p->tls_input.length = 0;
    if (length > size)
        return MBEDTLS_ERR_SSL_BUFFER_TOO_SMALL;
    memcpy(data, p->tls_input.bytes, length);
    return (int)length;
}

static void set_timer(void *user, uint32_t intermediate, uint32_t final)
{
    litewebrtc_p2p_peer *p = user;
    p->flight_start = litewebrtc_p2p_now();
    p->flight_intermediate = intermediate;
    p->flight_final = final;
}

static int get_timer(void *user)
{
    litewebrtc_p2p_peer *p = user;
    if (!p->flight_final)
        return -1;
    uint64_t elapsed = litewebrtc_p2p_now() - p->flight_start;
    if (elapsed >= p->flight_final)
        return 2;
    return elapsed >= p->flight_intermediate;
}

#if LITEWEBRTC_MEDIA
static void export_srtp_keys(void *user, mbedtls_ssl_key_export_type type,
                            const unsigned char *secret, size_t secret_size,
                            const unsigned char client_random[32],
                            const unsigned char server_random[32],
                            mbedtls_tls_prf_types prf)
{
    litewebrtc_p2p_peer *p = user;
    if (type != MBEDTLS_SSL_KEY_EXPORT_TLS12_MASTER_SECRET)
        return;
    unsigned char seed[64];
    memcpy(seed, client_random, 32);
    memcpy(seed + 32, server_random, 32);
    p->srtp_keys_ready = mbedtls_ssl_tls_prf(prf, secret, secret_size, "EXTRACTOR-dtls_srtp",
        seed, sizeof(seed), p->srtp_keys, sizeof(p->srtp_keys)) == 0;
}
#endif

int litewebrtc_tls_start(litewebrtc_p2p_peer *p)
{
    int rc = mbedtls_ssl_config_defaults(&p->tls_config,
        p->client ? MBEDTLS_SSL_IS_CLIENT : MBEDTLS_SSL_IS_SERVER,
        MBEDTLS_SSL_TRANSPORT_DATAGRAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc)
        return LITEWEBRTC_P2P_CRYPTO;
    /* WebRTC authenticates the self-signed certificate using the SDP fingerprint. */
    mbedtls_ssl_conf_authmode(&p->tls_config, MBEDTLS_SSL_VERIFY_OPTIONAL);
    mbedtls_ssl_conf_rng(&p->tls_config, mbedtls_ctr_drbg_random, &p->context->rng);
    mbedtls_ssl_conf_handshake_timeout(&p->tls_config, 500, 4000);
#if LITEWEBRTC_DEBUG_DTLS
    mbedtls_debug_set_threshold(3);
    mbedtls_ssl_conf_dbg(&p->tls_config, debug, p);
#endif
    mbedtls_ssl_conf_dtls_badmac_limit(&p->tls_config, 32);
    rc = mbedtls_ssl_conf_own_cert(&p->tls_config, &p->context->cert, &p->context->key);
    static const mbedtls_ssl_srtp_profile profiles[] = {
        MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80, MBEDTLS_TLS_SRTP_UNSET
    };
    /* Some WebRTC endpoints require use_srtp even for a data-only session.
     * This extension does not link SRTP packet processing into data builds. */
    if (!rc)
        rc = mbedtls_ssl_conf_dtls_srtp_protection_profiles(&p->tls_config, profiles);
    if (!rc)
        rc = mbedtls_ssl_setup(&p->tls, &p->tls_config);
    if (rc)
        return LITEWEBRTC_P2P_CRYPTO;
#if LITEWEBRTC_MEDIA
    if (p->negotiated_media || p->negotiated_audio)
        mbedtls_ssl_set_export_keys_cb(&p->tls, export_srtp_keys, p);
#endif
    mbedtls_ssl_set_mtu(&p->tls, p->config.mtu);
    mbedtls_ssl_set_bio(&p->tls, p, tls_send, tls_receive, NULL);
    mbedtls_ssl_set_timer_cb(&p->tls, p, set_timer, get_timer);
    p->tls_started = 1;
    return 0;
}

static int wants_io(int rc)
{
    return rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE;
}

int litewebrtc_tls_write(litewebrtc_p2p_peer *p, const uint8_t *data, size_t size)
{
    int rc = mbedtls_ssl_write(&p->tls, data, size);
    if (rc == (int)size)
        return 0;
    return wants_io(rc) ? LITEWEBRTC_P2P_AGAIN : LITEWEBRTC_P2P_CRYPTO;
}

int litewebrtc_tls_step(litewebrtc_p2p_peer *p)
{
    if (!p->tls_ready) {
        int rc = mbedtls_ssl_handshake(&p->tls);
        if (rc) {
            if (wants_io(rc))
                return 0;
            DIAG_ERROR(p, LITEWEBRTC_STAGE_DTLS, rc);
            p->stats.dtls_error = rc;
            return LITEWEBRTC_P2P_CRYPTO;
        }
        const mbedtls_x509_crt *cert = mbedtls_ssl_get_peer_cert(&p->tls);
        uint8_t fingerprint[32];
        if (!cert || mbedtls_sha256(cert->raw.p, cert->raw.len, fingerprint, 0) ||
            memcmp(fingerprint, p->remote_fingerprint, sizeof(fingerprint))) {
            p->stats.auth_failures++;
#if LITEWEBRTC_HAS_DIAGNOSTICS
            DIAG_ERROR(p, LITEWEBRTC_STAGE_DTLS, LITEWEBRTC_P2P_CRYPTO);
#endif
            return LITEWEBRTC_P2P_CRYPTO;
        }
        if (p->negotiated_media || p->negotiated_audio) {
            rc = litewebrtc_p2p_media_start(p);
            if (rc) {
                DIAG_ERROR(p, LITEWEBRTC_STAGE_MEDIA, rc);
                return rc;
            }
        }
        p->tls_ready = 1;
        if (p->negotiated_data) {
            rc = litewebrtc_sctp_start(p);
            if (rc) {
                DIAG_ERROR(p, LITEWEBRTC_STAGE_SCTP, rc);
                return rc;
            }
        } else {
            litewebrtc_p2p_state_change(p, LITEWEBRTC_P2P_CONNECTED, 0);
        }
    }
    for (unsigned i = 0; i < ICE_QUEUE; ++i) {
        uint8_t data[LITEWEBRTC_P2P_MAX_PACKET];
        int n = mbedtls_ssl_read(&p->tls, data, sizeof(data));
        if (wants_io(n))
            return 0;
        if (n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || !n)
            return LITEWEBRTC_P2P_PEER_CLOSE_NOTIFY;
        if (n < 0) {
#if LITEWEBRTC_HAS_DIAGNOSTICS
            DIAG_ERROR(p, LITEWEBRTC_STAGE_DTLS, n);
#endif
            return LITEWEBRTC_P2P_CRYPTO;
        }
        if (p->negotiated_data)
            litewebrtc_sctp_input(p, data, (size_t)n);
    }
    return 0;
}
