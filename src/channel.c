#include "internal.h"

#include <string.h>

void litewebrtc_p2p_channel_config_init(litewebrtc_p2p_channel_config *config)
{
    if (config)
        *config = (litewebrtc_p2p_channel_config){1, -1, -1};
}

#if LITEWEBRTC_DATA_CHANNEL
#include <arpa/inet.h>
#include <errno.h>
#include <stdlib.h>
#include <usrsctp.h>

static int output(void *address, void *buffer, size_t length, uint8_t tos, uint8_t df)
{
    litewebrtc_p2p_peer *p = address;
    (void)tos; (void)df;
    if (!p || length > LITEWEBRTC_P2P_MAX_PACKET || p->out_count == p->config.outgoing_queue_packets)
        return ENOBUFS;
    datagram *packet = &p->outgoing[(p->out_index + p->out_count) % p->config.outgoing_queue_packets];
    packet->length = length;
    memcpy(packet->bytes, buffer, length);
    p->out_count++;
    return 0;
}

int litewebrtc_sctp_init(void)
{
    usrsctp_init_nothreads(0, output, NULL);
    usrsctp_sysctl_set_sctp_ecn_enable(0);
    usrsctp_sysctl_set_sctp_auto_asconf(0);
    usrsctp_sysctl_set_sctp_asconf_enable(0);
    usrsctp_sysctl_set_sctp_blackhole(2);
    usrsctp_sysctl_set_sctp_default_frag_interleave(0);
    return 0;
}

int litewebrtc_sctp_finish(void)
{
    return usrsctp_finish() ? LITEWEBRTC_P2P_AGAIN : 0;
}

void litewebrtc_sctp_timers(uint32_t elapsed)
{
    usrsctp_handle_timers(elapsed);
}

static data_channel *find_channel(litewebrtc_p2p_peer *p, uint16_t id)
{
    for (unsigned i = 0; i < LITEWEBRTC_P2P_MAX_CHANNELS; ++i)
        if (p->channels[i].state && p->channels[i].id == id)
            return &p->channels[i];
    return NULL;
}

static data_channel *free_channel(litewebrtc_p2p_peer *p)
{
    for (unsigned i = 0; i < LITEWEBRTC_P2P_MAX_CHANNELS; ++i)
        if (!p->channels[i].state)
            return &p->channels[i];
    return NULL;
}

static void opened(litewebrtc_p2p_peer *p, data_channel *channel)
{
    channel->state = 3;
    p->stats.data_channels_open++;
    if (p->config.on_channel)
        p->config.on_channel(p, channel->id, channel->label, p->config.user);
}

static void closed(litewebrtc_p2p_peer *p, data_channel *c)
{
    uint16_t id = c->id;
    litewebrtc_p2p_send_item **link = &p->send_head;
    p->send_tail = NULL;
    while (*link) {
        litewebrtc_p2p_send_item *m = *link;
        if (m->id == id) {
            *link = m->next;
            p->buffered -= (uint32_t)(sizeof(*m) + (m->size ? m->size : 1));
            free(m);
        } else { p->send_tail = m; link = &m->next; }
    }
    if (c->state == 3 || c->state == 5) p->stats.data_channels_open--;
    memset(c, 0, sizeof(*c));
    if (p->config.on_channel_closed && p->context->busy)
        p->config.on_channel_closed(p, id, p->config.user);
}

static uint16_t read16(const uint8_t *p)
{
    return (uint16_t)((unsigned)p[0] << 8 | p[1]);
}

static uint32_t read32(const uint8_t *p)
{
    return (uint32_t)read16(p) << 16 | read16(p + 2);
}

static void write16(uint8_t *p, uint16_t value)
{
    p[0] = value >> 8; p[1] = value;
}

static void write32(uint8_t *p, uint32_t value)
{
    write16(p, value >> 16); write16(p + 2, value);
}

static void deliver(litewebrtc_p2p_peer *p, uint16_t stream, uint32_t ppid, const uint8_t *data, size_t size)
{
    data_channel *channel = find_channel(p, stream);
    if (ppid == 50) {
        if (size == 1 && data[0] == 2 && channel && channel->state == 2) {
            opened(p, channel);
        } else if (size >= 12 && data[0] == 3 && !channel) {
            /* Allocate local IDs by DTLS role. Accept unused remote IDs even
             * when an endpoint allocates them by ICE role (e.g. aiortc). */
            uint8_t type = data[1] & 0x7f;
            uint16_t label_length = read16(data + 8);
            uint16_t protocol_length = read16(data + 10);
            uint32_t reliability = read32(data + 4);
            if (type > 2 || label_length > MAX_LABEL ||
                size != 12u + label_length + protocol_length ||
                (type == 1 && reliability > 65535) || reliability > INT32_MAX ||
                memchr(data + 12, 0, label_length))
                return;
            channel = free_channel(p);
            if (!channel)
                return;
            litewebrtc_p2p_channel_config_init(&channel->options);
            channel->id = stream;
            channel->state = 4;
            channel->options.ordered = !(data[1] & 0x80);
            if (type == 1)
                channel->options.max_retransmits = (int)reliability;
            else if (type == 2)
                channel->options.max_lifetime_ms = (int)reliability;
            memcpy(channel->label, data + 12, label_length);
            channel->label[label_length] = 0;
        }
        return;
    }
    if (!channel || channel->state != 3)
        return;
    if (ppid != 51 && ppid != 53 && ppid != 56 && ppid != 57)
        return;
    if ((ppid == 56 || ppid == 57) && size != 1)
        return;
    if (p->config.on_message)
        p->config.on_message(p, stream, ppid == 51 || ppid == 56, data,
                             ppid == 56 || ppid == 57 ? 0 : size, p->config.user);
}

static int receive(struct socket *socket, union sctp_sockstore address, void *data,
                   size_t size, struct sctp_rcvinfo info, int flags, void *user)
{
    litewebrtc_p2p_peer *p = user;
    (void)socket; (void)address;
    if (!data) {
        p->associated = -1;
        return 1;
    }
    if (flags & MSG_NOTIFICATION) {
        uint16_t type = 0;
        if (size >= sizeof(type)) memcpy(&type, data, sizeof(type));
        if (type == SCTP_STREAM_RESET_EVENT && size >= sizeof(struct sctp_stream_reset_event)) {
            const struct sctp_stream_reset_event *r = data;
            if (r->strreset_length == size && !(r->strreset_flags & (SCTP_STREAM_RESET_DENIED | SCTP_STREAM_RESET_FAILED))) {
                size_t count = (size - sizeof(*r)) / sizeof(uint16_t);
                for (unsigned i = 0; i < LITEWEBRTC_P2P_MAX_CHANNELS; ++i) {
                    data_channel *c = &p->channels[i];
                    if (c->state != 3 && c->state != 5) continue;
                    size_t j = 0;
                    while (j < count && r->strreset_stream_list[j] != c->id) ++j;
                    if (count && j == count) continue;
                    c->reset_flags |= r->strreset_flags & (SCTP_STREAM_RESET_INCOMING_SSN | SCTP_STREAM_RESET_OUTGOING_SSN);
                    c->state = 5;
                }
            } else if (r->strreset_flags & (SCTP_STREAM_RESET_DENIED | SCTP_STREAM_RESET_FAILED)) {
                p->associated = -1;
            }
        }
        if (type == SCTP_PARTIAL_DELIVERY_EVENT && size >= sizeof(struct sctp_pdapi_event) &&
            ((const struct sctp_pdapi_event *)data)->pdapi_indication == SCTP_PARTIAL_DELIVERY_ABORTED) {
            free(p->partial); p->partial = NULL; p->partial_length = 0; p->discard_partial = 0;
        }
        if (size >= sizeof(struct sctp_assoc_change)) {
            const struct sctp_assoc_change *change = data;
            if (change->sac_type == SCTP_ASSOC_CHANGE) {
                if (change->sac_state == SCTP_COMM_UP) {
                    p->associated = 1;
                    p->outgoing_streams = change->sac_outbound_streams;
                } else if (change->sac_state == SCTP_COMM_LOST ||
                           change->sac_state == SCTP_CANT_STR_ASSOC ||
                           change->sac_state == SCTP_SHUTDOWN_COMP) {
                    p->associated = -1;
                }
            }
        }
        free(data);
        return 1;
    }
    uint32_t ppid = ntohl(info.rcv_ppid);
    if (p->partial && (p->partial_stream != info.rcv_sid || p->partial_ppid != ppid))
        p->discard_partial = 1;
    if (size > p->config.max_message_size - p->partial_length)
        p->discard_partial = 1;
    if (!p->discard_partial && p->partial_length == 0 && (flags & MSG_EOR)) {
        deliver(p, info.rcv_sid, ppid, data, size);
    } else {
        if (!p->partial && !p->discard_partial) {
            p->partial = malloc(p->config.max_message_size);
            p->partial_stream = info.rcv_sid;
            p->partial_ppid = ppid;
            if (!p->partial)
                p->discard_partial = 1;
        }
        if (!p->discard_partial) {
            memcpy(p->partial + p->partial_length, data, size);
            p->partial_length += size;
        }
        if (flags & MSG_EOR) {
            if (!p->discard_partial)
                deliver(p, p->partial_stream, p->partial_ppid, p->partial, p->partial_length);
            free(p->partial);
            p->partial = NULL;
            p->partial_length = 0;
            p->discard_partial = 0;
        }
    }
    free(data);
    return 1;
}

int litewebrtc_sctp_start(litewebrtc_p2p_peer *p)
{
    usrsctp_register_address(p);
    p->registered = 1;
    p->sctp = usrsctp_socket(AF_CONN, SOCK_STREAM, IPPROTO_SCTP, receive, NULL, 0, p);
    if (!p->sctp)
        return LITEWEBRTC_P2P_SYSTEM;
    int on = 1, send_space = (int)p->config.sctp_send_buffer, recv_space = (int)p->config.sctp_recv_buffer;
    struct linger linger = {1, 0};
    struct sctp_initmsg init = {16, 16, 4, 1000};
    struct sctp_event event = {SCTP_ALL_ASSOC, SCTP_ASSOC_CHANGE, 1};
    struct sctp_event reset_event = {SCTP_ALL_ASSOC, SCTP_STREAM_RESET_EVENT, 1};
    struct sctp_event partial_event = {SCTP_ALL_ASSOC, SCTP_PARTIAL_DELIVERY_EVENT, 1};
    struct sctp_assoc_value reset = {SCTP_ALL_ASSOC, SCTP_ENABLE_RESET_STREAM_REQ};
    int interleave = 0;
    struct sctp_paddrparams path = {0};
    path.spp_flags = SPP_PMTUD_DISABLE | SPP_HB_ENABLE;
    path.spp_pathmtu = p->config.mtu - 100;
    if (usrsctp_set_non_blocking(p->sctp, 1) ||
        usrsctp_setsockopt(p->sctp, SOL_SOCKET, SO_LINGER, &linger, sizeof(linger)) ||
        usrsctp_setsockopt(p->sctp, SOL_SOCKET, SO_SNDBUF, &send_space, sizeof(send_space)) ||
        usrsctp_setsockopt(p->sctp, SOL_SOCKET, SO_RCVBUF, &recv_space, sizeof(recv_space)) ||
        usrsctp_setsockopt(p->sctp, IPPROTO_SCTP, SCTP_INITMSG, &init, sizeof(init)) ||
        usrsctp_setsockopt(p->sctp, IPPROTO_SCTP, SCTP_NODELAY, &on, sizeof(on)) ||
        usrsctp_setsockopt(p->sctp, IPPROTO_SCTP, SCTP_FRAGMENT_INTERLEAVE, &interleave, sizeof(interleave)) ||
        usrsctp_setsockopt(p->sctp, IPPROTO_SCTP, SCTP_EVENT, &event, sizeof(event)) ||
        usrsctp_setsockopt(p->sctp, IPPROTO_SCTP, SCTP_ENABLE_STREAM_RESET, &reset, sizeof(reset)) ||
        usrsctp_setsockopt(p->sctp, IPPROTO_SCTP, SCTP_EVENT, &reset_event, sizeof(reset_event)) ||
        usrsctp_setsockopt(p->sctp, IPPROTO_SCTP, SCTP_EVENT, &partial_event, sizeof(partial_event)) ||
        usrsctp_setsockopt(p->sctp, IPPROTO_SCTP, SCTP_PEER_ADDR_PARAMS, &path, sizeof(path)))
        return LITEWEBRTC_P2P_SYSTEM;
    socklen_t len = sizeof(send_space);
    if (usrsctp_getsockopt(p->sctp, SOL_SOCKET, SO_SNDBUF, &send_space, &len) ||
        usrsctp_getsockopt(p->sctp, SOL_SOCKET, SO_RCVBUF, &recv_space, &len)) return LITEWEBRTC_P2P_SYSTEM;
    p->send_buffer = (uint32_t)send_space;
    p->receive_buffer = (uint32_t)recv_space;
    struct sockaddr_conn local = {0}, remote = {0};
    local.sconn_family = remote.sconn_family = AF_CONN;
    local.sconn_port = htons(5000);
    remote.sconn_port = htons(p->remote_sctp_port);
    local.sconn_addr = remote.sconn_addr = p;
    if (usrsctp_bind(p->sctp, (struct sockaddr *)&local, sizeof(local)))
        return LITEWEBRTC_P2P_SYSTEM;
    if (usrsctp_connect(p->sctp, (struct sockaddr *)&remote, sizeof(remote)) && errno != EINPROGRESS)
        return LITEWEBRTC_P2P_SYSTEM;
    return 0;
}

void litewebrtc_sctp_stop(litewebrtc_p2p_peer *p)
{
    p->associated = -1;
    if (p->sctp) {
        usrsctp_close(p->sctp);
        p->sctp = NULL;
    }
    if (p->registered) {
        usrsctp_deregister_address(p);
        p->registered = 0;
    }
    free(p->partial);
    p->partial = NULL;
    p->partial_length = p->out_count = 0;
    while (p->send_head) {
        litewebrtc_p2p_send_item *next = p->send_head->next;
        free(p->send_head); p->send_head = next;
    }
    p->send_tail = NULL; p->buffered = 0;
    for (unsigned i = 0; i < LITEWEBRTC_P2P_MAX_CHANNELS; ++i)
        if (p->channels[i].state) closed(p, &p->channels[i]);
}

void litewebrtc_sctp_input(litewebrtc_p2p_peer *p, const uint8_t *data, size_t size)
{
    if (p->sctp)
        usrsctp_conninput(p, data, size, 0);
}

static int send_data(litewebrtc_p2p_peer *p, uint16_t id, uint32_t ppid,
                     const litewebrtc_p2p_channel_config *options, const void *data, size_t size)
{
    struct sctp_sendv_spa spa = {0};
    spa.sendv_flags = SCTP_SEND_SNDINFO_VALID;
    spa.sendv_sndinfo.snd_sid = id;
    spa.sendv_sndinfo.snd_ppid = htonl(ppid);
    if (options && !options->ordered)
        spa.sendv_sndinfo.snd_flags = SCTP_UNORDERED;
    if (options && (options->max_lifetime_ms >= 0 || options->max_retransmits >= 0)) {
        spa.sendv_flags |= SCTP_SEND_PRINFO_VALID;
        spa.sendv_prinfo.pr_policy = options->max_lifetime_ms >= 0 ? SCTP_PR_SCTP_TTL : SCTP_PR_SCTP_RTX;
        spa.sendv_prinfo.pr_value = options->max_lifetime_ms >= 0 ?
            (uint32_t)options->max_lifetime_ms : (uint32_t)options->max_retransmits;
    }
    ssize_t n = usrsctp_sendv(p->sctp, data, size, NULL, 0, &spa, sizeof(spa), SCTP_SENDV_SPA, 0);
    if (n == (ssize_t)size)
        return 0;
    return n < 0 && (errno == EWOULDBLOCK || errno == EAGAIN || errno == ENOBUFS) ?
        LITEWEBRTC_P2P_AGAIN : LITEWEBRTC_P2P_SYSTEM;
}

static int reset_stream(litewebrtc_p2p_peer *p, data_channel *c)
{
    union { struct sctp_reset_streams req; unsigned char bytes[sizeof(struct sctp_reset_streams) + 2]; } storage = {0};
    struct sctp_reset_streams *req = &storage.req;
    req->srs_flags = SCTP_STREAM_RESET_OUTGOING;
    req->srs_number_streams = 1;
    memcpy(storage.bytes + offsetof(struct sctp_reset_streams, srs_stream_list), &c->id, sizeof(c->id));
    if (usrsctp_setsockopt(p->sctp, IPPROTO_SCTP, SCTP_RESET_STREAMS, req, sizeof(storage.bytes))) {
        if (errno == EALREADY || errno == EAGAIN || errno == EBUSY) return LITEWEBRTC_P2P_AGAIN;
        return LITEWEBRTC_P2P_SYSTEM;
    }
    c->reset_flags |= 4;
    return 0;
}

int litewebrtc_sctp_step(litewebrtc_p2p_peer *p)
{
    if (!p->negotiated_data)
        return 0;
    if (p->associated < 0)
        return LITEWEBRTC_P2P_SYSTEM;
    if (p->associated && p->state == LITEWEBRTC_P2P_CONNECTING)
        litewebrtc_p2p_state_change(p, LITEWEBRTC_P2P_CONNECTED, 0);
    if (p->associated) {
        for (unsigned i = 0; i < LITEWEBRTC_P2P_MAX_CHANNELS; ++i) {
            data_channel *channel = &p->channels[i];
            uint8_t message[12 + MAX_LABEL] = {0};
            size_t size;
            if (channel->state == 5) {
                if ((channel->reset_flags & 3) == 3) closed(p, channel);
                else if (!(channel->reset_flags & 4)) {
                    litewebrtc_p2p_send_item *queued = p->send_head;
                    while (queued && queued->id != channel->id) queued = queued->next;
                    if (queued) continue;
                    int rc = reset_stream(p, channel);
                    if (rc && rc != LITEWEBRTC_P2P_AGAIN) return rc;
                }
                continue;
            }
            if (channel->state == 1) {
                message[0] = 3;
                message[1] = channel->options.ordered ? 0 : 0x80;
                if (channel->options.max_retransmits >= 0) {
                    message[1] |= 1;
                    write32(message + 4, (uint32_t)channel->options.max_retransmits);
                } else if (channel->options.max_lifetime_ms >= 0) {
                    message[1] |= 2;
                    write32(message + 4, (uint32_t)channel->options.max_lifetime_ms);
                }
                size_t label_length = strlen(channel->label);
                write16(message + 8, (uint16_t)label_length);
                memcpy(message + 12, channel->label, label_length);
                size = 12 + label_length;
            } else if (channel->state == 4) {
                message[0] = 2;
                size = 1;
            } else {
                continue;
            }
            int rc = send_data(p, channel->id, 50, NULL, message, size);
            if (rc == LITEWEBRTC_P2P_AGAIN)
                break;
            if (rc)
                return rc;
            if (channel->state == 4)
                opened(p, channel);
            else
                channel->state = 2;
        }
    }
    for (unsigned i = 0; i < 16 && p->send_head; ++i) {
        litewebrtc_p2p_send_item *m = p->send_head;
        data_channel *c = find_channel(p, m->id);
        if (c && (c->state == 3 || (c->state == 5 && !(c->reset_flags & 4)))) {
            uint32_t ppid = m->text ? (m->size ? 51 : 56) : (m->size ? 53 : 57);
            int rc = send_data(p, m->id, ppid, &c->options, m->data, m->size ? m->size : 1);
            if (rc == LITEWEBRTC_P2P_AGAIN) { DIAG(p, ++p->diagnostics.send_backpressure); break; }
            if (rc) return rc;
        }
        p->send_head = m->next;
        if (!p->send_head) p->send_tail = NULL;
        p->buffered -= (uint32_t)(sizeof(*m) + (m->size ? m->size : 1));
        free(m);
    }
    int low = p->was_above_low && p->buffered <= p->config.buffered_low_threshold;
    int writable = p->blocked_charge && p->blocked_charge <= p->send_buffer - p->buffered;
    if (low) p->was_above_low = 0;
    if (writable) p->blocked_charge = 0;
    if (low || writable) {
        if (p->config.on_writable) p->config.on_writable(p, p->config.user);
    }
    for (unsigned i = 0; i < SCTP_QUEUE && p->out_count; ++i) {
        datagram *packet = &p->outgoing[p->out_index];
        int rc = litewebrtc_tls_write(p, packet->bytes, packet->length);
        if (rc == LITEWEBRTC_P2P_AGAIN)
            break;
        if (rc)
            return rc;
        p->out_index = (p->out_index + 1) % p->config.outgoing_queue_packets;
        p->out_count--;
    }
    return 0;
}

int litewebrtc_p2p_channel_open(litewebrtc_p2p_peer *p, const char *label, const litewebrtc_p2p_channel_config *config, uint16_t *out)
{
    if (p && litewebrtc_admission_busy(p)) return LITEWEBRTC_P2P_STATE;
    if (!p || !label || !config || !out || strnlen(label, MAX_LABEL + 1) > MAX_LABEL ||
        config->max_retransmits < -1 || config->max_retransmits > 65535 ||
        config->max_lifetime_ms < -1 ||
        (config->max_retransmits >= 0 && config->max_lifetime_ms >= 0))
        return LITEWEBRTC_P2P_INVALID;
    if (p->state != LITEWEBRTC_P2P_CONNECTED || !p->sctp || p->associated != 1)
        return LITEWEBRTC_P2P_STATE;
    data_channel *channel = free_channel(p);
    if (!channel)
        return LITEWEBRTC_P2P_AGAIN;
    unsigned id = p->client ? 0 : 1;
    while (id < p->outgoing_streams && find_channel(p, (uint16_t)id))
        id += 2;
    if (id >= p->outgoing_streams)
        return LITEWEBRTC_P2P_AGAIN;
    channel->id = (uint16_t)id;
    channel->state = 1;
    channel->options = *config;
    strcpy(channel->label, label);
    *out = channel->id;
    return 0;
}

int litewebrtc_p2p_channel_send(litewebrtc_p2p_peer *p, uint16_t id, int text, const void *data, size_t size)
{
    if (p && litewebrtc_admission_busy(p)) return LITEWEBRTC_P2P_STATE;
    if (!p || (!data && size) || (text != 0 && text != 1))
        return LITEWEBRTC_P2P_INVALID;
    data_channel *channel = find_channel(p, id);
    if (p->state != LITEWEBRTC_P2P_CONNECTED || p->associated != 1 || !channel || channel->state != 3)
        return LITEWEBRTC_P2P_STATE;
    litewebrtc_p2p_data_info info;
    litewebrtc_p2p_get_data_info(p, &info);
    if (size > info.max_send_message_size) return LITEWEBRTC_P2P_TOO_LARGE;
    size_t charge = sizeof(litewebrtc_p2p_send_item) + (size ? size : 1);
    if (charge > p->send_buffer - p->buffered) {
        if (charge > p->blocked_charge) p->blocked_charge = (uint32_t)charge;
        return LITEWEBRTC_P2P_AGAIN;
    }
    litewebrtc_p2p_send_item *m = malloc(charge);
    if (!m) return LITEWEBRTC_P2P_NOMEM;
    m->next = NULL; m->size = size; m->id = id; m->text = text;
    if (size) memcpy(m->data, data, size); else m->data[0] = 0;
    if (p->send_tail) p->send_tail->next = m; else p->send_head = m;
    p->send_tail = m;
    p->buffered += (uint32_t)charge;
    if (p->buffered > p->config.buffered_low_threshold) p->was_above_low = 1;
    return 0;
}

int litewebrtc_p2p_get_data_info(litewebrtc_p2p_peer *p, litewebrtc_p2p_data_info *out)
{
    if (!p || !out) return LITEWEBRTC_P2P_INVALID;
    if (!p->sctp || p->associated <= 0) return LITEWEBRTC_P2P_STATE;
    uint32_t cap = p->send_buffer - (uint32_t)sizeof(litewebrtc_p2p_send_item);
    if (p->remote_message_size && p->remote_message_size < cap) cap = p->remote_message_size;
    *out = (litewebrtc_p2p_data_info){cap,p->config.max_message_size,p->send_buffer,p->receive_buffer,p->buffered,p->config.buffered_low_threshold};
    return 0;
}

int litewebrtc_p2p_set_buffered_low_threshold(litewebrtc_p2p_peer *p, uint32_t value)
{
    if (p && litewebrtc_admission_busy(p)) return LITEWEBRTC_P2P_STATE;
    if (!p || value >= p->config.sctp_send_buffer) return LITEWEBRTC_P2P_INVALID;
    if (!p->config.data_channels) return LITEWEBRTC_P2P_DISABLED;
    p->config.buffered_low_threshold = value;
    if (p->buffered > value) p->was_above_low = 1;
    return 0;
}

int litewebrtc_p2p_channel_close(litewebrtc_p2p_peer *p, uint16_t id)
{
    if (p && litewebrtc_admission_busy(p)) return LITEWEBRTC_P2P_STATE;
    if (!p) return LITEWEBRTC_P2P_INVALID;
    data_channel *c = find_channel(p, id);
    if (p->state != LITEWEBRTC_P2P_CONNECTED || !c || c->state != 3) return LITEWEBRTC_P2P_STATE;
    c->state = 5;
    return 0;
}

#else
int litewebrtc_sctp_init(void) { return 0; }
int litewebrtc_sctp_finish(void) { return 0; }
void litewebrtc_sctp_timers(uint32_t elapsed) { (void)elapsed; }
int litewebrtc_sctp_start(litewebrtc_p2p_peer *p) { (void)p; return LITEWEBRTC_P2P_DISABLED; }
void litewebrtc_sctp_stop(litewebrtc_p2p_peer *p) { (void)p; }
int litewebrtc_sctp_step(litewebrtc_p2p_peer *p) { (void)p; return 0; }
void litewebrtc_sctp_input(litewebrtc_p2p_peer *p, const uint8_t *data, size_t size) { (void)p; (void)data; (void)size; }
int litewebrtc_p2p_channel_open(litewebrtc_p2p_peer *p, const char *label, const litewebrtc_p2p_channel_config *c, uint16_t *id)
{ (void)p; (void)label; (void)c; (void)id; return LITEWEBRTC_P2P_DISABLED; }
int litewebrtc_p2p_channel_send(litewebrtc_p2p_peer *p, uint16_t id, int text, const void *data, size_t size)
{ (void)p; (void)id; (void)text; (void)data; (void)size; return LITEWEBRTC_P2P_DISABLED; }
int litewebrtc_p2p_channel_close(litewebrtc_p2p_peer *p,uint16_t id) { (void)p; (void)id; return LITEWEBRTC_P2P_DISABLED; }
int litewebrtc_p2p_get_data_info(litewebrtc_p2p_peer *p,litewebrtc_p2p_data_info *out) { (void)p; (void)out; return LITEWEBRTC_P2P_DISABLED; }
int litewebrtc_p2p_set_buffered_low_threshold(litewebrtc_p2p_peer *p,uint32_t v) { (void)p; (void)v; return LITEWEBRTC_P2P_DISABLED; }
#endif
