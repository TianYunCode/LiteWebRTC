#include "internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { APPLICATION = 1, VIDEO, AUDIO };
static const char *const codec_map[] = {
    [EP2P_H264] = "H264/90000", [EP2P_H265] = "H265/90000",
    [EP2P_OPUS] = "opus/48000/2", [EP2P_PCMA] = "PCMA/8000", [EP2P_PCMU] = "PCMU/8000",
};

typedef struct {
    char fingerprint[96], setup[16], ufrag[257], pwd[257];
    char mid[4][32], bundle[128];
    char ice[JUICE_MAX_SDP_STRING_LEN];
    size_t ice_size;
    unsigned media_count, order[3], current;
    unsigned sctp_port, message_size;
    uint8_t payload[4], payload_found[4], rtcp_mux[4];
    uint8_t listed[128];
} description;

static int append(char *out, size_t size, size_t *used, const char *format, ...)
{
    if (*used >= size)
        return EP2P_INVALID;
    va_list args;
    va_start(args, format);
    int count = vsnprintf(out + *used, size - *used, format, args);
    va_end(args);
    if (count < 0 || (size_t)count >= size - *used)
        return EP2P_INVALID;
    *used += (size_t)count;
    return 0;
}

static int save(char *dest, size_t size, const char *source)
{
    size_t length = strlen(source);
    if (!length || length >= size || (dest[0] && strcmp(dest, source)))
        return EP2P_PROTOCOL;
    memcpy(dest, source, length + 1);
    return 0;
}

static int number(const char *text, unsigned *result)
{
    if (!*text)
        return EP2P_PROTOCOL;
    uint64_t value = 0;
    while (*text) {
        if (*text < '0' || *text > '9' || value > UINT32_MAX / 10)
            return EP2P_PROTOCOL;
        value = value * 10 + (unsigned)(*text++ - '0');
        if (value > UINT32_MAX)
            return EP2P_PROTOCOL;
    }
    *result = (unsigned)value;
    return 0;
}

static int parse_media(description *desc, const char *line)
{
    char kind[16], port_text[8], transport[24];
    int offset = 0;
    unsigned port;
    if (sscanf(line, "m=%15s %7s %23s %n", kind, port_text, transport, &offset) != 3 ||
        !offset || number(port_text, &port) || !port || port > 65535)
        return EP2P_PROTOCOL;
    unsigned type;
    if (!strcmp(kind, "application") && !strcmp(transport, "UDP/DTLS/SCTP") &&
        !strcmp(line + offset, "webrtc-datachannel")) {
        type = APPLICATION;
    } else if (!strcmp(transport, "UDP/TLS/RTP/SAVPF") &&
               (!strcmp(kind, "video") || !strcmp(kind, "audio"))) {
        type = !strcmp(kind, "video") ? VIDEO : AUDIO;
        memset(desc->listed, 0, sizeof(desc->listed));
        for (const char *item = line + offset; *item;) {
            size_t width = strcspn(item, " ");
            if (!width || width > 3) return EP2P_PROTOCOL;
            char token[4] = {0};
            memcpy(token, item, width);
            unsigned pt;
            if (number(token, &pt) || pt >= 128) return EP2P_PROTOCOL;
            desc->listed[pt] = 1;
            item += width;
            while (*item == ' ') ++item;
        }
    } else {
        return EP2P_PROTOCOL;
    }
    for (unsigned i = 0; i < desc->media_count; ++i)
        if (desc->order[i] == type) return EP2P_PROTOCOL;
    desc->order[desc->media_count++] = desc->current = type;
    return 0;
}

static int parse(const char *sdp, const ep2p_config *config, description *desc)
{
    memset(desc, 0, sizeof(*desc));
    desc->message_size = 65536;
    if (strnlen(sdp, EP2P_MAX_SDP) >= EP2P_MAX_SDP || strncmp(sdp, "v=0", 3))
        return EP2P_PROTOCOL;
    char line[512];
    const char *cursor = sdp;
    while (*cursor) {
        size_t length = strcspn(cursor, "\r\n");
        if (!length || length >= sizeof(line))
            return EP2P_PROTOCOL;
        memcpy(line, cursor, length);
        line[length] = 0;
        cursor += length;
        if (*cursor == '\r') ++cursor;
        if (*cursor == '\n') ++cursor;
        int rc = 0;
        if (!strncmp(line, "m=", 2)) {
            rc = parse_media(desc, line);
        } else if (!strncmp(line, "a=group:BUNDLE ", 15)) {
            rc = save(desc->bundle, sizeof(desc->bundle), line + 15);
        } else if (!strncmp(line, "a=mid:", 6)) {
            if (!desc->current) return EP2P_PROTOCOL;
            const char *mid = line + 6;
            for (const char *p = mid; *p; ++p)
                if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                      (*p >= '0' && *p <= '9') || *p == '_' || *p == '-')) return EP2P_PROTOCOL;
            rc = save(desc->mid[desc->current], sizeof(desc->mid[0]), mid);
        } else if (!strncmp(line, "a=fingerprint:sha-256 ", 22)) {
            rc = save(desc->fingerprint, sizeof(desc->fingerprint), line + 22);
        } else if (!strncmp(line, "a=setup:", 8)) {
            rc = save(desc->setup, sizeof(desc->setup), line + 8);
        } else if (!strncmp(line, "a=ice-ufrag:", 12)) {
            rc = save(desc->ufrag, sizeof(desc->ufrag), line + 12);
        } else if (!strncmp(line, "a=ice-pwd:", 10)) {
            rc = save(desc->pwd, sizeof(desc->pwd), line + 10);
        } else if (!strncmp(line, "a=candidate:", 12) || !strcmp(line, "a=end-of-candidates")) {
            rc = append(desc->ice, sizeof(desc->ice), &desc->ice_size, "%s\r\n", line);
        } else if (!strncmp(line, "a=sctp-port:", 12)) {
            if (desc->current != APPLICATION) return EP2P_PROTOCOL;
            rc = number(line + 12, &desc->sctp_port);
        } else if (!strncmp(line, "a=max-message-size:", 19)) {
            if (desc->current != APPLICATION) return EP2P_PROTOCOL;
            rc = number(line + 19, &desc->message_size);
        } else if (!strcmp(line, "a=rtcp-mux") && desc->current >= VIDEO) {
            desc->rtcp_mux[desc->current] = 1;
        } else if (!strncmp(line, "a=rtpmap:", 9) && desc->current >= VIDEO) {
            unsigned pt = 0; char codec[32], extra;
            unsigned track = desc->current;
            ep2p_codec selected = track == VIDEO ? config->video_codec : config->audio_codec;
            if (sscanf(line + 9, "%u %31s %c", &pt, codec, &extra) == 2 &&
                pt < 128 && desc->listed[pt] && (pt < 64 || pt >= 96) &&
                !strcasecmp(codec, codec_map[selected]) && !desc->payload_found[track]) {
                desc->payload[track] = (uint8_t)pt;
                desc->payload_found[track] = 1;
            }
        }
        if (rc)
            return EP2P_PROTOCOL;
    }
    if (!desc->media_count || !desc->fingerprint[0] || !desc->setup[0] ||
        !desc->ufrag[0] || !desc->pwd[0])
        return EP2P_PROTOCOL;
    char bundle[128] = {0};
    size_t used = 0;
    for (unsigned i = 0; i < desc->media_count; ++i) {
        unsigned track = desc->order[i];
        if (!desc->mid[track][0] ||
            (track == APPLICATION && (!desc->sctp_port || desc->sctp_port > 65535)) ||
            (track >= VIDEO && (!desc->rtcp_mux[track] || !desc->payload_found[track])))
            return EP2P_PROTOCOL;
        for (unsigned j = 0; j < i; ++j)
            if (!strcmp(desc->mid[track], desc->mid[desc->order[j]])) return EP2P_PROTOCOL;
        if (append(bundle, sizeof(bundle), &used, "%s%s", i ? " " : "", desc->mid[track]))
            return EP2P_PROTOCOL;
    }
    if ((desc->bundle[0] || desc->media_count > 1) && strcmp(bundle, desc->bundle))
        return EP2P_PROTOCOL;
    if (desc->mid[VIDEO][0] && desc->mid[AUDIO][0] && desc->payload[VIDEO] == desc->payload[AUDIO])
        return EP2P_PROTOCOL;
    return 0;
}

static unsigned local_payload(ep2p_codec codec)
{
    static const unsigned payloads[] = {96, 96, 111, 8, 0};
    return payloads[codec];
}

static int nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int ep2p_set_remote_description(ep2p_peer *p, ep2p_description_type type, const char *sdp)
{
    if (!p || !sdp || (type != EP2P_OFFER && type != EP2P_ANSWER))
        return EP2P_INVALID;
    if (p->context->busy || !p->ice || p->remote_set || p->state != EP2P_NEW ||
        (type == EP2P_OFFER && p->local_set) ||
        (type == EP2P_ANSWER && (!p->local_set || !p->offerer)))
        return EP2P_STATE;
    description desc;
    int rc = parse(sdp, &p->config, &desc);
    if (rc)
        return rc;
    int data = !!desc.mid[APPLICATION][0], video = !!desc.mid[VIDEO][0], audio = !!desc.mid[AUDIO][0];
    if ((data && !p->config.data_channels) || (video && !p->config.media) || (audio && !p->config.audio))
        return EP2P_DISABLED;
    if (strlen(desc.fingerprint) != 95)
        return EP2P_PROTOCOL;
    uint8_t fingerprint[32];
    for (unsigned i = 0; i < 32; ++i) {
        int high = nibble(desc.fingerprint[i * 3]), low = nibble(desc.fingerprint[i * 3 + 1]);
        if (high < 0 || low < 0 || (i < 31 && desc.fingerprint[i * 3 + 2] != ':'))
            return EP2P_PROTOCOL;
        fingerprint[i] = (uint8_t)(high * 16 + low);
    }
    int client;
    if (type == EP2P_OFFER) {
        if (!strcmp(desc.setup, "actpass") || !strcmp(desc.setup, "passive")) client = 1;
        else if (!strcmp(desc.setup, "active")) client = 0;
        else return EP2P_PROTOCOL;
    } else {
        if (!strcmp(desc.setup, "active")) client = 0;
        else if (!strcmp(desc.setup, "passive")) client = 1;
        else return EP2P_PROTOCOL;
        if (!!p->config.data_channels != data || !!p->config.media != video || !!p->config.audio != audio ||
            memcmp(p->media_order, desc.order, sizeof(desc.order)) ||
            (data && strcmp(desc.mid[APPLICATION], p->data_mid)) ||
            (video && (strcmp(desc.mid[VIDEO], p->video_mid) || desc.payload[VIDEO] != p->video_pt)) ||
            (audio && (strcmp(desc.mid[AUDIO], p->audio_mid) || desc.payload[AUDIO] != p->audio_pt)))
            return EP2P_PROTOCOL;
    }
    char ice[JUICE_MAX_SDP_STRING_LEN];
    size_t used = 0;
    if (append(ice, sizeof(ice), &used, "a=ice-ufrag:%s\r\na=ice-pwd:%s\r\n%s",
               desc.ufrag, desc.pwd, desc.ice))
        return EP2P_PROTOCOL;
    if (juice_set_remote_description(p->ice, ice))
        return EP2P_PROTOCOL;
    p->negotiated_data = data;
    p->negotiated_media = video;
    p->negotiated_audio = audio;
    p->media_count = desc.media_count;
    memcpy(p->media_order, desc.order, sizeof(desc.order));
    p->remote_sctp_port = (uint16_t)desc.sctp_port;
    p->remote_message_size = desc.message_size;
    p->video_pt = desc.payload[VIDEO];
    p->audio_pt = desc.payload[AUDIO];
    strcpy(p->data_mid, desc.mid[APPLICATION]);
    strcpy(p->video_mid, desc.mid[VIDEO]);
    strcpy(p->audio_mid, desc.mid[AUDIO]);
    memcpy(p->remote_fingerprint, fingerprint, sizeof(fingerprint));
    p->client = client;
    p->remote_set = 1;
    p->started = ep2p_now();
    return 0;
}

int ep2p_get_local_description(ep2p_peer *p, ep2p_description_type type, char *out, size_t size)
{
    if (!p || !out || !size || (type != EP2P_OFFER && type != EP2P_ANSWER))
        return EP2P_INVALID;
    if (p->context->busy || !p->ice || p->state != EP2P_NEW ||
        (type == EP2P_ANSWER && (!p->remote_set || p->offerer)) ||
        (type == EP2P_OFFER && p->remote_set) ||
        (p->local_set && p->offerer != (type == EP2P_OFFER)))
        return EP2P_STATE;
    char ice[JUICE_MAX_SDP_STRING_LEN], fingerprint[96];
    if (juice_get_local_description(p->ice, ice, sizeof(ice)))
        return EP2P_SYSTEM;
    for (unsigned i = 0; i < 32; ++i)
        snprintf(fingerprint + 3 * i, sizeof(fingerprint) - 3 * i,
                 i == 31 ? "%02X" : "%02X:", p->context->fingerprint[i]);
    int data = type == EP2P_OFFER ? p->config.data_channels : p->negotiated_data;
    int video = type == EP2P_OFFER ? p->config.media : p->negotiated_media;
    int audio = type == EP2P_OFFER ? p->config.audio : p->negotiated_audio;
    const char *data_mid = type == EP2P_OFFER ? "data" : p->data_mid;
    const char *video_mid = type == EP2P_OFFER ? "video" : p->video_mid;
    const char *audio_mid = type == EP2P_OFFER ? "audio" : p->audio_mid;
    const char *setup = type == EP2P_OFFER ? "actpass" : p->client ? "active" : "passive";
    size_t used = 0;
    unsigned order[3] = {0}, count = 0;
    const char *mids[4] = {NULL, data_mid, video_mid, audio_mid};
    if (type == EP2P_ANSWER) {
        memcpy(order, p->media_order, sizeof(order));
        count = p->media_count;
    } else {
        if (data) order[count++] = APPLICATION;
        if (video) order[count++] = VIDEO;
        if (audio) order[count++] = AUDIO;
    }
    char bundle[128] = {0};
    size_t bundle_size = 0;
    for (unsigned i = 0; i < count; ++i)
        if (append(bundle, sizeof(bundle), &bundle_size, "%s%s", i ? " " : "", mids[order[i]]))
            return EP2P_INVALID;
    int rc = append(out, size, &used,
        "v=0\r\no=- 1 1 IN IP4 0.0.0.0\r\ns=easy_p2p\r\nt=0 0\r\n"
        "a=group:BUNDLE %s\r\na=ice-options:trickle\r\n", bundle);
    for (unsigned i = 0; !rc && i < count; ++i) {
        unsigned track = order[i];
        if (track == VIDEO) {
            unsigned pt = type == EP2P_OFFER ? local_payload(p->config.video_codec) : p->video_pt;
            rc = append(out, size, &used,
                "m=video 9 UDP/TLS/RTP/SAVPF %u\r\nc=IN IP4 0.0.0.0\r\n"
                "a=mid:%s\r\na=sendrecv\r\na=rtcp-mux\r\na=rtpmap:%u %s\r\n",
                pt, video_mid, pt, codec_map[p->config.video_codec]);
            if (!rc && p->config.video_codec == EP2P_H264)
                rc = append(out, size, &used,
                    "a=fmtp:%u packetization-mode=1;profile-level-id=42e01f\r\n", pt);
        } else if (track == AUDIO) {
            unsigned pt = type == EP2P_OFFER ? local_payload(p->config.audio_codec) : p->audio_pt;
            const char *map = codec_map[p->config.audio_codec];
            rc = append(out, size, &used,
                "m=audio 9 UDP/TLS/RTP/SAVPF %u\r\nc=IN IP4 0.0.0.0\r\n"
                "a=mid:%s\r\na=sendrecv\r\na=rtcp-mux\r\na=rtpmap:%u %s\r\n",
                pt, audio_mid, pt, map);
        } else {
            rc = append(out, size, &used,
                "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\nc=IN IP4 0.0.0.0\r\n"
                "a=mid:%s\r\na=sctp-port:5000\r\na=max-message-size:%u\r\n",
                data_mid, p->config.max_message_size);
        }
        if (!rc)
            rc = append(out, size, &used, "a=setup:%s\r\na=fingerprint:sha-256 %s\r\n%s",
                         setup, fingerprint, ice);
    }
    if (rc) {
        out[0] = 0;
        return rc;
    }
    p->local_set = 1;
    p->offerer = type == EP2P_OFFER;
    if (p->offerer) {
        p->media_count = count;
        memcpy(p->media_order, order, sizeof(order));
        if (data) strcpy(p->data_mid, data_mid);
        if (video) strcpy(p->video_mid, video_mid);
        if (audio) strcpy(p->audio_mid, audio_mid);
        p->video_pt = local_payload(p->config.video_codec);
        p->audio_pt = local_payload(p->config.audio_codec);
    }
    return 0;
}
