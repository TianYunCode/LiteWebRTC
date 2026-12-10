#define _POSIX_C_SOURCE 200809L
#include "easy_ws.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Test-only line bridge. Python orchestrates the application protocol; every
 * network byte passes through the actual easy_ws C implementation. */
#define CAP 16448
static int failed;
static void erase(void *p, size_t n) { volatile unsigned char *b = p; while (n--) *b++ = 0; }
static void state(ews *ws, ews_state s, int reason, void *user)
{
    (void)user;
    printf("STATE %d %d\n", s, reason);
    if (reason == EWS_TLS) {
        ews_stats stats;
        ews_get_stats(ws, &stats);
        printf("TLS_ERROR %d %u\n", stats.tls_error, stats.tls_verify_flags);
    }
    if (s == EWS_FAILED) failed = 1;
}
static void message(ews *ws, ews_message_type type, const void *data, size_t size, void *user)
{
    (void)ws; (void)user;
    printf("%c ", type == EWS_TEXT ? 'T' : 'B');
    for (size_t i = 0; i < size; ++i) printf("%02x", ((const unsigned char *)data)[i]);
    putchar('\n');
}
static int nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
static int command(ews *ws, char *line, int *quit)
{
    if (!strcmp(line, "Q")) { *quit = 1; return 0; }
    if ((line[0] != 'T' && line[0] != 'B') || line[1] != ' ') return EWS_INVALID;
    char *bytes = line + 2;
    size_t length = strlen(bytes);
    if (length % 2 || length / 2 > 8192) return EWS_INVALID;
    for (size_t i = 0; i < length; i += 2) {
        int a = nibble(bytes[i]), b = nibble(bytes[i + 1]);
        if (a < 0 || b < 0) return EWS_INVALID;
        bytes[i / 2] = (char)(a * 16 + b);
    }
    return ews_send(ws, line[0] == 'T' ? EWS_TEXT : EWS_BINARY, bytes, length / 2);
}
int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3) return 2;
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);
    ews_config config;
    ews_config_init(&config);
    config.url = argv[1]; config.ca_file = argc == 3 ? argv[2] : NULL;
    config.max_message_size = 8192; config.max_send_queue = 65536;
    config.idle_timeout_ms = 90000; config.close_timeout_ms = 2000;
    config.on_state = state; config.on_message = message;
    const char *token = getenv("EWS_BEARER");
    char *auth = NULL;
    ews_header header = {"Authorization", NULL};
    if (token && *token) {
        size_t length = strlen(token);
        if (length > 1000 || strpbrk(token, "\r\n")) return 2;
        auth = malloc(length + 8);
        if (!auth) return 2;
        memcpy(auth, "Bearer ", 7); memcpy(auth + 7, token, length + 1);
        header.value = auth; config.headers = &header; config.header_count = 1;
    }
    ews *ws = NULL;
    int rc = ews_create(&ws, &config);
    if (auth) { erase(auth, strlen(auth)); free(auth); }
    unsetenv("EWS_BEARER");
    if (rc) { printf("CREATE_ERROR %d\n", rc); return 1; }
    int flags = fcntl(STDIN_FILENO, F_GETFL);
    if (flags < 0 || fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK)) { ews_destroy(ws); return 1; }
    char line[CAP]; size_t used = 0; int quit = 0;
    while (!quit && !failed) {
        char buf[4096]; ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
        if (!n) break;
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) { rc = EWS_SYSTEM; break; }
        for (ssize_t i = 0; i < n; ++i) {
            if (buf[i] == '\n') {
                line[used] = 0;
                int sent = command(ws, line, &quit);
                printf("SENT %d\n", sent);
                used = 0;
                if (sent && sent != EWS_AGAIN) { rc = sent; quit = 1; }
            } else if (used < sizeof(line) - 1) line[used++] = buf[i];
            else { rc = EWS_TOO_LARGE; quit = 1; break; }
        }
        if (!quit) {
            rc = ews_poll(ws, 5);
            if (rc || ews_get_state(ws) >= EWS_CLOSED) break;
        }
    }
    if (ews_get_state(ws) == EWS_OPEN) ews_close(ws, 1000, "test complete");
    for (unsigned i = 0; i < 450 && ews_get_state(ws) == EWS_CLOSING; ++i) ews_poll(ws, 5);
    ews_stats stats;
    ews_get_stats(ws, &stats);
    printf("TOTAL tx=%llu rx=%llu close=%u\n", (unsigned long long)stats.bytes_sent,
           (unsigned long long)stats.bytes_received, stats.peer_close_code);
    ews_destroy(ws);
    return rc || failed ? 1 : 0;
}
