#include "internal.h"
#include <errno.h>
#include <limits.h>
#include <string.h>
#include <sys/socket.h>

static int send_bio(void *user, const unsigned char *data, size_t size)
{
    litewebrtc_ws *w = user;
    ssize_t n;
    do { n = send(w->fd, data, size, MSG_NOSIGNAL); } while (n < 0 && errno == EINTR);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return MBEDTLS_ERR_SSL_WANT_WRITE;
    return n < 0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : (int)n;
}

static int recv_bio(void *user, unsigned char *data, size_t size)
{
    litewebrtc_ws *w = user;
    ssize_t n;
    do { n = recv(w->fd, data, size, 0); } while (n < 0 && errno == EINTR);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return MBEDTLS_ERR_SSL_WANT_READ;
    return n < 0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : (int)n;
}

int litewebrtc_ws_tls_create(litewebrtc_ws *w, const char *ca_file)
{
    mbedtls_entropy_init(&w->entropy); w->entropy_ready = 1;
    mbedtls_ctr_drbg_init(&w->drbg); w->drbg_ready = 1;
    mbedtls_ssl_config_init(&w->tls_config); w->config_ready = 1;
    mbedtls_ssl_init(&w->tls); w->ssl_ready = 1;
    mbedtls_x509_crt_init(&w->ca); w->ca_ready = 1;
    int rc = mbedtls_ctr_drbg_seed(&w->drbg, mbedtls_entropy_func, &w->entropy,
                                  (const unsigned char *)"LiteWebRTC/ws", 13);
    if (!rc) rc = mbedtls_x509_crt_parse_file(&w->ca, ca_file ? ca_file : "/etc/ssl/certs/ca-certificates.crt");
    /* parse_file may return a positive number for unsupported roots in a
     * system bundle. At least one successfully parsed root is required. */
    if (rc > 0 && w->ca.raw.p) rc = 0;
    if (!rc && !w->ca.raw.p) rc = -1;
    if (!rc) rc = mbedtls_ssl_config_defaults(&w->tls_config, MBEDTLS_SSL_IS_CLIENT,
                                             MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (!rc) {
        mbedtls_ssl_conf_authmode(&w->tls_config, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_chain(&w->tls_config, &w->ca, NULL);
        mbedtls_ssl_conf_rng(&w->tls_config, mbedtls_ctr_drbg_random, &w->drbg);
        rc = mbedtls_ssl_setup(&w->tls, &w->tls_config);
    }
    if (!rc) rc = mbedtls_ssl_set_hostname(&w->tls, w->host);
    if (!rc) mbedtls_ssl_set_bio(&w->tls, w, send_bio, recv_bio, NULL);
    if (rc) w->stats.tls_error = rc;
    return rc ? LITEWEBRTC_WS_TLS : 0;
}

void litewebrtc_ws_tls_free(litewebrtc_ws *w)
{
    if (w->ssl_ready) mbedtls_ssl_free(&w->tls);
    if (w->config_ready) mbedtls_ssl_config_free(&w->tls_config);
    if (w->ca_ready) mbedtls_x509_crt_free(&w->ca);
    if (w->drbg_ready) mbedtls_ctr_drbg_free(&w->drbg);
    if (w->entropy_ready) mbedtls_entropy_free(&w->entropy);
}

int litewebrtc_ws_tls_step(litewebrtc_ws *w)
{
    int rc = mbedtls_ssl_handshake(&w->tls);
    w->tls_read_wait = rc == MBEDTLS_ERR_SSL_WANT_READ;
    w->tls_write_wait = rc == MBEDTLS_ERR_SSL_WANT_WRITE;
    if (rc && !w->tls_read_wait && !w->tls_write_wait) {
        w->stats.tls_error = rc;
        w->stats.tls_verify_flags = mbedtls_ssl_get_verify_result(&w->tls);
    }
    return !rc ? 0 : w->tls_read_wait || w->tls_write_wait ? LITEWEBRTC_WS_AGAIN : LITEWEBRTC_WS_TLS;
}

int litewebrtc_ws_tls_read(litewebrtc_ws *w, void *data, size_t size)
{
    int rc = mbedtls_ssl_read(&w->tls, data, size);
    w->tls_read_wait = rc == MBEDTLS_ERR_SSL_WANT_WRITE;
    if (rc > 0) return rc;
    if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) return LITEWEBRTC_WS_AGAIN;
    return !rc || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY ? 0 : LITEWEBRTC_WS_TLS;
}

int litewebrtc_ws_tls_write(litewebrtc_ws *w, const void *data, size_t size)
{
    int rc = mbedtls_ssl_write(&w->tls, data, size);
    w->tls_write_wait = rc == MBEDTLS_ERR_SSL_WANT_READ;
    if (rc > 0) return rc;
    return rc == MBEDTLS_ERR_SSL_WANT_WRITE || rc == MBEDTLS_ERR_SSL_WANT_READ ? LITEWEBRTC_WS_AGAIN : LITEWEBRTC_WS_TLS;
}

int litewebrtc_ws_tls_shutdown(litewebrtc_ws *w) { return mbedtls_ssl_close_notify(&w->tls); }

int litewebrtc_ws_socket_read(litewebrtc_ws *w, void *data, size_t size)
{
    if (w->secure) return litewebrtc_ws_tls_read(w, data, size);
    ssize_t n;
    do { n = recv(w->fd, data, size, 0); } while (n < 0 && errno == EINTR);
    return n < 0 ? (errno == EAGAIN || errno == EWOULDBLOCK ? LITEWEBRTC_WS_AGAIN : LITEWEBRTC_WS_SYSTEM) : (int)n;
}

int litewebrtc_ws_socket_write(litewebrtc_ws *w, const void *data, size_t size)
{
    if (w->secure) return litewebrtc_ws_tls_write(w, data, size);
    ssize_t n;
    do { n = send(w->fd, data, size, MSG_NOSIGNAL); } while (n < 0 && errno == EINTR);
    return n < 0 ? (errno == EAGAIN || errno == EWOULDBLOCK ? LITEWEBRTC_WS_AGAIN : LITEWEBRTC_WS_SYSTEM) : (int)n;
}
