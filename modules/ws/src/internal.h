#ifndef LITEWEBRTC_WS_INTERNAL_H
#define LITEWEBRTC_WS_INTERNAL_H
#include "litewebrtc_ws.h"
#include <netdb.h>
#include <poll.h>
#include <mbedtls/ssl.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/x509_crt.h>

#define LITEWEBRTC_WS_HTTP_LIMIT 16384
#define LITEWEBRTC_WS_CONTROL_RESERVE 2048
enum phase { TCP_CONNECT, TLS_CONNECT, UPGRADE_SEND, UPGRADE_RECV, FRAMES };
typedef struct wire {
    struct wire *next;
    size_t size, offset, charge;
    unsigned opcode;
    unsigned char data[];
} wire;

struct litewebrtc_ws {
    litewebrtc_ws_config config;
    litewebrtc_ws_state state;
    enum phase phase;
    int fd, secure, busy, close_sent, close_received;
    int tls_read_wait, tls_write_wait, closing_error;
    uint64_t deadline, last_rx, next_ping;
    char host[256], authority[320], port[6], protocol[128], selected[128], accept[29];
    struct addrinfo *addresses, *next_address;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_ssl_config tls_config;
    mbedtls_ssl_context tls;
    mbedtls_x509_crt ca;
    int entropy_ready, drbg_ready, config_ready, ssl_ready, ca_ready;
    char *http;
    size_t http_size;
    unsigned char *request;
    size_t request_size, request_pos;
    unsigned char control[125];
    unsigned char frame_header[10];
    size_t head_size, head_need, frame_size, frame_pos;
    unsigned opcode, fin, fragment;
    unsigned char *message;
    size_t msg_size, msg_capacity;
    wire *head, *tail;
    uint32_t user_queued, control_queued;
    int above_low;
    uint32_t blocked_charge;
    litewebrtc_ws_stats stats;
    uint64_t close_deadline;
    unsigned close_phase;
};

int litewebrtc_ws_build_request(litewebrtc_ws *, const litewebrtc_ws_config *);
int litewebrtc_ws_parse_upgrade(litewebrtc_ws *);
int litewebrtc_ws_random(void *,size_t);
int litewebrtc_ws_utf8(const unsigned char *,size_t);
int litewebrtc_ws_tls_create(litewebrtc_ws *,const char *);
void litewebrtc_ws_tls_free(litewebrtc_ws *);
int litewebrtc_ws_tls_step(litewebrtc_ws *);
int litewebrtc_ws_tls_read(litewebrtc_ws *,void *,size_t);
int litewebrtc_ws_tls_write(litewebrtc_ws *,const void *,size_t);
int litewebrtc_ws_tls_shutdown(litewebrtc_ws *);
int litewebrtc_ws_socket_read(litewebrtc_ws *,void *,size_t);
int litewebrtc_ws_socket_write(litewebrtc_ws *,const void *,size_t);
int litewebrtc_ws_frame_input(litewebrtc_ws *,const unsigned char *,size_t);
#endif
