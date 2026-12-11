#include "internal.h"
#include <mbedtls/platform_util.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static uint64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

static void state_event(litewebrtc_ws *w, litewebrtc_ws_state state, int reason)
{
    if (w->state == state) return;
    w->state = state;
    if (w->config.on_state) w->config.on_state(w, state, reason, w->config.user);
}

static int finish(litewebrtc_ws *w, int error)
{
    if (w->fd >= 0) { close(w->fd); w->fd = -1; }
    state_event(w, error ? LITEWEBRTC_WS_FAILED : LITEWEBRTC_WS_CLOSED, error);
    return error;
}

void litewebrtc_ws_config_init(litewebrtc_ws_config *c)
{
    if (!c) return;
    memset(c, 0, sizeof(*c));
    c->connect_timeout_ms = 10000;
    c->idle_timeout_ms = 60000;
    c->max_message_size = LITEWEBRTC_WS_DEFAULT_MAX_MESSAGE;
    c->max_send_queue = LITEWEBRTC_WS_DEFAULT_MAX_QUEUE;
    c->close_timeout_ms = 3000;
    c->buffered_low_threshold = 8192;
}

static int next_socket(litewebrtc_ws *w)
{
    if (w->fd >= 0) close(w->fd);
    w->fd = -1;
    while (w->next_address) {
        const struct addrinfo *a = w->next_address;
        w->next_address = a->ai_next;
        int fd = socket(a->ai_family, a->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, a->ai_protocol);
        if (fd < 0) continue;
        if (!connect(fd, a->ai_addr, a->ai_addrlen) || errno == EINPROGRESS) {
            w->fd = fd;
            return 0;
        }
        close(fd);
    }
    return LITEWEBRTC_WS_SYSTEM;
}

int litewebrtc_ws_create(litewebrtc_ws **out, const litewebrtc_ws_config *c)
{
    if (!out) return LITEWEBRTC_WS_INVALID;
    *out = NULL;
    if (!c || !c->max_message_size || c->max_message_size > 64u * 1024u * 1024u ||
        c->max_send_queue < 256 || c->max_send_queue > 64u * 1024u * 1024u ||
        c->buffered_low_threshold >= c->max_send_queue || !c->connect_timeout_ms || !c->close_timeout_ms)
        return LITEWEBRTC_WS_INVALID;
    litewebrtc_ws *w = calloc(1, sizeof(*w));
    if (!w) return LITEWEBRTC_WS_NOMEM;
    w->fd = -1;
    w->config = *c;
    w->stats.peer_close_code = 1006;
    w->head_need = 2;
    int rc = litewebrtc_ws_build_request(w, c);
    if (!rc) {
        w->request = (unsigned char *)w->http;
        w->request_size = w->http_size;
        w->http = malloc(LITEWEBRTC_WS_HTTP_LIMIT + 1);
        w->http_size = 0;
        if (!w->http) rc = LITEWEBRTC_WS_NOMEM;
    }
    if (!rc && w->secure) rc = litewebrtc_ws_tls_create(w, c->ca_file);
    struct addrinfo hints = {0};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (!rc && getaddrinfo(w->host, w->port, &hints, &w->addresses)) rc = LITEWEBRTC_WS_SYSTEM;
    if (rc) { litewebrtc_ws_destroy(w); return rc; }
    /* No borrowed strings survive create; callbacks and scalar settings do. */
    w->config.url = w->config.ca_file = w->config.subprotocol = NULL;
    w->config.headers = NULL;
    w->config.header_count = 0;
    w->next_address = w->addresses;
    *out = w;
    return 0;
}

int litewebrtc_ws_destroy(litewebrtc_ws *w)
{
    if (!w) return LITEWEBRTC_WS_INVALID;
    if (w->busy) return LITEWEBRTC_WS_STATE;
    if (w->fd >= 0) close(w->fd);
    if (w->addresses) freeaddrinfo(w->addresses);
    litewebrtc_ws_tls_free(w);
    while (w->head) { wire *next = w->head->next; free(w->head); w->head = next; }
    if (w->request) { mbedtls_platform_zeroize(w->request, w->request_size); free(w->request); }
    else if (w->http) mbedtls_platform_zeroize(w->http, w->http_size);
    free(w->http);
    free(w->message);
    free(w);
    return 0;
}

static int queue_frame(litewebrtc_ws *w, unsigned opcode, const void *data, size_t size)
{
    int control = opcode >= 8;
    size_t header = size < 126 ? 6 : size <= 65535 ? 8 : 14;
    size_t charge = sizeof(wire) + header + size;
    uint32_t cap = control ? LITEWEBRTC_WS_CONTROL_RESERVE : w->config.max_send_queue;
    uint32_t used = control ? w->control_queued : w->user_queued;
    if (charge > cap) return LITEWEBRTC_WS_TOO_LARGE;
    if (charge > cap - used) {
        if (!control) {
            if (charge > w->blocked_charge) w->blocked_charge = (uint32_t)charge;
            w->stats.send_backpressure++;
        }
        return LITEWEBRTC_WS_AGAIN;
    }
    wire *m = malloc(charge);
    if (!m) return LITEWEBRTC_WS_NOMEM;
    m->next = NULL; m->size = header + size; m->offset = 0; m->charge = charge; m->opcode = opcode;
    m->data[0] = (unsigned char)(0x80 | opcode);
    size_t at = 2;
    if (size < 126) m->data[1] = (unsigned char)(0x80 | size);
    else if (size <= 65535) {
        m->data[1] = 254;
        m->data[2] = (unsigned char)(size >> 8); m->data[3] = (unsigned char)size; at = 4;
    } else {
        m->data[1] = 255;
        for (unsigned i = 0; i < 8; ++i) m->data[2 + i] = (unsigned char)((uint64_t)size >> (56 - 8 * i));
        at = 10;
    }
    if (litewebrtc_ws_random(m->data + at, 4)) { free(m); return LITEWEBRTC_WS_SYSTEM; }
    for (size_t i = 0; i < size; ++i)
        m->data[at + 4 + i] = ((const unsigned char *)data)[i] ^ m->data[at + (i & 3)];
    if (w->tail) w->tail->next = m; else w->head = m;
    w->tail = m;
    if (control) w->control_queued += (uint32_t)charge;
    else {
        w->user_queued += (uint32_t)charge;
        if (w->user_queued > w->config.buffered_low_threshold) w->above_low = 1;
    }
    return 0;
}

static int flush(litewebrtc_ws *w)
{
    for (unsigned budget = 0; w->head && budget < 32; ++budget) {
        wire *m = w->head;
        size_t count = m->size - m->offset;
        if (count > 4096) count = 4096;
        int n = litewebrtc_ws_socket_write(w, m->data + m->offset, count);
        if (n == LITEWEBRTC_WS_AGAIN) break;
        if (n <= 0) return n ? n : LITEWEBRTC_WS_SYSTEM;
        w->stats.bytes_sent += (unsigned)n;
        m->offset += (size_t)n;
        if (m->offset < m->size) continue;
        w->head = m->next;
        if (!w->head) w->tail = NULL;
        if (m->opcode >= 8) w->control_queued -= (uint32_t)m->charge;
        else { w->user_queued -= (uint32_t)m->charge; w->stats.messages_sent++; }
        if (m->opcode == 8) w->close_sent = 1;
        free(m);
    }
    int low = w->above_low && w->user_queued <= w->config.buffered_low_threshold;
    int writable = w->blocked_charge && w->blocked_charge <= w->config.max_send_queue - w->user_queued;
    if (low) w->above_low = 0;
    if (writable) w->blocked_charge = 0;
    if (low || writable) {
        if (w->state == LITEWEBRTC_WS_OPEN && w->config.on_writable) w->config.on_writable(w, w->config.user);
    }
    return 0;
}

static int valid_close(unsigned code)
{
    return code == 1000 || code == 1001 || code == 1002 || code == 1003 ||
        (code >= 1007 && code <= 1014) || (code >= 3000 && code <= 4999);
}

int litewebrtc_ws_close(litewebrtc_ws *w, uint16_t code, const char *reason)
{
    if (!w) return LITEWEBRTC_WS_INVALID;
    if (w->state == LITEWEBRTC_WS_CLOSING || w->state == LITEWEBRTC_WS_CLOSED) return 0;
    if (w->state != LITEWEBRTC_WS_OPEN) return LITEWEBRTC_WS_STATE;
    size_t n = reason ? strnlen(reason, 124) : 0;
    if (!valid_close(code) || n > 123 || !litewebrtc_ws_utf8((const unsigned char *)reason, n)) return LITEWEBRTC_WS_INVALID;
    unsigned char bytes[125];
    bytes[0] = (unsigned char)(code >> 8); bytes[1] = (unsigned char)code;
    if (n) memcpy(bytes + 2, reason, n);
    int rc = queue_frame(w, 8, bytes, n + 2);
    if (rc) return rc;
    w->close_deadline = now_ms() + w->config.close_timeout_ms;
    /* A local close never calls back synchronously. poll publishes CLOSING. */
    w->state = LITEWEBRTC_WS_CLOSING; w->close_phase = 1;
    return 0;
}

static uint32_t send_limit(const litewebrtc_ws *w)
{
    uint32_t cap = w->config.max_send_queue - (uint32_t)sizeof(wire) - 14;
    return cap < w->config.max_message_size ? cap : w->config.max_message_size;
}

int litewebrtc_ws_send(litewebrtc_ws *w, litewebrtc_ws_message_type type, const void *data, size_t size)
{
    if (!w || (!data && size) || (type != LITEWEBRTC_WS_TEXT && type != LITEWEBRTC_WS_BINARY)) return LITEWEBRTC_WS_INVALID;
    if (w->state != LITEWEBRTC_WS_OPEN) return LITEWEBRTC_WS_STATE;
    if (size > send_limit(w)) return LITEWEBRTC_WS_TOO_LARGE;
    if (type == LITEWEBRTC_WS_TEXT && !litewebrtc_ws_utf8(data, size)) return LITEWEBRTC_WS_INVALID;
    return queue_frame(w, (unsigned)type, data, size);
}

int litewebrtc_ws_ping(litewebrtc_ws *w, const void *data, size_t size)
{
    if (!w || (!data && size) || size > 125) return LITEWEBRTC_WS_INVALID;
    return w->state != LITEWEBRTC_WS_OPEN ? LITEWEBRTC_WS_STATE : queue_frame(w, 9, data, size);
}

static int complete_frame(litewebrtc_ws *w)
{
    if (w->opcode == 8) {
        const unsigned char *b = w->control;
        if (w->frame_size == 1) return LITEWEBRTC_WS_PROTOCOL;
        unsigned code = w->frame_size ? ((unsigned)b[0] << 8 | b[1]) : 1005;
        if ((w->frame_size && !valid_close(code)) ||
            (w->frame_size > 2 && !litewebrtc_ws_utf8(b + 2, w->frame_size - 2))) return LITEWEBRTC_WS_PROTOCOL;
        w->stats.peer_close_code = (uint16_t)code;
        int first_close = !w->close_received;
        w->close_received = 1;
        if (w->state == LITEWEBRTC_WS_OPEN) {
            int rc = queue_frame(w, 8, b, w->frame_size);
            if (rc) return rc;
            w->close_deadline = now_ms() + w->config.close_timeout_ms;
            state_event(w, LITEWEBRTC_WS_CLOSING, 0);
        }
        if (first_close && w->config.on_close)
            w->config.on_close(w, (uint16_t)code, w->frame_size > 2 ? b + 2 : NULL,
                               w->frame_size > 2 ? w->frame_size - 2 : 0, w->config.user);
    } else if (w->opcode == 9) {
        int rc = queue_frame(w, 10, w->control, w->frame_size);
        if (rc) return rc;
    } else if (w->opcode == 10) {
        if (w->config.on_pong) w->config.on_pong(w, w->control, w->frame_size, w->config.user);
    } else {
        if (w->opcode) w->fragment = w->opcode;
        if (w->fin) {
            if (w->fragment == 1 && !litewebrtc_ws_utf8(w->message, w->msg_size)) return LITEWEBRTC_WS_PROTOCOL;
            if (w->state == LITEWEBRTC_WS_OPEN && w->config.on_message)
                w->config.on_message(w, (litewebrtc_ws_message_type)w->fragment, w->message, w->msg_size, w->config.user);
            w->stats.messages_received++;
            w->msg_size = 0; w->fragment = 0;
        }
    }
    return 0;
}

static int begin_frame(litewebrtc_ws *w)
{
    const unsigned char *b = w->frame_header;
    w->opcode = b[0] & 15; w->fin = b[0] >> 7;
    if ((b[0] & 0x70) || (b[1] & 0x80)) return LITEWEBRTC_WS_PROTOCOL;
    if (w->opcode != 0 && w->opcode != 1 && w->opcode != 2 &&
        w->opcode != 8 && w->opcode != 9 && w->opcode != 10) return LITEWEBRTC_WS_PROTOCOL;
    uint64_t n = b[1] & 127;
    if (n == 126) {
        n = (unsigned)b[2] << 8 | b[3];
        if (n < 126) return LITEWEBRTC_WS_PROTOCOL;
    } else if (n == 127) {
        if (b[2] & 128) return LITEWEBRTC_WS_PROTOCOL;
        n = 0;
        for (unsigned i = 2; i < 10; ++i) n = n << 8 | b[i];
        if (n <= 65535) return LITEWEBRTC_WS_PROTOCOL;
    }
    if (w->opcode >= 8) {
        if (!w->fin || n > 125) return LITEWEBRTC_WS_PROTOCOL;
    } else {
        if ((!w->opcode && !w->fragment) || (w->opcode && w->fragment)) return LITEWEBRTC_WS_PROTOCOL;
        if (n > w->config.max_message_size - w->msg_size) return LITEWEBRTC_WS_TOO_LARGE;
        size_t want = w->msg_size + (size_t)n;
        if (want > w->msg_capacity) {
            size_t cap = w->msg_capacity ? w->msg_capacity : 256;
            if (cap > w->config.max_message_size) cap = w->config.max_message_size;
            while (cap < want) {
                cap *= 2;
                if (cap > w->config.max_message_size) cap = w->config.max_message_size;
            }
            unsigned char *data = realloc(w->message, cap);
            if (!data) return LITEWEBRTC_WS_NOMEM;
            w->message = data; w->msg_capacity = cap;
        }
    }
    w->frame_size = (size_t)n; w->frame_pos = 0;
    return 0;
}

int litewebrtc_ws_frame_input(litewebrtc_ws *w, const unsigned char *data, size_t size)
{
    while (size) {
        if (w->head_size < w->head_need) {
            size_t n = w->head_need - w->head_size;
            if (n > size) n = size;
            memcpy(w->frame_header + w->head_size, data, n);
            w->head_size += n; data += n; size -= n;
            if (w->head_size < w->head_need) continue;
            if (w->head_need == 2) {
                unsigned length = w->frame_header[1] & 127;
                w->head_need = length == 126 ? 4 : length == 127 ? 10 : 2;
                if (w->head_size < w->head_need) continue;
            }
            int rc = begin_frame(w);
            if (rc) return rc;
        }
        size_t n = w->frame_size - w->frame_pos;
        if (n > size) n = size;
        if (n) {
            if (w->opcode >= 8) memcpy(w->control + w->frame_pos, data, n);
            else { memcpy(w->message + w->msg_size, data, n); w->msg_size += n; }
        }
        w->frame_pos += n; data += n; size -= n;
        if (w->frame_pos == w->frame_size) {
            int rc = complete_frame(w);
            w->head_size = 0; w->head_need = 2;
            if (rc || w->close_received) return rc;
        }
    }
    return 0;
}

static int upgrade_read(litewebrtc_ws *w, const unsigned char *bytes, size_t size)
{
    size_t i = 0;
    for (; i < size; ++i) {
        if (w->http_size >= LITEWEBRTC_WS_HTTP_LIMIT) return LITEWEBRTC_WS_TOO_LARGE;
        unsigned char b = bytes[i];
        if (!b || (b < 32 && b != '\r' && b != '\n' && b != '\t')) return LITEWEBRTC_WS_PROTOCOL;
        w->http[w->http_size++] = (char)b;
        w->http[w->http_size] = 0;
        if (w->http_size >= 4 && !memcmp(w->http + w->http_size - 4, "\r\n\r\n", 4)) {
            int rc = litewebrtc_ws_parse_upgrade(w);
            if (rc) return rc;
            w->phase = FRAMES;
            free(w->http); w->http = NULL;
            state_event(w, LITEWEBRTC_WS_OPEN, 0);
            return litewebrtc_ws_frame_input(w, bytes + i + 1, size - i - 1);
        }
    }
    return 0;
}

static int step(litewebrtc_ws *w, int timeout)
{
    uint64_t now = now_ms();
    if (w->state == LITEWEBRTC_WS_NEW) {
        int rc = next_socket(w);
        if (rc) return rc;
        w->phase = TCP_CONNECT;
        w->deadline = now + w->config.connect_timeout_ms;
        w->last_rx = now; w->next_ping = now + w->config.ping_interval_ms;
        state_event(w, LITEWEBRTC_WS_CONNECTING, 0);
    }
    if (w->close_phase) {
        w->close_phase = 0;
        if (w->config.on_state) w->config.on_state(w, LITEWEBRTC_WS_CLOSING, 0, w->config.user);
    }
    if (w->phase != FRAMES && now >= w->deadline) return LITEWEBRTC_WS_TIMEOUT;
    if (w->state == LITEWEBRTC_WS_CLOSING && now >= w->close_deadline) return LITEWEBRTC_WS_TIMEOUT;
    if (w->state == LITEWEBRTC_WS_OPEN && w->config.idle_timeout_ms && now - w->last_rx >= w->config.idle_timeout_ms)
        return LITEWEBRTC_WS_TIMEOUT;
    /* Poll at most 20ms to service bounded timer/callback work. */
    if (timeout > 20) timeout = 20;
    short events = POLLIN;
    if (w->phase == TCP_CONNECT || (w->phase == UPGRADE_SEND && !w->tls_write_wait) ||
        (w->phase == FRAMES && (w->tls_read_wait || (w->head && !w->tls_write_wait))) ||
        (w->phase == TLS_CONNECT && !w->tls_read_wait)) events |= POLLOUT;
    struct pollfd p = {w->fd, events, 0};
    int ready;
    do { ready = poll(&p, 1, timeout); } while (ready < 0 && errno == EINTR);
    if (ready < 0 || (p.revents & POLLNVAL)) return LITEWEBRTC_WS_SYSTEM;
    if (w->phase == TCP_CONNECT && (p.revents & (POLLOUT | POLLERR | POLLHUP))) {
        int error = 0; socklen_t length = sizeof(error);
        if (getsockopt(w->fd, SOL_SOCKET, SO_ERROR, &error, &length) || error) return next_socket(w);
        w->phase = w->secure ? TLS_CONNECT : UPGRADE_SEND;
    }
    if (w->phase == TCP_CONNECT) return 0;
    if (w->phase == TLS_CONNECT) {
        int rc = litewebrtc_ws_tls_step(w);
        if (rc == LITEWEBRTC_WS_AGAIN) return 0;
        if (rc) return rc;
        w->phase = UPGRADE_SEND;
    }
    if (w->phase == UPGRADE_SEND) {
        size_t count = w->request_size - w->request_pos;
        if (count > 4096) count = 4096;
        int n = litewebrtc_ws_socket_write(w, w->request + w->request_pos, count);
        if (n == LITEWEBRTC_WS_AGAIN) return 0;
        if (n <= 0) return n ? n : LITEWEBRTC_WS_SYSTEM;
        w->request_pos += (size_t)n;
        if (w->request_pos < w->request_size) return 0;
        mbedtls_platform_zeroize(w->request, w->request_size); free(w->request); w->request = NULL;
        w->phase = UPGRADE_RECV;
    }
    if (w->phase == FRAMES && w->head && !w->tls_read_wait &&
        (p.revents & (w->tls_write_wait ? POLLIN : POLLOUT))) {
        int rc = flush(w);
        if (rc) return rc;
    }
    if (w->closing_error && !w->head) return w->closing_error;
    if (w->closing_error) return 0;
    if (w->close_received && w->close_sent && !w->head) {
        if (w->secure) (void)litewebrtc_ws_tls_shutdown(w);
        return finish(w, 0);
    }
    if (w->close_received) return 0;
    /* A TLS write that needs the socket readable must be retried with the
     * same buffer; don't hand those records to application read first. */
    if (w->secure && w->tls_write_wait) return 0;
    for (unsigned i = 0; i < 16; ++i) {
        unsigned char bytes[4096];
        int n = litewebrtc_ws_socket_read(w, bytes, sizeof(bytes));
        if (n == LITEWEBRTC_WS_AGAIN) break;
        if (n <= 0) return n ? n : LITEWEBRTC_WS_CLOSED_ERROR;
        w->last_rx = now_ms(); w->stats.bytes_received += (unsigned)n;
        int rc = w->phase == UPGRADE_RECV ? upgrade_read(w, bytes, (size_t)n) : litewebrtc_ws_frame_input(w, bytes, (size_t)n);
        if (rc) return rc;
        if (w->close_received) break;
    }
    if (w->state == LITEWEBRTC_WS_OPEN && w->config.ping_interval_ms && now >= w->next_ping) {
        int rc = litewebrtc_ws_ping(w, NULL, 0);
        if (rc && rc != LITEWEBRTC_WS_AGAIN) return rc;
        w->next_ping = now + w->config.ping_interval_ms;
    }
    return 0;
}

int litewebrtc_ws_poll(litewebrtc_ws *w, int timeout)
{
    if (!w || timeout < 0 || timeout > 1000) return LITEWEBRTC_WS_INVALID;
    if (w->busy || w->state == LITEWEBRTC_WS_CLOSED || w->state == LITEWEBRTC_WS_FAILED) return LITEWEBRTC_WS_STATE;
    w->busy = 1;
    int rc = step(w, timeout);
    if (rc) {
        if (!w->closing_error && (rc == LITEWEBRTC_WS_PROTOCOL || rc == LITEWEBRTC_WS_TOO_LARGE)) w->stats.protocol_errors++;
        if ((rc == LITEWEBRTC_WS_PROTOCOL || rc == LITEWEBRTC_WS_TOO_LARGE) && w->state == LITEWEBRTC_WS_OPEN &&
            !litewebrtc_ws_close(w, rc == LITEWEBRTC_WS_TOO_LARGE ? 1009 : 1002, NULL)) {
            w->closing_error = rc;
            rc = 0;
        } else finish(w, rc);
    }
    w->busy = 0;
    return rc;
}

litewebrtc_ws_state litewebrtc_ws_get_state(const litewebrtc_ws *w) { return w ? w->state : LITEWEBRTC_WS_CLOSED; }
const char *litewebrtc_ws_get_subprotocol(const litewebrtc_ws *w) { return w ? w->selected : ""; }
int litewebrtc_ws_get_stats(const litewebrtc_ws *w, litewebrtc_ws_stats *out)
{
    if (!w || !out) return LITEWEBRTC_WS_INVALID;
    *out = w->stats;
    out->queued_bytes = w->user_queued;
    out->max_message_size = w->config.max_message_size;
    out->max_send_message_size = send_limit(w);
    return 0;
}
const char *litewebrtc_ws_strerror(int rc)
{
    switch (rc) {
    case 0: return "ok";
    case LITEWEBRTC_WS_INVALID: return "invalid argument";
    case LITEWEBRTC_WS_SYSTEM: return "socket or system error";
    case LITEWEBRTC_WS_AGAIN: return "not accepted; retry later";
    case LITEWEBRTC_WS_STATE: return "invalid state or callback reentry";
    case LITEWEBRTC_WS_PROTOCOL: return "invalid WebSocket protocol";
    case LITEWEBRTC_WS_TIMEOUT: return "deadline expired";
    case LITEWEBRTC_WS_NOMEM: return "out of memory";
    case LITEWEBRTC_WS_TOO_LARGE: return "configured size limit exceeded";
    case LITEWEBRTC_WS_TLS: return "TLS handshake, trust or hostname verification failed";
    case LITEWEBRTC_WS_CLOSED_ERROR: return "connection ended without WebSocket close handshake";
    default: return "unknown error";
    }
}
