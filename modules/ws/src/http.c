#include "internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <mbedtls/base64.h>
#include <mbedtls/sha1.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/random.h>

int litewebrtc_ws_random(void *out, size_t size)
{
    unsigned char *dest = out;
    while (size) {
        ssize_t n = getrandom(dest, size, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return LITEWEBRTC_WS_SYSTEM;
        dest += n;
        size -= (size_t)n;
    }
    return 0;
}

int litewebrtc_ws_utf8(const unsigned char *s, size_t n)
{
    while (n) {
        unsigned a = *s++, need, min = 128, max = 191;
        --n;
        if (a < 128) continue;
        if (a >= 194 && a <= 223) need = 1;
        else if (a >= 224 && a <= 239) {
            need = 2;
            if (a == 224) min = 160;
            if (a == 237) max = 159;
        } else if (a >= 240 && a <= 244) {
            need = 3;
            if (a == 240) min = 144;
            if (a == 244) max = 143;
        } else return 0;
        if (n < need || *s < min || *s > max) return 0;
        for (unsigned i = 1; i < need; ++i) if (s[i] < 128 || s[i] > 191) return 0;
        s += need;
        n -= need;
    }
    return 1;
}

static int token(const char *s)
{
    if (!s || !*s) return 0;
    for (; *s; ++s) {
        unsigned c = (unsigned char)*s;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || strchr("!#$%&'*+-.^_`|~", (int)c))) return 0;
    }
    return 1;
}

static int value(const char *s)
{
    for (; *s; ++s) if (((unsigned char)*s < 32 && *s != '\t') || *s == 127) return 0;
    return 1;
}

static int add(litewebrtc_ws *w, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(w->http + w->http_size, LITEWEBRTC_WS_HTTP_LIMIT - w->http_size, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= LITEWEBRTC_WS_HTTP_LIMIT - w->http_size) return LITEWEBRTC_WS_TOO_LARGE;
    w->http_size += (size_t)n;
    return 0;
}

static int url(litewebrtc_ws *w, const char *s, const char **target)
{
    if (!s || strnlen(s, LITEWEBRTC_WS_MAX_URL) >= LITEWEBRTC_WS_MAX_URL) return LITEWEBRTC_WS_INVALID;
    w->secure = !strncmp(s, "wss://", 6);
    if (!w->secure && strncmp(s, "ws://", 5)) return LITEWEBRTC_WS_INVALID;
    for (const char *p = s; *p; ++p)
        if ((unsigned char)*p <= 32 || (unsigned char)*p >= 127 || *p == '#' || *p == '\\') return LITEWEBRTC_WS_INVALID;
    s += w->secure ? 6 : 5;
    const char *end = s + strcspn(s, "/?");
    size_t n = (size_t)(end - s);
    if (!n || n >= sizeof(w->authority) || memchr(s, '@', n)) return LITEWEBRTC_WS_INVALID;
    memcpy(w->authority, s, n);
    const char *begin = s, *limit = end, *port = NULL;
    if (*s == '[') {
        ++begin;
        limit = memchr(begin, ']', (size_t)(end - begin));
        if (!limit || (limit + 1 != end && limit[1] != ':')) return LITEWEBRTC_WS_INVALID;
        if (limit + 1 != end) port = limit + 2;
    } else {
        const char *colon = memchr(s, ':', n);
        if (colon) { limit = colon; port = colon + 1; }
    }
    n = (size_t)(limit - begin);
    if (!n || n >= sizeof(w->host)) return LITEWEBRTC_WS_INVALID;
    memcpy(w->host, begin, n);
    if (*s == '[') {
        struct in6_addr bytes;
        if (inet_pton(AF_INET6, w->host, &bytes) != 1) return LITEWEBRTC_WS_INVALID;
    } else if (strspn(w->host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != n) {
        return LITEWEBRTC_WS_INVALID;
    }
    unsigned num = w->secure ? 443u : 80u;
    if (port) {
        if (port == end) return LITEWEBRTC_WS_INVALID;
        num = 0;
        for (; port < end; ++port) {
            if (*port < '0' || *port > '9') return LITEWEBRTC_WS_INVALID;
            num = num * 10 + (unsigned)(*port - '0');
            if (num > 65535) return LITEWEBRTC_WS_INVALID;
        }
        if (!num) return LITEWEBRTC_WS_INVALID;
    }
    snprintf(w->port, sizeof(w->port), "%u", (unsigned)(uint16_t)num);
    *target = end;
    return 0;
}

int litewebrtc_ws_build_request(litewebrtc_ws *w, const litewebrtc_ws_config *c)
{
    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    const char *target;
    int rc = url(w, c->url, &target);
    if (rc) return rc;
    if (c->subprotocol) {
        size_t n = strnlen(c->subprotocol, sizeof(w->protocol));
        if (n >= sizeof(w->protocol) || !token(c->subprotocol)) return LITEWEBRTC_WS_INVALID;
        memcpy(w->protocol, c->subprotocol, n);
    }
    if (c->header_count > LITEWEBRTC_WS_MAX_HEADERS || (c->header_count && !c->headers)) return LITEWEBRTC_WS_INVALID;
    w->http = malloc(LITEWEBRTC_WS_HTTP_LIMIT + 1);
    if (!w->http) return LITEWEBRTC_WS_NOMEM;
    unsigned char nonce[16], key[25], joined[24 + sizeof(guid) - 1], sha[20];
    size_t n;
    if (litewebrtc_ws_random(nonce, sizeof(nonce)) || mbedtls_base64_encode(key, sizeof(key), &n, nonce, sizeof(nonce)))
        return LITEWEBRTC_WS_SYSTEM;
    memcpy(joined, key, 24);
    memcpy(joined + 24, guid, sizeof(guid) - 1);
    if (mbedtls_sha1(joined, sizeof(joined), sha) ||
        mbedtls_base64_encode((unsigned char *)w->accept, sizeof(w->accept), &n, sha, sizeof(sha)))
        return LITEWEBRTC_WS_SYSTEM;
    rc = add(w, "GET %s%s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
             "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n", *target == '/' ? "" : "/",
             target, w->authority, (char *)key);
    if (!rc && w->protocol[0]) rc = add(w, "Sec-WebSocket-Protocol: %s\r\n", w->protocol);
    for (size_t i = 0; i < c->header_count && !rc; ++i) {
        const char *k = c->headers[i].name, *v = c->headers[i].value;
        if (!k || !v || strnlen(k, LITEWEBRTC_WS_MAX_HEADER_NAME) >= LITEWEBRTC_WS_MAX_HEADER_NAME ||
            strnlen(v, LITEWEBRTC_WS_MAX_HEADER_VALUE) >= LITEWEBRTC_WS_MAX_HEADER_VALUE || !token(k) || !value(v) ||
            !strcasecmp(k, "Host") || !strcasecmp(k, "Connection") || !strcasecmp(k, "Upgrade") ||
            !strcasecmp(k, "Content-Length") || !strcasecmp(k, "Transfer-Encoding") ||
            !strncasecmp(k, "Sec-WebSocket-", 14)) return LITEWEBRTC_WS_INVALID;
        rc = add(w, "%s: %s\r\n", k, v);
    }
    return rc ? rc : add(w, "\r\n");
}

static int has_token(const char *s, const char *key)
{
    while (*s) {
        while (*s == ' ' || *s == '\t') ++s;
        size_t n = strcspn(s, ",");
        const char *end = s + n;
        while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) --n;
        if (n == strlen(key) && !strncasecmp(s, key, n)) return 1;
        s = *end ? end + 1 : end;
    }
    return 0;
}

/* Input contains headers only, including the final empty line. */
int litewebrtc_ws_parse_upgrade(litewebrtc_ws *w)
{
    char *line = w->http;
    char *end = strstr(line, "\r\n");
    if (!end || end - line < 12 || strncmp(line, "HTTP/1.1 101", 12) ||
        (end - line > 12 && line[12] != ' ')) return LITEWEBRTC_WS_PROTOCOL;
    int upgrade = 0, connection = 0, accept = 0, selected = 0;
    for (line = end + 2; *line && strncmp(line, "\r\n", 2); line = end + 2) {
        end = strstr(line, "\r\n");
        if (!end) return LITEWEBRTC_WS_PROTOCOL;
        *end = 0;
        char *v = strchr(line, ':');
        if (!v) return LITEWEBRTC_WS_PROTOCOL;
        *v++ = 0;
        if (!token(line) || !value(v)) return LITEWEBRTC_WS_PROTOCOL;
        while (*v == ' ' || *v == '\t') ++v;
        char *tail = end;
        while (tail > v && (tail[-1] == ' ' || tail[-1] == '\t')) *--tail = 0;
        if (!strcasecmp(line, "Upgrade")) upgrade |= has_token(v, "websocket");
        else if (!strcasecmp(line, "Connection")) connection |= has_token(v, "Upgrade");
        else if (!strcasecmp(line, "Sec-WebSocket-Accept")) {
            if (accept || strcmp(v, w->accept)) return LITEWEBRTC_WS_PROTOCOL;
            accept = 1;
        } else if (!strcasecmp(line, "Sec-WebSocket-Protocol")) {
            if (selected || !w->protocol[0] || strcmp(v, w->protocol)) return LITEWEBRTC_WS_PROTOCOL;
            strcpy(w->selected, v);
            selected = 1;
        } else if (!strcasecmp(line, "Sec-WebSocket-Extensions")) return LITEWEBRTC_WS_PROTOCOL;
    }
    return upgrade && connection && accept ? 0 : LITEWEBRTC_WS_PROTOCOL;
}
