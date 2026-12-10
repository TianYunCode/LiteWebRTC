#ifndef EASY_WS_H
#define EASY_WS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EWS_VERSION "0.1.0"
#define EWS_MAX_URL 4096
#define EWS_MAX_HEADERS 32
#define EWS_MAX_HEADER_NAME 64
#define EWS_MAX_HEADER_VALUE 1024
#define EWS_DEFAULT_MAX_MESSAGE (1024u * 1024u)
#define EWS_DEFAULT_MAX_QUEUE (64u * 1024u)

typedef struct ews ews;
typedef enum { EWS_NEW, EWS_CONNECTING, EWS_OPEN, EWS_CLOSING, EWS_CLOSED, EWS_FAILED } ews_state;
enum { EWS_OK=0, EWS_INVALID=-1, EWS_SYSTEM=-2, EWS_AGAIN=-3,
       EWS_STATE=-4, EWS_PROTOCOL=-5, EWS_TIMEOUT=-6, EWS_NOMEM=-7,
       EWS_TOO_LARGE=-8, EWS_TLS=-9, EWS_CLOSED_ERROR=-10 };
typedef enum { EWS_TEXT=1, EWS_BINARY=2 } ews_message_type;

typedef struct {
    const char *name;
    const char *value;
} ews_header;

typedef struct {
    const char *url;                    /* ws:// or wss://; URL copied during create */
    const char *ca_file;               /* NULL = /etc/ssl/certs/ca-certificates.crt */
    const char *subprotocol;            /* optional Sec-WebSocket-Protocol */
    const ews_header *headers;
    size_t header_count;
    uint32_t connect_timeout_ms;        /* default 10000 */
    uint32_t idle_timeout_ms;           /* default 60000 */
    uint32_t max_message_size;         /* default 1 MiB */
    uint32_t max_send_queue;            /* default 64 KiB; charge includes metadata/frame overhead */
    uint32_t ping_interval_ms;          /* 0 disabled, default 0 */
    uint32_t close_timeout_ms;          /* default 3000 */
    uint32_t buffered_low_threshold;    /* default 8192; 0 = queue empty */
    void (*on_state)(ews *, ews_state, int, void *);
    void (*on_message)(ews *, ews_message_type, const void *, size_t, void *);
    void (*on_writable)(ews *, void *);
    void (*on_pong)(ews *, const void *, size_t, void *);
    void (*on_close)(ews *, uint16_t, const void *, size_t, void *);
    void *user;
} ews_config;

typedef struct {
    uint64_t bytes_sent, bytes_received, messages_sent, messages_received;
    uint64_t protocol_errors, send_backpressure;
    uint32_t queued_bytes, max_message_size, max_send_message_size;
    uint16_t peer_close_code;          /* 1005 = empty Close, 1006 = no Close received */
    int tls_error;                     /* underlying mbedTLS code, never headers */
    uint32_t tls_verify_flags;
} ews_stats;

void ews_config_init(ews_config *config);
int ews_create(ews **out, const ews_config *config);
/* All calls for an instance belong to one thread. Create may block on DNS and
 * trust store loading; poll drives nonblocking TCP/TLS/WS. Data in callbacks
 * is borrowed. Callbacks may send/close/query, but cannot poll or destroy. */
int ews_destroy(ews *socket); /* may abort a connection; no callback */
int ews_poll(ews *socket, int timeout_ms); /* 0..1000; shortened at deadlines */
/* OK accepts the entire message; AGAIN accepts nothing. An oversized message
 * returns TOO_LARGE even if the queue is empty. */
int ews_send(ews *socket, ews_message_type type, const void *data, size_t size);
int ews_ping(ews *socket, const void *data, size_t size); /* <=125 bytes */
/* Drain accepted messages and send Close; a deadline aborts an unresponsive
 * peer. A new instance is required to reconnect. No implicit auto-reconnect. */
int ews_close(ews *socket, uint16_t code, const char *reason);
ews_state ews_get_state(const ews *socket);
int ews_get_stats(const ews *socket, ews_stats *stats);
const char *ews_get_subprotocol(const ews *socket);
const char *ews_strerror(int error);

#ifdef __cplusplus
}
#endif
#endif
