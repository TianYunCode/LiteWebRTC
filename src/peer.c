#include "internal.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static atomic_flag context_in_use = ATOMIC_FLAG_INIT;

uint64_t ep2p_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

void ep2p_state_change(ep2p_peer *p, ep2p_state state, int reason)
{
    if (state == p->state)
        return;
    p->state = state;
    if (p->config.on_state)
        p->config.on_state(p, state, reason, p->config.user);
}

static void ice_state(juice_agent_t *agent, juice_state_t state, void *user)
{
    ep2p_peer *p = user;
    (void)agent;
    pthread_mutex_lock(&p->lock);
    p->ice_state = state;
    pthread_mutex_unlock(&p->lock);
}

static void ice_done(juice_agent_t *agent, void *user)
{
    ep2p_peer *p = user;
    (void)agent;
    pthread_mutex_lock(&p->lock);
    p->gathered = 1;
    pthread_mutex_unlock(&p->lock);
}

static void ice_receive(juice_agent_t *agent, const char *data, size_t size, void *user)
{
    ep2p_peer *p = user;
    (void)agent;
    pthread_mutex_lock(&p->lock);
    p->stats.packets_received++;
    p->stats.bytes_received += size;
    if (size && size <= EP2P_MAX_PACKET && p->queued < p->config.incoming_queue_packets) {
        datagram *packet = &p->incoming[(p->read_index + p->queued) % p->config.incoming_queue_packets];
        packet->length = size;
        memcpy(packet->bytes, data, size);
        p->queued++;
    } else {
        p->stats.queue_drops++;
    }
    pthread_mutex_unlock(&p->lock);
}

int ep2p_wire_send(ep2p_peer *p, const void *data, size_t size)
{
    int rc = juice_send(p->ice, data, size);
    if (!rc) {
        pthread_mutex_lock(&p->lock);
        p->stats.packets_sent++;
        p->stats.bytes_sent += size;
        pthread_mutex_unlock(&p->lock);
        return 0;
    }
    return rc == JUICE_ERR_AGAIN ? EP2P_AGAIN : EP2P_SYSTEM;
}

int ep2p_context_create(ep2p_context **out)
{
    if (!out)
        return EP2P_INVALID;
    *out = NULL;
    if (atomic_flag_test_and_set(&context_in_use))
        return EP2P_STATE;
    ep2p_context *ctx = calloc(1, sizeof(*ctx));
    int rc = ctx ? ep2p_identity_init(ctx) : EP2P_NOMEM;
    if (!rc) {
        rc = ep2p_media_init();
        if (!rc) {
            rc = ep2p_sctp_init();
            if (rc)
                ep2p_media_finish();
        }
    }
    if (rc) {
        if (ctx)
            ep2p_identity_free(ctx);
        free(ctx);
        atomic_flag_clear(&context_in_use);
        return rc;
    }
    ctx->timer_ms = ep2p_now();
    *out = ctx;
    return 0;
}

int ep2p_context_destroy(ep2p_context *ctx)
{
    if (!ctx)
        return EP2P_INVALID;
    if (ctx->busy)
        return EP2P_STATE;
    for (unsigned i = 0; i < EP2P_MAX_PEERS; ++i)
        if (ctx->peers[i])
            return EP2P_STATE;
    int rc = ep2p_sctp_finish();
    if (rc)
        return rc;
    ep2p_media_finish();
    ep2p_identity_free(ctx);
    free(ctx);
    atomic_flag_clear(&context_in_use);
    return 0;
}

void ep2p_config_init(ep2p_config *config)
{
    if (config) {
        memset(config, 0, sizeof(*config));
        config->data_channels = EP2P_DATA_CHANNEL;
        config->media = !EP2P_DATA_CHANNEL && EP2P_MEDIA;
        config->audio_codec = EP2P_OPUS;
        config->video_direction = config->audio_direction = EP2P_SENDRECV;
        config->connect_timeout_ms = 30000;
        config->max_message_size = 32768;
        config->sctp_send_buffer = config->sctp_recv_buffer = 65536;
        config->buffered_low_threshold = 16384;
        config->incoming_queue_packets = 16;
        config->outgoing_queue_packets = 8;
        config->mtu = 1200;
    }
}

int ep2p_peer_create(ep2p_context *ctx, ep2p_peer **out, const ep2p_config *config)
{
    if (!out)
        return EP2P_INVALID;
    *out = NULL;
    if (!ctx || !config || config->turn_count > 2 ||
        (!config->data_channels && !config->media && !config->audio) ||
        (config->port_end && config->port_end < config->port_begin) ||
        (config->video_codec != EP2P_H264 && config->video_codec != EP2P_H265) ||
        (config->video_asymmetric && config->video_receive_codec != EP2P_H264 && config->video_receive_codec != EP2P_H265) ||
        (unsigned)config->video_direction > EP2P_SENDRECV || (unsigned)config->audio_direction > EP2P_SENDRECV ||
        (config->audio_codec != EP2P_OPUS && config->audio_codec != EP2P_PCMA && config->audio_codec != EP2P_PCMU))
        return EP2P_INVALID;
    if (ctx->busy)
        return EP2P_STATE;
    if (!config->max_message_size || config->max_message_size > 16u*1024u*1024u ||
        config->sctp_send_buffer < 4096 || config->sctp_send_buffer > 64u*1024u*1024u ||
        config->sctp_recv_buffer < config->max_message_size || config->sctp_recv_buffer > 64u*1024u*1024u ||
        config->buffered_low_threshold >= config->sctp_send_buffer ||
        !config->incoming_queue_packets || config->incoming_queue_packets > 1024 ||
        !config->outgoing_queue_packets || config->outgoing_queue_packets > 1024 ||
        config->mtu < 576 || config->mtu > 1400)
        return EP2P_INVALID;
    if ((config->data_channels && !EP2P_DATA_CHANNEL) || ((config->media || config->audio) && !EP2P_MEDIA))
        return EP2P_DISABLED;
    unsigned index = 0;
    while (index < EP2P_MAX_PEERS && ctx->peers[index])
        ++index;
    if (index == EP2P_MAX_PEERS)
        return EP2P_AGAIN;

    juice_turn_server_t turns[2];
    for (unsigned i = 0; i < config->turn_count; ++i) {
        const ep2p_turn_server *turn = &config->turn[i];
        if (!turn->host || !turn->username || !turn->password)
            return EP2P_INVALID;
        turns[i] = (juice_turn_server_t){turn->host, turn->username, turn->password, turn->port};
    }

    ep2p_peer *p = calloc(1, sizeof(*p));
    if (!p)
        return EP2P_NOMEM;
    p->context = ctx;
    p->config = *config;
    p->incoming = calloc(config->incoming_queue_packets, sizeof(datagram));
#if EP2P_DATA_CHANNEL
    p->outgoing = calloc(config->outgoing_queue_packets, sizeof(datagram));
    if (!p->outgoing) { free(p->incoming); free(p); return EP2P_NOMEM; }
#endif
    if (!p->incoming) {
#if EP2P_DATA_CHANNEL
        free(p->outgoing);
#endif
        free(p); return EP2P_NOMEM;
    }
    p->config.connect_timeout_ms = config->connect_timeout_ms ? config->connect_timeout_ms : 30000;
    if (pthread_mutex_init(&p->lock, NULL)) {
        free(p->incoming);
#if EP2P_DATA_CHANNEL
        free(p->outgoing);
#endif
        free(p);
        return EP2P_SYSTEM;
    }
    mbedtls_ssl_init(&p->tls);
    mbedtls_ssl_config_init(&p->tls_config);
    juice_config_t ice = {
        .concurrency_mode = JUICE_CONCURRENCY_MODE_POLL,
        .stun_server_host = config->stun_host, .stun_server_port = config->stun_port,
        .turn_servers = turns, .turn_servers_count = config->turn_count,
        .bind_address = config->bind_address,
        .local_port_range_begin = config->port_begin,
        .local_port_range_end = config->port_end ? config->port_end : config->port_begin,
        .cb_state_changed = ice_state, .cb_gathering_done = ice_done,
        .cb_recv = ice_receive, .user_ptr = p,
    };
    p->ice = juice_create(&ice);
    if (!p->ice) {
        pthread_mutex_destroy(&p->lock);
        free(p->incoming);
#if EP2P_DATA_CHANNEL
        free(p->outgoing);
#endif
        free(p);
        return EP2P_SYSTEM;
    }
    ctx->peers[index] = p;
    *out = p;
    return 0;
}

static void stop(ep2p_peer *p)
{
    ep2p_sctp_stop(p);
    ep2p_media_stop(p);
    if (p->ice) {
        juice_destroy(p->ice);
        p->ice = NULL;
    }
    pthread_mutex_lock(&p->lock);
    p->queued = 0;
    pthread_mutex_unlock(&p->lock);
    mbedtls_ssl_free(&p->tls);
    mbedtls_ssl_config_free(&p->tls_config);
}

int ep2p_peer_destroy(ep2p_peer *p)
{
    if (!p)
        return EP2P_INVALID;
    if (p->context->busy)
        return EP2P_STATE;
    for (unsigned i = 0; i < EP2P_MAX_PEERS; ++i) {
        if (p->context->peers[i] == p)
            p->context->peers[i] = NULL;
    }
    stop(p);
    pthread_mutex_destroy(&p->lock);
    free(p->incoming);
#if EP2P_DATA_CHANNEL
    free(p->outgoing);
#endif
    free(p);
    return 0;
}

int ep2p_close(ep2p_peer *p)
{
    if (!p)
        return EP2P_INVALID;
    if (p->context->busy)
        return EP2P_STATE;
    p->context->busy = 1;
    if (p->tls_ready && p->ice)
        (void)mbedtls_ssl_close_notify(&p->tls);
    stop(p);
    ep2p_state_change(p, EP2P_CLOSED, 0);
    p->context->busy = 0;
    return 0;
}

ep2p_state ep2p_get_state(const ep2p_peer *p)
{
    return p ? p->state : EP2P_CLOSED;
}

int ep2p_get_stats(ep2p_peer *p, ep2p_stats *out)
{
    if (!p || !out)
        return EP2P_INVALID;
    pthread_mutex_lock(&p->lock);
    *out = p->stats;
    out->queued_datagrams = p->queued;
    pthread_mutex_unlock(&p->lock);
    if (p->ice && p->tls_started)
        (void)juice_get_selected_addresses(p->ice, out->local_address,
            sizeof(out->local_address), out->remote_address, sizeof(out->remote_address));
    return 0;
}

int ep2p_get_media_info(const ep2p_peer *p, ep2p_media_info *info)
{
    if (!p || !info)
        return EP2P_INVALID;
    if (!p->remote_set)
        return EP2P_STATE;
    *info = (ep2p_media_info){p->negotiated_media, p->negotiated_audio,
        p->config.video_codec, p->config.audio_codec, (uint8_t)p->video_pt, (uint8_t)p->audio_pt,
        p->video_direction, p->audio_direction,
        p->config.video_asymmetric ? p->config.video_receive_codec : p->config.video_codec,
        (uint8_t)p->video_receive_pt};
    return 0;
}

int ep2p_get_config(const ep2p_peer *p, ep2p_config *out)
{
    if (!p || !out) return EP2P_INVALID;
    *out = p->config;
    return 0;
}

int ep2p_gather(ep2p_peer *p)
{
    if (!p)
        return EP2P_INVALID;
    if (p->context->busy || !p->ice || p->gathering)
        return EP2P_STATE;
    if (juice_gather_candidates(p->ice))
        return EP2P_SYSTEM;
    p->gathering = 1;
    return 0;
}

int ep2p_gathering_done(ep2p_peer *p)
{
    if (!p)
        return EP2P_INVALID;
    pthread_mutex_lock(&p->lock);
    int done = p->gathered;
    pthread_mutex_unlock(&p->lock);
    return done;
}

int ep2p_add_remote_candidate(ep2p_peer *p, const char *candidate)
{
    if (!p || !candidate || strnlen(candidate, JUICE_MAX_CANDIDATE_SDP_STRING_LEN) >=
                              JUICE_MAX_CANDIDATE_SDP_STRING_LEN || strpbrk(candidate, "\r\n"))
        return EP2P_INVALID;
    if (p->context->busy || !p->ice || !p->remote_set)
        return EP2P_STATE;
    int rc = juice_add_remote_candidate(p->ice, candidate);
    return rc == JUICE_ERR_IGNORED ? 0 : rc ? EP2P_PROTOCOL : 0;
}

int ep2p_remote_gathering_done(ep2p_peer *p)
{
    if (!p)
        return EP2P_INVALID;
    if (p->context->busy || !p->ice || !p->remote_set)
        return EP2P_STATE;
    return juice_set_remote_gathering_done(p->ice) ? EP2P_SYSTEM : 0;
}

static int pop(ep2p_peer *p, datagram *dst)
{
    pthread_mutex_lock(&p->lock);
    int available = p->queued != 0;
    if (available) {
        const datagram *src = &p->incoming[p->read_index];
        dst->length = src->length;
        memcpy(dst->bytes, src->bytes, src->length);
        p->read_index = (p->read_index + 1) % p->config.incoming_queue_packets;
        p->queued--;
    }
    pthread_mutex_unlock(&p->lock);
    return available;
}

static int step(ep2p_peer *p, uint64_t now)
{
    pthread_mutex_lock(&p->lock);
    juice_state_t ice = p->ice_state;
    pthread_mutex_unlock(&p->lock);
    if (!p->local_set || !p->remote_set)
        return 0;
    if (p->state == EP2P_NEW)
        ep2p_state_change(p, EP2P_CONNECTING, 0);
    if (ice == JUICE_STATE_FAILED || (p->state == EP2P_CONNECTED && ice == JUICE_STATE_DISCONNECTED))
        return EP2P_SYSTEM;
    if (p->state == EP2P_CONNECTING && now - p->started >= p->config.connect_timeout_ms)
        return EP2P_TIMEOUT;
    if (!p->tls_started) {
        if (ice != JUICE_STATE_CONNECTED && ice != JUICE_STATE_COMPLETED)
            return 0;
        int rc = ep2p_tls_start(p);
        if (rc)
            return rc;
    }

    for (unsigned i = 0; i < ICE_QUEUE; ++i) {
        if (!p->tls_input.length && !pop(p, &p->tls_input))
            break;
        unsigned first = p->tls_input.bytes[0];
        if (first >= 20 && first <= 63) {
            int rc = ep2p_tls_step(p);
            if (rc || p->tls_input.length)
                return rc;
        } else {
            if (first >= 128 && first <= 191 && p->tls_ready && (p->negotiated_media || p->negotiated_audio))
                ep2p_media_input(p, &p->tls_input);
            p->tls_input.length = 0;
        }
    }
    int rc = ep2p_tls_step(p);
    if (!rc && p->tls_ready)
        rc = ep2p_sctp_step(p);
    return rc;
}

int ep2p_poll(ep2p_context *ctx, int timeout_ms)
{
    if (!ctx || timeout_ms < 0 || timeout_ms > 100)
        return EP2P_INVALID;
    if (ctx->busy)
        return EP2P_STATE;
    if (timeout_ms) {
        struct timespec sleep = {0, (long)timeout_ms * 1000000};
        (void)nanosleep(&sleep, NULL);
    }
    uint64_t now = ep2p_now();
    ctx->busy = 1;
    uint64_t elapsed = now - ctx->timer_ms;
    if (elapsed) {
        ep2p_sctp_timers(elapsed > UINT32_MAX ? UINT32_MAX : (uint32_t)elapsed);
        ctx->timer_ms = now;
    }
    for (unsigned i = 0; i < EP2P_MAX_PEERS; ++i) {
        ep2p_peer *p = ctx->peers[i];
        if (!p || p->state >= EP2P_FAILED)
            continue;
        int rc = step(p, now);
        if (rc) {
            stop(p);
            ep2p_state_change(p, rc == EP2P_PEER_CLOSE_NOTIFY ? EP2P_CLOSED : EP2P_FAILED,
                             rc == EP2P_PEER_CLOSE_NOTIFY ? 0 : rc);
        }
    }
    ctx->busy = 0;
    return 0;
}

const char *ep2p_strerror(int code)
{
    switch (code) {
    case EP2P_OK: return "ok";
    case EP2P_INVALID: return "invalid argument";
    case EP2P_SYSTEM: return "transport or system error";
    case EP2P_AGAIN: return "retry later";
    case EP2P_STATE: return "invalid state";
    case EP2P_CRYPTO: return "DTLS or certificate authentication failed";
    case EP2P_TIMEOUT: return "connection timed out";
    case EP2P_PROTOCOL: return "unsupported or invalid protocol message";
    case EP2P_NOMEM: return "out of memory";
    case EP2P_DISABLED: return "feature disabled";
    case EP2P_TOO_LARGE: return "message exceeds configured or negotiated limit";
    default: return "unknown error";
    }
}
