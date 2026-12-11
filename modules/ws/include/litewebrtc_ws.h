#ifndef LITEWEBRTC_WS_H
#define LITEWEBRTC_WS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LITEWEBRTC_WS_VERSION "0.5.0"
#define LITEWEBRTC_WS_MAX_URL 4096
#define LITEWEBRTC_WS_MAX_HEADERS 32
#define LITEWEBRTC_WS_MAX_HEADER_NAME 64
#define LITEWEBRTC_WS_MAX_HEADER_VALUE 1024
#define LITEWEBRTC_WS_DEFAULT_MAX_MESSAGE (1024u * 1024u)
#define LITEWEBRTC_WS_DEFAULT_MAX_QUEUE (64u * 1024u)

typedef struct litewebrtc_ws litewebrtc_ws;
typedef enum { LITEWEBRTC_WS_NEW, LITEWEBRTC_WS_CONNECTING, LITEWEBRTC_WS_OPEN, LITEWEBRTC_WS_CLOSING, LITEWEBRTC_WS_CLOSED, LITEWEBRTC_WS_FAILED } litewebrtc_ws_state;
enum { LITEWEBRTC_WS_OK=0, LITEWEBRTC_WS_INVALID=-1, LITEWEBRTC_WS_SYSTEM=-2, LITEWEBRTC_WS_AGAIN=-3,
       LITEWEBRTC_WS_STATE=-4, LITEWEBRTC_WS_PROTOCOL=-5, LITEWEBRTC_WS_TIMEOUT=-6, LITEWEBRTC_WS_NOMEM=-7,
       LITEWEBRTC_WS_TOO_LARGE=-8, LITEWEBRTC_WS_TLS=-9, LITEWEBRTC_WS_CLOSED_ERROR=-10 };
typedef enum { LITEWEBRTC_WS_TEXT=1, LITEWEBRTC_WS_BINARY=2 } litewebrtc_ws_message_type;

typedef struct {
    const char *name;
    const char *value;
} litewebrtc_ws_header;

typedef struct {
    const char *url;                    /* ws:// or wss://; URL copied during create */
    const char *ca_file;               /* NULL = /etc/ssl/certs/ca-certificates.crt */
    const char *subprotocol;            /* optional Sec-WebSocket-Protocol */
    const litewebrtc_ws_header *headers;
    size_t header_count;
    uint32_t connect_timeout_ms;        /* default 10000 */
    uint32_t idle_timeout_ms;           /* default 60000 */
    uint32_t max_message_size;         /* default 1 MiB */
    uint32_t max_send_queue;            /* default 64 KiB; charge includes metadata/frame overhead */
    uint32_t ping_interval_ms;          /* 0 disabled, default 0 */
    uint32_t close_timeout_ms;          /* default 3000 */
    uint32_t buffered_low_threshold;    /* default 8192; 0 = queue empty */
    void (*on_state)(litewebrtc_ws *, litewebrtc_ws_state, int, void *);
    void (*on_message)(litewebrtc_ws *, litewebrtc_ws_message_type, const void *, size_t, void *);
    void (*on_writable)(litewebrtc_ws *, void *);
    void (*on_pong)(litewebrtc_ws *, const void *, size_t, void *);
    void (*on_close)(litewebrtc_ws *, uint16_t, const void *, size_t, void *);
    void *user;
} litewebrtc_ws_config;

typedef struct {
    uint64_t bytes_sent, bytes_received, messages_sent, messages_received;
    uint64_t protocol_errors, send_backpressure;
    uint32_t queued_bytes, max_message_size, max_send_message_size;
    uint16_t peer_close_code;          /* 1005 = empty Close, 1006 = no Close received */
    int tls_error;                     /* underlying mbedTLS code, never headers */
    uint32_t tls_verify_flags;
} litewebrtc_ws_stats;

void litewebrtc_ws_config_init(litewebrtc_ws_config *config);
int litewebrtc_ws_create(litewebrtc_ws **out, const litewebrtc_ws_config *config);
/* All calls for an instance belong to one thread. Create may block on DNS and
 * trust store loading; poll drives nonblocking TCP/TLS/WS. Data in callbacks
 * is borrowed. Callbacks may send/close/query, but cannot poll or destroy. */
int litewebrtc_ws_destroy(litewebrtc_ws *socket); /* may abort a connection; no callback */
int litewebrtc_ws_poll(litewebrtc_ws *socket, int timeout_ms); /* 0..1000; shortened at deadlines */
/* OK accepts the entire message; AGAIN accepts nothing. An oversized message
 * returns TOO_LARGE even if the queue is empty. */
int litewebrtc_ws_send(litewebrtc_ws *socket, litewebrtc_ws_message_type type, const void *data, size_t size);
int litewebrtc_ws_ping(litewebrtc_ws *socket, const void *data, size_t size); /* <=125 bytes */
/* Drain accepted messages and send Close; a deadline aborts an unresponsive
 * peer. A new instance is required to reconnect. No implicit auto-reconnect. */
int litewebrtc_ws_close(litewebrtc_ws *socket, uint16_t code, const char *reason);
litewebrtc_ws_state litewebrtc_ws_get_state(const litewebrtc_ws *socket);
int litewebrtc_ws_get_stats(const litewebrtc_ws *socket, litewebrtc_ws_stats *stats);
const char *litewebrtc_ws_get_subprotocol(const litewebrtc_ws *socket);
const char *litewebrtc_ws_strerror(int error);

#ifdef __cplusplus
}
#endif
#endif
