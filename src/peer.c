#include "internal.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static atomic_flag context_in_use = ATOMIC_FLAG_INIT;

uint64_t litewebrtc_p2p_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

void litewebrtc_p2p_state_change(litewebrtc_p2p_peer *p, litewebrtc_p2p_state state, int reason)
{
    if (state == p->state)
        return;
#if LITEWEBRTC_HAS_DIAGNOSTICS
    DIAG(p, ++p->diagnostics.state_changes);
    if (state == LITEWEBRTC_P2P_CONNECTED) DIAG(p, p->connected_at = litewebrtc_p2p_now());
#endif
    p->state = state;
    if (p->config.on_state)
        p->config.on_state(p, state, reason, p->config.user);
}

static void ice_state(juice_agent_t *agent, juice_state_t state, void *user)
{
    litewebrtc_p2p_peer *p = user;
    (void)agent;
    pthread_mutex_lock(&p->lock);
    p->ice_state = state;
    pthread_mutex_unlock(&p->lock);
}

static void ice_done(juice_agent_t *agent, void *user)
{
    litewebrtc_p2p_peer *p = user;
    (void)agent;
    pthread_mutex_lock(&p->lock);
    p->gathered = 1;
    pthread_mutex_unlock(&p->lock);
}

static void ice_receive(juice_agent_t *agent, const char *data, size_t size, void *user)
{
    litewebrtc_p2p_peer *p = user;
    (void)agent;
    pthread_mutex_lock(&p->lock);
    p->stats.packets_received++;
    p->stats.bytes_received += size;
    if (size && size <= LITEWEBRTC_P2P_MAX_PACKET && p->queued < p->config.incoming_queue_packets) {
        datagram *packet = &p->incoming[(p->read_index + p->queued) % p->config.incoming_queue_packets];
        packet->length = size;
        memcpy(packet->bytes, data, size);
        p->queued++;
#if LITEWEBRTC_HAS_DIAGNOSTICS
        if (p->queued > p->diagnostics.incoming_high_water_packets)
            p->diagnostics.incoming_high_water_packets = p->queued;
#endif
    } else {
        p->stats.queue_drops++;
    }
    pthread_mutex_unlock(&p->lock);
}

int litewebrtc_p2p_wire_send(litewebrtc_p2p_peer *p, const void *data, size_t size)
{
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    int admit = litewebrtc_admission_send(p, data, size);
    if (admit == LITEWEBRTC_P2P_AGAIN) { DIAG(p, ++p->diagnostics.send_backpressure); return admit; }
    if (admit) {
        DIAG(p, ++p->diagnostics.send_errors);
        return admit;
    }
#endif
    int rc = juice_send(p->ice, data, size);
    if (!rc) {
        pthread_mutex_lock(&p->lock);
        p->stats.packets_sent++;
        p->stats.bytes_sent += size;
        pthread_mutex_unlock(&p->lock);
        return 0;
    }
    if (rc == JUICE_ERR_AGAIN) {
        DIAG(p, ++p->diagnostics.send_backpressure);
        return LITEWEBRTC_P2P_AGAIN;
    }
    DIAG(p, ++p->diagnostics.send_errors);
    DIAG_ERROR(p, LITEWEBRTC_STAGE_ICE, rc);
    return LITEWEBRTC_P2P_SYSTEM;
}

int litewebrtc_p2p_context_create(litewebrtc_p2p_context **out)
{
    if (!out)
        return LITEWEBRTC_P2P_INVALID;
    *out = NULL;
    if (atomic_flag_test_and_set(&context_in_use))
        return LITEWEBRTC_P2P_STATE;
    litewebrtc_p2p_context *ctx = calloc(1, sizeof(*ctx));
    int rc = ctx ? litewebrtc_p2p_identity_init(ctx) : LITEWEBRTC_P2P_NOMEM;
    if (!rc) {
        rc = litewebrtc_p2p_media_init();
        if (!rc) {
            rc = litewebrtc_sctp_init();
            if (rc)
                litewebrtc_p2p_media_finish();
        }
    }
    if (rc) {
        if (ctx)
            litewebrtc_p2p_identity_free(ctx);
        free(ctx);
        atomic_flag_clear(&context_in_use);
        return rc;
    }
    ctx->timer_ms = litewebrtc_p2p_now();
    *out = ctx;
    return 0;
}

int litewebrtc_p2p_context_destroy(litewebrtc_p2p_context *ctx)
{
    if (!ctx)
        return LITEWEBRTC_P2P_INVALID;
    if (ctx->busy)
        return LITEWEBRTC_P2P_STATE;
    for (unsigned i = 0; i < LITEWEBRTC_P2P_MAX_PEERS; ++i)
        if (ctx->peers[i])
            return LITEWEBRTC_P2P_STATE;
    int rc = litewebrtc_sctp_finish();
    if (rc)
        return rc;
    litewebrtc_p2p_media_finish();
    litewebrtc_p2p_identity_free(ctx);
    free(ctx);
    atomic_flag_clear(&context_in_use);
    return 0;
}

void litewebrtc_p2p_config_init(litewebrtc_p2p_config *config)
{
    if (config) {
        memset(config, 0, sizeof(*config));
        config->data_channels = LITEWEBRTC_DATA_CHANNEL;
        config->media = !LITEWEBRTC_DATA_CHANNEL && LITEWEBRTC_MEDIA;
        config->audio_codec = LITEWEBRTC_P2P_OPUS;
        const litewebrtc_p2p_codec video[] = {LITEWEBRTC_P2P_H264, LITEWEBRTC_P2P_VP8, LITEWEBRTC_P2P_H265};
        const litewebrtc_p2p_codec audio[] = {LITEWEBRTC_P2P_OPUS, LITEWEBRTC_P2P_PCMA, LITEWEBRTC_P2P_PCMU, LITEWEBRTC_P2P_G722};
        for (unsigned i = 0; i < 3; ++i) if (litewebrtc_p2p_codec_supported(video[i])) { config->video_codec = video[i]; break; }
        for (unsigned i = 0; i < 4; ++i) if (litewebrtc_p2p_codec_supported(audio[i])) { config->audio_codec = audio[i]; break; }
        config->video_direction = config->audio_direction = LITEWEBRTC_P2P_SENDRECV;
        config->connect_timeout_ms = 30000;
        config->max_message_size = LITEWEBRTC_P2P_DEFAULT_MAX_MESSAGE;
        config->sctp_send_buffer = config->sctp_recv_buffer = 65536;
        config->buffered_low_threshold = 16384;
        config->incoming_queue_packets = 16;
        config->outgoing_queue_packets = 8;
        config->mtu = 1200;
    }
}

int litewebrtc_p2p_validate_config(const litewebrtc_p2p_config *config)
{
    if (!config || config->turn_count > 2 ||
        (!config->data_channels && !config->media && !config->audio) ||
        (config->port_end && config->port_end < config->port_begin) ||
        (unsigned)config->video_direction > LITEWEBRTC_P2P_SENDRECV || (unsigned)config->audio_direction > LITEWEBRTC_P2P_SENDRECV)
        return LITEWEBRTC_P2P_INVALID;
    int codec_rc = litewebrtc_codec_validate(config);
    if (codec_rc) return codec_rc;
    if (!config->max_message_size || config->max_message_size > 16u*1024u*1024u ||
        config->sctp_send_buffer < 4096 || config->sctp_send_buffer > 64u*1024u*1024u ||
        config->sctp_recv_buffer < config->max_message_size || config->sctp_recv_buffer > 64u*1024u*1024u ||
        config->buffered_low_threshold >= config->sctp_send_buffer ||
        !config->incoming_queue_packets || config->incoming_queue_packets > 1024 ||
        !config->outgoing_queue_packets || config->outgoing_queue_packets > 1024 ||
        config->mtu < 576 || config->mtu > 1400)
        return LITEWEBRTC_P2P_INVALID;
    if ((config->data_channels && !LITEWEBRTC_DATA_CHANNEL) || ((config->media || config->audio) && !LITEWEBRTC_MEDIA))
        return LITEWEBRTC_P2P_DISABLED;
    for (unsigned i = 0; i < config->turn_count; ++i)
        if (!config->turn[i].host || !config->turn[i].username || !config->turn[i].password)
            return LITEWEBRTC_P2P_INVALID;
    return 0;
}

int litewebrtc_p2p_peer_create(litewebrtc_p2p_context *ctx, litewebrtc_p2p_peer **out, const litewebrtc_p2p_config *config)
{
    if (!out) return LITEWEBRTC_P2P_INVALID;
    *out = NULL;
    if (!ctx) return LITEWEBRTC_P2P_INVALID;
    int config_rc = litewebrtc_p2p_validate_config(config);
    if (config_rc) return config_rc;
    if (ctx->busy) return LITEWEBRTC_P2P_STATE;
    unsigned index = 0;
    while (index < LITEWEBRTC_P2P_MAX_PEERS && ctx->peers[index])
        ++index;
    if (index == LITEWEBRTC_P2P_MAX_PEERS)
        return LITEWEBRTC_P2P_AGAIN;
    int reserve_rc = litewebrtc_admission_register(index);
    if (reserve_rc) return reserve_rc;

    juice_turn_server_t turns[2];
    for (unsigned i = 0; i < config->turn_count; ++i) {
        const litewebrtc_p2p_turn_server *turn = &config->turn[i];
        if (!turn->host || !turn->username || !turn->password)
            { litewebrtc_admission_unregister(index); return LITEWEBRTC_P2P_INVALID; }
        turns[i] = (juice_turn_server_t){turn->host, turn->username, turn->password, turn->port};
    }

    litewebrtc_p2p_peer *p = calloc(1, sizeof(*p));
    if (!p) { litewebrtc_admission_unregister(index); return LITEWEBRTC_P2P_NOMEM; }
    p->context = ctx;
    p->config = *config;
    p->video_codec = config->video_codec;
    p->video_receive_codec = config->video_asymmetric ? config->video_receive_codec : config->video_codec;
    p->audio_codec = config->audio_codec;
#if LITEWEBRTC_MEDIA && LITEWEBRTC_HAS_RETRANSMIT
    p->replay_window=64;
#endif
    p->incoming = calloc(config->incoming_queue_packets, sizeof(datagram));
#if LITEWEBRTC_DATA_CHANNEL
    p->outgoing = calloc(config->outgoing_queue_packets, sizeof(datagram));
    if (!p->outgoing) { free(p->incoming); free(p); litewebrtc_admission_unregister(index); return LITEWEBRTC_P2P_NOMEM; }
#endif
    if (!p->incoming) {
#if LITEWEBRTC_DATA_CHANNEL
        free(p->outgoing);
#endif
        free(p); litewebrtc_admission_unregister(index); return LITEWEBRTC_P2P_NOMEM;
    }
    p->config.connect_timeout_ms = config->connect_timeout_ms ? config->connect_timeout_ms : 30000;
    if (pthread_mutex_init(&p->lock, NULL)) {
        free(p->incoming);
#if LITEWEBRTC_DATA_CHANNEL
        free(p->outgoing);
#endif
        free(p);
        litewebrtc_admission_unregister(index);
        return LITEWEBRTC_P2P_SYSTEM;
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
#if LITEWEBRTC_DATA_CHANNEL
        free(p->outgoing);
#endif
        free(p);
        litewebrtc_admission_unregister(index);
        return LITEWEBRTC_P2P_SYSTEM;
    }
    int admission_rc = litewebrtc_admission_attach(index, p);
    if (admission_rc) {
        juice_destroy(p->ice);
        pthread_mutex_destroy(&p->lock);
        free(p->incoming);
#if LITEWEBRTC_DATA_CHANNEL
        free(p->outgoing);
#endif
        free(p);
        litewebrtc_admission_unregister(index);
        return admission_rc;
    }
    ctx->peers[index] = p;
    *out = p;
    return 0;
}

static void stop(litewebrtc_p2p_peer *p)
{
#if LITEWEBRTC_HAS_RETRANSMIT
    litewebrtc_retransmit_detach(p);
#endif
    litewebrtc_sctp_stop(p);
    litewebrtc_p2p_media_stop(p);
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

int litewebrtc_p2p_peer_destroy(litewebrtc_p2p_peer *p)
{
    if (!p)
        return LITEWEBRTC_P2P_INVALID;
    if (p->context->busy)
        return LITEWEBRTC_P2P_STATE;
    if (litewebrtc_admission_busy(p)) return LITEWEBRTC_P2P_STATE;
    unsigned slot = 0;
    while (slot < LITEWEBRTC_P2P_MAX_PEERS && p->context->peers[slot] != p) ++slot;
    stop(p); /* juice_destroy joins resolver/receive threads before queue release */
    for (unsigned i = 0; i < LITEWEBRTC_P2P_MAX_PEERS; ++i) {
        if (p->context->peers[i] == p)
            p->context->peers[i] = NULL;
    }
    if (slot < LITEWEBRTC_P2P_MAX_PEERS) litewebrtc_admission_unregister(slot);
    pthread_mutex_destroy(&p->lock);
    free(p->incoming);
#if LITEWEBRTC_DATA_CHANNEL
    free(p->outgoing);
#endif
    free(p);
    return 0;
}

int litewebrtc_p2p_close(litewebrtc_p2p_peer *p)
{
    if (!p)
        return LITEWEBRTC_P2P_INVALID;
    if (litewebrtc_admission_busy(p)) return LITEWEBRTC_P2P_STATE;
    if (p->context->busy)
        return LITEWEBRTC_P2P_STATE;
    p->context->busy = 1;
    if (p->tls_ready && p->ice)
        (void)mbedtls_ssl_close_notify(&p->tls);
    stop(p);
    litewebrtc_p2p_state_change(p, LITEWEBRTC_P2P_CLOSED, 0);
    p->context->busy = 0;
    return 0;
}

litewebrtc_p2p_state litewebrtc_p2p_get_state(const litewebrtc_p2p_peer *p)
{
    return p ? p->state : LITEWEBRTC_P2P_CLOSED;
}

int litewebrtc_p2p_get_stats(litewebrtc_p2p_peer *p, litewebrtc_p2p_stats *out)
{
    if (!p || !out)
        return LITEWEBRTC_P2P_INVALID;
    pthread_mutex_lock(&p->lock);
    *out = p->stats;
    out->queued_datagrams = p->queued;
    pthread_mutex_unlock(&p->lock);
    if (p->ice && p->tls_started)
        (void)juice_get_selected_addresses(p->ice, out->local_address,
            sizeof(out->local_address), out->remote_address, sizeof(out->remote_address));
    return 0;
}

int litewebrtc_p2p_get_media_info(const litewebrtc_p2p_peer *p, litewebrtc_p2p_media_info *info)
{
    if (!p || !info)
        return LITEWEBRTC_P2P_INVALID;
    if (!p->remote_set)
        return LITEWEBRTC_P2P_STATE;
    *info = (litewebrtc_p2p_media_info){p->negotiated_media, p->negotiated_audio,
        p->video_codec, p->audio_codec, (uint8_t)p->video_pt, (uint8_t)p->audio_pt,
        p->video_direction, p->audio_direction,
        p->video_receive_codec,
        (uint8_t)p->video_receive_pt};
    return 0;
}

int litewebrtc_p2p_get_config(const litewebrtc_p2p_peer *p, litewebrtc_p2p_config *out)
{
    if (!p || !out) return LITEWEBRTC_P2P_INVALID;
    *out = p->config;
    return 0;
}

int litewebrtc_p2p_set_datagram_admission(litewebrtc_p2p_peer *p, const litewebrtc_p2p_datagram_admission *a)
{
    if (!p) return LITEWEBRTC_P2P_INVALID;
    if (p->context->busy) return LITEWEBRTC_P2P_STATE;
    if (litewebrtc_admission_busy(p)) return LITEWEBRTC_P2P_STATE;
    unsigned slot = 0;
    while (slot < LITEWEBRTC_P2P_MAX_PEERS && p->context->peers[slot] != p) ++slot;
    return slot == LITEWEBRTC_P2P_MAX_PEERS ? LITEWEBRTC_P2P_STATE : litewebrtc_admission_set(slot, p, a);
}
int litewebrtc_p2p_get_datagram_admission(const litewebrtc_p2p_peer *p, litewebrtc_p2p_datagram_admission *a)
{
    if (!p || !a) return LITEWEBRTC_P2P_INVALID;
    if (litewebrtc_admission_busy(p)) return LITEWEBRTC_P2P_STATE;
    unsigned slot = 0;
    while (slot < LITEWEBRTC_P2P_MAX_PEERS && p->context->peers[slot] != p) ++slot;
    return slot == LITEWEBRTC_P2P_MAX_PEERS ? LITEWEBRTC_P2P_STATE : litewebrtc_admission_get(slot, p, a);
}

int litewebrtc_p2p_gather(litewebrtc_p2p_peer *p)
{
    if (!p)
        return LITEWEBRTC_P2P_INVALID;
    if (litewebrtc_admission_busy(p)) return LITEWEBRTC_P2P_STATE;
    if (p->context->busy || !p->ice || p->gathering)
        return LITEWEBRTC_P2P_STATE;
    if (juice_gather_candidates(p->ice))
        return LITEWEBRTC_P2P_SYSTEM;
    p->gathering = 1;
    return 0;
}

int litewebrtc_p2p_gathering_done(litewebrtc_p2p_peer *p)
{
    if (!p)
        return LITEWEBRTC_P2P_INVALID;
    pthread_mutex_lock(&p->lock);
    int done = p->gathered;
    pthread_mutex_unlock(&p->lock);
    return done;
}

int litewebrtc_p2p_add_remote_candidate(litewebrtc_p2p_peer *p, const char *candidate)
{
    if (!p || !candidate || strnlen(candidate, JUICE_MAX_CANDIDATE_SDP_STRING_LEN) >=
                              JUICE_MAX_CANDIDATE_SDP_STRING_LEN || strpbrk(candidate, "\r\n"))
        return LITEWEBRTC_P2P_INVALID;
    if (litewebrtc_admission_busy(p)) return LITEWEBRTC_P2P_STATE;
    if (p->context->busy || !p->ice || !p->remote_set)
        return LITEWEBRTC_P2P_STATE;
    int rc = juice_add_remote_candidate(p->ice, candidate);
    return rc == JUICE_ERR_IGNORED ? 0 : rc ? LITEWEBRTC_P2P_PROTOCOL : 0;
}

int litewebrtc_p2p_remote_gathering_done(litewebrtc_p2p_peer *p)
{
    if (!p)
        return LITEWEBRTC_P2P_INVALID;
    if (litewebrtc_admission_busy(p)) return LITEWEBRTC_P2P_STATE;
    if (p->context->busy || !p->ice || !p->remote_set)
        return LITEWEBRTC_P2P_STATE;
    return juice_set_remote_gathering_done(p->ice) ? LITEWEBRTC_P2P_SYSTEM : 0;
}

static int pop(litewebrtc_p2p_peer *p, datagram *dst)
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

static int step(litewebrtc_p2p_peer *p, uint64_t now)
{
    pthread_mutex_lock(&p->lock);
    juice_state_t ice = p->ice_state;
    pthread_mutex_unlock(&p->lock);
    if (!p->local_set || !p->remote_set)
        return 0;
    if (p->state == LITEWEBRTC_P2P_NEW)
        litewebrtc_p2p_state_change(p, LITEWEBRTC_P2P_CONNECTING, 0);
    /* libjuice owns ICE consent checks and terminal disconnect expiry. Permit
     * transient DISCONNECTED state to recover; add no second keepalive timer. */
    if (ice == JUICE_STATE_FAILED) {
        DIAG_ERROR(p, LITEWEBRTC_STAGE_ICE, LITEWEBRTC_P2P_SYSTEM);
        return LITEWEBRTC_P2P_SYSTEM;
    }
    if (p->state == LITEWEBRTC_P2P_CONNECTING && now - p->started >= p->config.connect_timeout_ms) {
        DIAG_ERROR(p, !p->tls_started ? LITEWEBRTC_STAGE_ICE :
            p->tls_ready && p->negotiated_data ? LITEWEBRTC_STAGE_SCTP : LITEWEBRTC_STAGE_DTLS, LITEWEBRTC_P2P_TIMEOUT);
        return LITEWEBRTC_P2P_TIMEOUT;
    }
    if (!p->tls_started) {
        if (ice != JUICE_STATE_CONNECTED && ice != JUICE_STATE_COMPLETED)
            return 0;
        int rc = litewebrtc_tls_start(p);
        if (rc) {
            DIAG_ERROR(p, LITEWEBRTC_STAGE_DTLS, rc);
            return rc;
        }
    }

    for (unsigned i = 0; i < ICE_QUEUE; ++i) {
        if (!p->tls_input.length && !pop(p, &p->tls_input))
            break;
        unsigned first = p->tls_input.bytes[0];
        if (first >= 20 && first <= 63) {
            int rc = litewebrtc_tls_step(p);
            if (rc || p->tls_input.length)
                return rc;
        } else {
            if (first >= 128 && first <= 191 && p->tls_ready && (p->negotiated_media || p->negotiated_audio))
                litewebrtc_p2p_media_input(p, &p->tls_input);
            p->tls_input.length = 0;
        }
    }
    int rc = litewebrtc_tls_step(p);
    if (!rc && p->tls_ready) {
        rc = litewebrtc_sctp_step(p);
        if (rc) { DIAG_ERROR(p, LITEWEBRTC_STAGE_SCTP, rc); }
    }
    return rc;
}

int litewebrtc_p2p_poll(litewebrtc_p2p_context *ctx, int timeout_ms)
{
    if (!ctx || timeout_ms < 0 || timeout_ms > 100)
        return LITEWEBRTC_P2P_INVALID;
    if (ctx->busy)
        return LITEWEBRTC_P2P_STATE;
    for (unsigned i = 0; i < LITEWEBRTC_P2P_MAX_PEERS; ++i)
        if (ctx->peers[i] && litewebrtc_admission_busy(ctx->peers[i])) return LITEWEBRTC_P2P_STATE;
    if (timeout_ms) {
        struct timespec sleep = {0, (long)timeout_ms * 1000000};
        (void)nanosleep(&sleep, NULL);
    }
    uint64_t now = litewebrtc_p2p_now();
    ctx->busy = 1;
    uint64_t elapsed = now - ctx->timer_ms;
    if (elapsed) {
        litewebrtc_sctp_timers(elapsed > UINT32_MAX ? UINT32_MAX : (uint32_t)elapsed);
        ctx->timer_ms = now;
    }
    for (unsigned i = 0; i < LITEWEBRTC_P2P_MAX_PEERS; ++i) {
        litewebrtc_p2p_peer *p = ctx->peers[i];
        if (!p || p->state >= LITEWEBRTC_P2P_FAILED)
            continue;
        int rc = step(p, now);
        if (rc) {
            stop(p);
            litewebrtc_p2p_state_change(p, rc == LITEWEBRTC_P2P_PEER_CLOSE_NOTIFY ? LITEWEBRTC_P2P_CLOSED : LITEWEBRTC_P2P_FAILED,
                             rc == LITEWEBRTC_P2P_PEER_CLOSE_NOTIFY ? 0 : rc);
        }
    }
    ctx->busy = 0;
    return 0;
}

const char *litewebrtc_p2p_strerror(int code)
{
    switch (code) {
    case LITEWEBRTC_P2P_OK: return "ok";
    case LITEWEBRTC_P2P_INVALID: return "invalid argument";
    case LITEWEBRTC_P2P_SYSTEM: return "transport or system error";
    case LITEWEBRTC_P2P_AGAIN: return "retry later";
    case LITEWEBRTC_P2P_STATE: return "invalid state";
    case LITEWEBRTC_P2P_CRYPTO: return "DTLS or certificate authentication failed";
    case LITEWEBRTC_P2P_TIMEOUT: return "connection timed out";
    case LITEWEBRTC_P2P_PROTOCOL: return "unsupported or invalid protocol message";
    case LITEWEBRTC_P2P_NOMEM: return "out of memory";
    case LITEWEBRTC_P2P_DISABLED: return "feature disabled";
    case LITEWEBRTC_P2P_TOO_LARGE: return "message exceeds configured or negotiated limit";
    default: return "unknown error";
    }
}
