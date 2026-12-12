#include "internal.h"
#include "litewebrtc_rtcp.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { APPLICATION = 1, VIDEO, AUDIO };
static const char *const direction_name[] = {"inactive", "sendonly", "recvonly", "sendrecv"};
static unsigned mirror(unsigned d) { return ((d & LITEWEBRTC_P2P_SEND) << 1) | ((d & LITEWEBRTC_P2P_RECEIVE) >> 1); }

typedef struct {
    char fingerprint[96], setup[16], ufrag[257], pwd[257];
    char bundle_ufrag[4][257], bundle_pwd[4][257];
    char mid[4][32], bundle[128];
    char ice[LITEWEBRTC_P2P_MAX_SDP];
    size_t ice_size;
    unsigned candidate_track[64], candidate_count;
    size_t candidate_offset[64];
    unsigned media_count, order[3], current;
    unsigned sctp_port, message_size;
    uint8_t payload[4], payload_found[4], rtcp_mux[4];
    uint8_t video_receive_pt, video_receive_found, direction[4], direction_set[4];
    uint8_t listed[4][128];
    uint8_t mapping[4][128], fmtp_bad[4][128], mapped[4][128], h264_mode1[4][128];
    litewebrtc_p2p_codec selected[4], video_receive_codec;
#if LITEWEBRTC_HAS_RTCP_TOOLS
    uint8_t feedback[4][128], feedback_wild[4], reduced[4];
#endif
} description;

static int append(char *out, size_t size, size_t *used, const char *format, ...)
{
    if (*used >= size)
        return LITEWEBRTC_P2P_INVALID;
    va_list args;
    va_start(args, format);
    int count = vsnprintf(out + *used, size - *used, format, args);
    va_end(args);
    if (count < 0 || (size_t)count >= size - *used)
        return LITEWEBRTC_P2P_INVALID;
    *used += (size_t)count;
    return 0;
}

static int save(char *dest, size_t size, const char *source)
{
    size_t length = strlen(source);
    if (!length || length >= size || (dest[0] && strcmp(dest, source)))
        return LITEWEBRTC_P2P_PROTOCOL;
    memcpy(dest, source, length + 1);
    return 0;
}

static int number(const char *text, unsigned *result)
{
    if (!*text)
        return LITEWEBRTC_P2P_PROTOCOL;
    uint64_t value = 0;
    while (*text) {
        if (*text < '0' || *text > '9' || value > UINT32_MAX / 10)
            return LITEWEBRTC_P2P_PROTOCOL;
        value = value * 10 + (unsigned)(*text++ - '0');
        if (value > UINT32_MAX)
            return LITEWEBRTC_P2P_PROTOCOL;
    }
    *result = (unsigned)value;
    return 0;
}

static void format_parameters(description *desc, unsigned track, unsigned pt, char *parameters)
{
    for (char *item = parameters; item && *item;) {
        char *next = strchr(item, ';');
        if (next) *next++ = 0;
        while (*item == ' ' || *item == '\t') ++item;
        size_t len = strlen(item);
        while (len && (item[len - 1] == ' ' || item[len - 1] == '\t')) item[--len] = 0;
        if (!strncmp(item, "packetization-mode=", 19)) {
            if (!strcmp(item + 19, "1")) desc->h264_mode1[track][pt] = 1;
            else desc->fmtp_bad[track][pt] |= 1;
        } else if (!strncmp(item, "profile-level-id=", 17)) {
            /* The built-in H264 SDP profile is constrained baseline, level 3.1. */
            if (strcasecmp(item + 17, "42e01f")) desc->fmtp_bad[track][pt] |= 1;
        } else if (!strncmp(item, "profile-id=", 11)) {
            if (strcmp(item + 11, "1")) desc->fmtp_bad[track][pt] |= 2;
        } else if (!strncmp(item, "sprop-max-don-diff=", 19)) {
            if (strcmp(item + 19, "0")) desc->fmtp_bad[track][pt] |= 2;
        }
        item = next;
    }
}

static int parse_media(description *desc, const char *line)
{
    char kind[16], port_text[8], transport[24];
    int offset = 0;
    unsigned port;
    if (sscanf(line, "m=%15s %7s %23s %n", kind, port_text, transport, &offset) != 3 ||
        !offset || number(port_text, &port) || !port || port > 65535)
        return LITEWEBRTC_P2P_PROTOCOL;
    unsigned type;
    if (!strcmp(kind, "application") && !strcmp(transport, "UDP/DTLS/SCTP") &&
        !strcmp(line + offset, "webrtc-datachannel")) {
        type = APPLICATION;
    } else if (!strcmp(transport, "UDP/TLS/RTP/SAVPF") &&
               (!strcmp(kind, "video") || !strcmp(kind, "audio"))) {
        type = !strcmp(kind, "video") ? VIDEO : AUDIO;
        memset(desc->listed[type], 0, sizeof(desc->listed[type]));
        for (const char *item = line + offset; *item;) {
            size_t width = strcspn(item, " ");
            if (!width || width > 3) return LITEWEBRTC_P2P_PROTOCOL;
            char token[4] = {0};
            memcpy(token, item, width);
            unsigned pt;
            if (number(token, &pt) || pt >= 128) return LITEWEBRTC_P2P_PROTOCOL;
            if (desc->listed[type][pt]) return LITEWEBRTC_P2P_PROTOCOL;
            desc->listed[type][pt] = 1;
            item += width;
            while (*item == ' ') ++item;
        }
    } else {
        return LITEWEBRTC_P2P_PROTOCOL;
    }
    for (unsigned i = 0; i < desc->media_count; ++i)
        if (desc->order[i] == type) return LITEWEBRTC_P2P_PROTOCOL;
    desc->order[desc->media_count++] = desc->current = type;
    return 0;
}

static int parse(const char *sdp, const litewebrtc_p2p_config *config, description *desc)
{
    memset(desc, 0, sizeof(*desc));
    desc->message_size = 65536;
    desc->direction[0] = LITEWEBRTC_P2P_SENDRECV;
    if (strnlen(sdp, LITEWEBRTC_P2P_MAX_SDP) >= LITEWEBRTC_P2P_MAX_SDP || strncmp(sdp, "v=0", 3))
        return LITEWEBRTC_P2P_PROTOCOL;
    char line[512];
    const char *cursor = sdp;
    while (*cursor) {
        size_t length = strcspn(cursor, "\r\n");
        if (!length || length >= sizeof(line))
            return LITEWEBRTC_P2P_PROTOCOL;
        memcpy(line, cursor, length);
        line[length] = 0;
        cursor += length;
        if (*cursor == '\r') ++cursor;
        if (*cursor == '\n') ++cursor;
        int rc = 0;
        if (!strncmp(line, "m=", 2)) {
            rc = parse_media(desc, line);
            if (!rc) desc->direction[desc->current] = desc->direction[0];
        } else if (!strncmp(line, "a=group:BUNDLE ", 15)) {
            rc = save(desc->bundle, sizeof(desc->bundle), line + 15);
        } else if (!strncmp(line, "a=mid:", 6)) {
            if (!desc->current) return LITEWEBRTC_P2P_PROTOCOL;
            const char *mid = line + 6;
            for (const char *p = mid; *p; ++p)
                if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                      (*p >= '0' && *p <= '9') || *p == '_' || *p == '-')) return LITEWEBRTC_P2P_PROTOCOL;
            rc = save(desc->mid[desc->current], sizeof(desc->mid[0]), mid);
        } else if (!strncmp(line, "a=fingerprint:sha-256 ", 22)) {
            rc = save(desc->fingerprint, sizeof(desc->fingerprint), line + 22);
        } else if (!strncmp(line, "a=setup:", 8)) {
            rc = save(desc->setup, sizeof(desc->setup), line + 8);
        } else if (!strncmp(line, "a=ice-ufrag:", 12)) {
            rc = save(desc->bundle_ufrag[desc->current], sizeof(desc->ufrag), line + 12);
        } else if (!strncmp(line, "a=ice-pwd:", 10)) {
            rc = save(desc->bundle_pwd[desc->current], sizeof(desc->pwd), line + 10);
        } else if (!strncmp(line, "a=candidate:", 12) || !strcmp(line, "a=end-of-candidates")) {
            if (desc->candidate_count >= 64) return LITEWEBRTC_P2P_PROTOCOL;
            desc->candidate_track[desc->candidate_count] = desc->current;
            desc->candidate_offset[desc->candidate_count++] = desc->ice_size;
            rc = append(desc->ice, sizeof(desc->ice), &desc->ice_size, "%s\r\n", line);
        } else if (!strncmp(line, "a=sctp-port:", 12)) {
            if (desc->current != APPLICATION) return LITEWEBRTC_P2P_PROTOCOL;
            rc = number(line + 12, &desc->sctp_port);
        } else if (!strncmp(line, "a=max-message-size:", 19)) {
            if (desc->current != APPLICATION) return LITEWEBRTC_P2P_PROTOCOL;
            rc = number(line + 19, &desc->message_size);
        } else if (!strcmp(line, "a=rtcp-mux") && desc->current >= VIDEO) {
            desc->rtcp_mux[desc->current] = 1;
#if LITEWEBRTC_HAS_RTCP_TOOLS
        } else if (!strcmp(line, "a=rtcp-rsize") && desc->current >= VIDEO) {
            desc->reduced[desc->current] = LITEWEBRTC_FEEDBACK_REDUCED_SIZE;
        } else if (!strncmp(line, "a=rtcp-fb:", 10) && desc->current >= VIDEO) {
            char pt_text[8], name[32], arg[32]={0}, extra; unsigned pt=0, flag=0;
            int fields=sscanf(line+10,"%7s %31s %31s %c",pt_text,name,arg,&extra);
            if(fields<2 || (strcmp(pt_text,"*") && (number(pt_text,&pt) || pt>127 || !desc->listed[desc->current][pt])))
                return LITEWEBRTC_P2P_PROTOCOL;
            if(!strcmp(name,"nack") && fields==2)flag=LITEWEBRTC_FEEDBACK_NACK;
            else if(!strcmp(name,"nack") && fields==3 && !strcmp(arg,"pli"))flag=LITEWEBRTC_FEEDBACK_PLI;
            if(!strcmp(pt_text,"*"))desc->feedback_wild[desc->current]|=(uint8_t)flag;
            else desc->feedback[desc->current][pt]|=(uint8_t)flag;
#endif
        } else if (!strncmp(line, "a=", 2)) {
            for (unsigned i = 0; i <= LITEWEBRTC_P2P_SENDRECV; ++i) {
                if (!strcmp(line + 2, direction_name[i])) {
                    unsigned t = desc->current;
                    if (desc->direction_set[t] && desc->direction[t] != i) return LITEWEBRTC_P2P_PROTOCOL;
                    desc->direction[t] = (uint8_t)i; desc->direction_set[t] = 1;
                }
            }
        }
        if (!strncmp(line, "a=rtpmap:", 9) && desc->current >= VIDEO) {
            unsigned pt = 0; char map[32], extra;
            unsigned track = desc->current;
            if (sscanf(line + 9, "%u %31s %c", &pt, map, &extra) != 2 || pt >= 128 ||
                !desc->listed[track][pt] || (pt >= 64 && pt < 96)) return LITEWEBRTC_P2P_PROTOCOL;
            if (desc->mapped[track][pt]++) return LITEWEBRTC_P2P_PROTOCOL;
            for (unsigned c = 0; c < LITEWEBRTC_P2P_CODEC_COUNT; ++c) {
                const char *known = litewebrtc_codec_rtpmap((litewebrtc_p2p_codec)c);
                if (known && litewebrtc_codec_video((litewebrtc_p2p_codec)c) == (track == VIDEO) && !strcasecmp(known, map)) {
                    if (desc->mapping[track][pt] && desc->mapping[track][pt] != c + 1)
                        return LITEWEBRTC_P2P_PROTOCOL;
                    desc->mapping[track][pt] = (uint8_t)(c + 1);
                }
            }
        }
        if (!strncmp(line, "a=fmtp:", 7) && desc->current >= VIDEO) {
            unsigned pt; int offset = 0;
            if (sscanf(line + 7, "%u %n", &pt, &offset) != 1 || pt >= 128 || !offset)
                return LITEWEBRTC_P2P_PROTOCOL;
            format_parameters(desc, desc->current, pt, line + 7 + offset);
        }
        if (rc)
            return LITEWEBRTC_P2P_PROTOCOL;
    }
    if (!desc->media_count || !desc->fingerprint[0] || !desc->setup[0])
        return LITEWEBRTC_P2P_PROTOCOL;
    /* Select only after reading the complete section: rtpmap order does not
     * override the application's local preference list. */
    for (unsigned track = VIDEO; track <= AUDIO; ++track) {
        if (!desc->mid[track][0]) continue;
        /* RFC 3551 static PCMU/PCMA mappings may omit a=rtpmap. */
        if (track == AUDIO) {
            if (desc->listed[track][0] && !desc->mapped[track][0] && litewebrtc_p2p_codec_supported(LITEWEBRTC_P2P_PCMU))
                desc->mapping[track][0] = LITEWEBRTC_P2P_PCMU + 1;
            if (desc->listed[track][8] && !desc->mapped[track][8] && litewebrtc_p2p_codec_supported(LITEWEBRTC_P2P_PCMA))
                desc->mapping[track][8] = LITEWEBRTC_P2P_PCMA + 1;
            if (desc->listed[track][9] && !desc->mapped[track][9] && litewebrtc_p2p_codec_supported(LITEWEBRTC_P2P_G722))
                desc->mapping[track][9] = LITEWEBRTC_P2P_G722 + 1;
        }
        for (unsigned rx = 0; rx < (track == VIDEO ? 2u : 1u); ++rx) {
            litewebrtc_p2p_codec list[LITEWEBRTC_P2P_CODEC_COUNT];
            unsigned count = litewebrtc_codec_preferences(config, track == AUDIO, rx, list);
            int found = 0;
            for (unsigned i = 0; i < count && !found; ++i) for (unsigned pt = 0; pt < 128; ++pt) {
                if (desc->mapping[track][pt] != (unsigned)list[i] + 1 ||
                    (list[i] == LITEWEBRTC_P2P_H264 && ((desc->fmtp_bad[track][pt] & 1) || !desc->h264_mode1[track][pt])) ||
                    (list[i] == LITEWEBRTC_P2P_H265 && (desc->fmtp_bad[track][pt] & 2))) continue;
                if (rx) {
                    desc->video_receive_found = 1; desc->video_receive_pt = (uint8_t)pt;
                    desc->video_receive_codec = list[i];
                } else {
                    desc->payload_found[track] = 1; desc->payload[track] = (uint8_t)pt;
                    desc->selected[track] = list[i];
                }
                found = 1; break;
            }
        }
    }
    unsigned primary = desc->order[0];
    for (unsigned i = 0; i < desc->media_count; ++i) {
        unsigned track = desc->order[i];
        unsigned local_direction = (track == VIDEO ? config->video_direction : config->audio_direction) & mirror(desc->direction[track]);
        if (!desc->mid[track][0] ||
            (track == APPLICATION && (!desc->sctp_port || desc->sctp_port > 65535)) ||
            (track >= VIDEO && !desc->rtcp_mux[track]) ||
            (track == AUDIO && !desc->payload_found[AUDIO]) ||
            (track == VIDEO && ((!desc->payload_found[VIDEO] && !desc->video_receive_found) ||
                ((local_direction & LITEWEBRTC_P2P_SEND) && !desc->payload_found[VIDEO]) ||
                ((local_direction & LITEWEBRTC_P2P_RECEIVE) && !desc->video_receive_found))))
            return LITEWEBRTC_P2P_PROTOCOL;
        for (unsigned j = 0; j < i; ++j)
            if (!strcmp(desc->mid[track], desc->mid[desc->order[j]])) return LITEWEBRTC_P2P_PROTOCOL;
    }
    if (desc->bundle[0]) {
        unsigned count = 0, seen = 0;
        for (const char *next = desc->bundle; *next;) {
            size_t len = strcspn(next, " ");
            unsigned t = 1;
            while (t <= 3 && (strlen(desc->mid[t]) != len || memcmp(next, desc->mid[t], len))) ++t;
            if (!len || t > 3 || (seen & (1u << t))) return LITEWEBRTC_P2P_PROTOCOL;
            if (!count++) primary = t;
            seen |= 1u << t;
            next += len;
            while (*next == ' ') ++next;
        }
        if (count != desc->media_count) return LITEWEBRTC_P2P_PROTOCOL;
    } else if (desc->media_count > 1) return LITEWEBRTC_P2P_PROTOCOL;
    const char *ufrag = desc->bundle_ufrag[primary][0] ? desc->bundle_ufrag[primary] : desc->bundle_ufrag[0];
    const char *pwd = desc->bundle_pwd[primary][0] ? desc->bundle_pwd[primary] : desc->bundle_pwd[0];
    if (!*ufrag || !*pwd) return LITEWEBRTC_P2P_PROTOCOL;
    strcpy(desc->ufrag, ufrag);
    strcpy(desc->pwd, pwd);
    /* Keep candidates of the BUNDLE tag, plus same-ICE trickled candidates.
       Duplicate lines across m-lines would otherwise consume the ICE limit. */
    size_t dest = 0;
    for (unsigned i = 0; i < desc->candidate_count; ++i) {
        unsigned t = desc->candidate_track[i];
        if (t && t != primary && ((desc->bundle_ufrag[t][0] && strcmp(desc->bundle_ufrag[t], ufrag)) ||
            (desc->bundle_pwd[t][0] && strcmp(desc->bundle_pwd[t], pwd)))) continue;
        size_t off = desc->candidate_offset[i];
        size_t len = (i + 1 < desc->candidate_count ? desc->candidate_offset[i + 1] : desc->ice_size) - off;
        int duplicate = 0;
        for (size_t at = 0; at < dest;) {
            const char *cr = memchr(desc->ice + at, '\r', dest - at);
            if (!cr) return LITEWEBRTC_P2P_PROTOCOL;
            size_t old = (size_t)(cr - (desc->ice + at)) + 2;
            if (old == len && !memcmp(desc->ice + at, desc->ice + off, len)) { duplicate = 1; break; }
            at += old;
        }
        if (!duplicate) { memmove(desc->ice + dest, desc->ice + off, len); dest += len; }
    }
    desc->ice[dest] = 0;
    if (desc->mid[VIDEO][0] && desc->mid[AUDIO][0] &&
        ((desc->payload_found[VIDEO] && desc->payload[VIDEO] == desc->payload[AUDIO]) ||
         (desc->video_receive_found && desc->video_receive_pt == desc->payload[AUDIO])))
        return LITEWEBRTC_P2P_PROTOCOL;
    return 0;
}

static unsigned local_payload(litewebrtc_p2p_codec codec)
{
    static const unsigned payloads[] = {96, 97, 111, 8, 0, 98, 9};
    return (unsigned)codec < LITEWEBRTC_P2P_CODEC_COUNT ? payloads[codec] : 0;
}

static int write_video_codec(char *out, size_t size, size_t *used, litewebrtc_p2p_codec codec, unsigned pt)
{
    int rc = append(out, size, used, "a=rtpmap:%u %s\r\n", pt, litewebrtc_codec_rtpmap(codec));
    if (rc) return rc;
#if LITEWEBRTC_HAS_H264
    if (codec == LITEWEBRTC_P2P_H264) return append(out, size, used, "a=fmtp:%u %s\r\n", pt,
        "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f");
#endif
#if LITEWEBRTC_HAS_H265
    if (codec == LITEWEBRTC_P2P_H265) return append(out, size, used, "a=fmtp:%u level-id=0;profile-id=1\r\n", pt);
#endif
    return 0;
}

static int nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int litewebrtc_p2p_set_remote_description(litewebrtc_p2p_peer *p, litewebrtc_p2p_description_type type, const char *sdp)
{
    if (!p || !sdp || (type != LITEWEBRTC_P2P_OFFER && type != LITEWEBRTC_P2P_ANSWER))
        return LITEWEBRTC_P2P_INVALID;
    if (p->context->busy || !p->ice || p->remote_set || p->state != LITEWEBRTC_P2P_NEW ||
        (type == LITEWEBRTC_P2P_OFFER && p->local_set) ||
        (type == LITEWEBRTC_P2P_ANSWER && (!p->local_set || !p->offerer)))
        return LITEWEBRTC_P2P_STATE;
    description desc;
    int rc = parse(sdp, &p->config, &desc);
    if (rc)
        return rc;
    int data = !!desc.mid[APPLICATION][0], video = !!desc.mid[VIDEO][0], audio = !!desc.mid[AUDIO][0];
    if ((data && !p->config.data_channels) || (video && !p->config.media) || (audio && !p->config.audio))
        return LITEWEBRTC_P2P_DISABLED;
    if (strlen(desc.fingerprint) != 95)
        return LITEWEBRTC_P2P_PROTOCOL;
    uint8_t fingerprint[32];
    for (unsigned i = 0; i < 32; ++i) {
        int high = nibble(desc.fingerprint[i * 3]), low = nibble(desc.fingerprint[i * 3 + 1]);
        if (high < 0 || low < 0 || (i < 31 && desc.fingerprint[i * 3 + 2] != ':'))
            return LITEWEBRTC_P2P_PROTOCOL;
        fingerprint[i] = (uint8_t)(high * 16 + low);
    }
    int client;
    unsigned video_direction = p->config.video_direction & mirror(desc.direction[VIDEO]);
    unsigned audio_direction = p->config.audio_direction & mirror(desc.direction[AUDIO]);
    if (type == LITEWEBRTC_P2P_OFFER) {
        if (!strcmp(desc.setup, "actpass") || !strcmp(desc.setup, "passive")) client = 1;
        else if (!strcmp(desc.setup, "active")) client = 0;
        else return LITEWEBRTC_P2P_PROTOCOL;
    } else {
        if (!strcmp(desc.setup, "active")) client = 0;
        else if (!strcmp(desc.setup, "passive")) client = 1;
        else return LITEWEBRTC_P2P_PROTOCOL;
        for (unsigned track = VIDEO; track <= AUDIO; ++track) for (unsigned pt = 0; pt < 128; ++pt) {
            unsigned c = desc.mapping[track][pt];
            if (c && (track == VIDEO ? p->offered_video[c - 1] : p->offered_audio[c - 1]) != pt + 1)
                return LITEWEBRTC_P2P_PROTOCOL;
            if (desc.listed[track][pt]) {
                int offered = 0;
                for (unsigned id = 0; id < LITEWEBRTC_P2P_CODEC_COUNT; ++id)
                    offered |= (track == VIDEO ? p->offered_video[id] : p->offered_audio[id]) == pt + 1;
                if (!offered) return LITEWEBRTC_P2P_PROTOCOL;
            }
        }
        if (!!p->config.data_channels != data || !!p->config.media != video || !!p->config.audio != audio ||
            memcmp(p->media_order, desc.order, sizeof(desc.order)) ||
            (data && strcmp(desc.mid[APPLICATION], p->data_mid)) ||
            (video && (strcmp(desc.mid[VIDEO], p->video_mid) || mirror(desc.direction[VIDEO]) != video_direction ||
                ((video_direction & LITEWEBRTC_P2P_SEND) && p->offered_video[desc.selected[VIDEO]] != desc.payload[VIDEO] + 1) ||
                ((video_direction & LITEWEBRTC_P2P_RECEIVE) && p->offered_video[desc.video_receive_codec] != desc.video_receive_pt + 1))) ||
            (audio && (strcmp(desc.mid[AUDIO], p->audio_mid) || mirror(desc.direction[AUDIO]) != audio_direction ||
                p->offered_audio[desc.selected[AUDIO]] != desc.payload[AUDIO] + 1)))
            return LITEWEBRTC_P2P_PROTOCOL;
    }
#if LITEWEBRTC_HAS_RTCP_TOOLS
    unsigned video_pt=desc.payload_found[VIDEO]?desc.payload[VIDEO]:desc.video_receive_pt;
    unsigned video_rx_pt=desc.video_receive_found?desc.video_receive_pt:video_pt;
    unsigned video_feedback=(desc.feedback[VIDEO][video_pt]|desc.feedback_wild[VIDEO]) &
                            (desc.feedback[VIDEO][video_rx_pt]|desc.feedback_wild[VIDEO]);
    video_feedback|=desc.reduced[VIDEO];
    unsigned audio_feedback=desc.feedback[AUDIO][desc.payload[AUDIO]]|desc.feedback_wild[AUDIO]|desc.reduced[AUDIO];
    if(type==LITEWEBRTC_P2P_ANSWER && ((video_feedback&~p->feedback_video) || (audio_feedback&~p->feedback_audio)))
        return LITEWEBRTC_P2P_PROTOCOL;
#endif
    char ice[JUICE_MAX_SDP_STRING_LEN];
    size_t used = 0;
    if (append(ice, sizeof(ice), &used, "a=ice-ufrag:%s\r\na=ice-pwd:%s\r\n%s",
               desc.ufrag, desc.pwd, desc.ice))
        return LITEWEBRTC_P2P_PROTOCOL;
    if (juice_set_remote_description(p->ice, ice))
        return LITEWEBRTC_P2P_PROTOCOL;
    p->negotiated_data = data;
    p->negotiated_media = video;
    p->negotiated_audio = audio;
    p->media_count = desc.media_count;
    strcpy(p->bundle, desc.bundle);
    memcpy(p->media_order, desc.order, sizeof(desc.order));
    p->remote_sctp_port = (uint16_t)desc.sctp_port;
    p->remote_message_size = desc.message_size;
    p->video_pt = desc.payload_found[VIDEO] ? desc.payload[VIDEO] : desc.video_receive_pt;
    p->video_receive_pt = desc.video_receive_found ? desc.video_receive_pt : p->video_pt;
    p->video_direction = (litewebrtc_p2p_direction)video_direction;
    p->audio_direction = (litewebrtc_p2p_direction)audio_direction;
    p->audio_pt = desc.payload[AUDIO];
#if LITEWEBRTC_HAS_RTCP_TOOLS
    p->negotiated_feedback_video=video_feedback&p->feedback_video;
    p->negotiated_feedback_audio=audio_feedback&p->feedback_audio;
#endif
    if (video) {
        p->video_codec = desc.payload_found[VIDEO] ? desc.selected[VIDEO] : desc.video_receive_codec;
        p->video_receive_codec = desc.video_receive_found ? desc.video_receive_codec : p->video_codec;
    }
    if (audio) p->audio_codec = desc.selected[AUDIO];
    strcpy(p->data_mid, desc.mid[APPLICATION]);
    strcpy(p->video_mid, desc.mid[VIDEO]);
    strcpy(p->audio_mid, desc.mid[AUDIO]);
    memcpy(p->remote_fingerprint, fingerprint, sizeof(fingerprint));
    p->client = client;
    p->remote_set = 1;
    p->started = litewebrtc_p2p_now();
    return 0;
}

int litewebrtc_p2p_get_local_description(litewebrtc_p2p_peer *p, litewebrtc_p2p_description_type type, char *out, size_t size)
{
    if (!p || !out || !size || (type != LITEWEBRTC_P2P_OFFER && type != LITEWEBRTC_P2P_ANSWER))
        return LITEWEBRTC_P2P_INVALID;
    int refresh_answer = type == LITEWEBRTC_P2P_ANSWER && p->local_set && !p->offerer &&
        (p->state == LITEWEBRTC_P2P_CONNECTING || p->state == LITEWEBRTC_P2P_CONNECTED);
    if (p->context->busy || !p->ice || (p->state != LITEWEBRTC_P2P_NEW && !refresh_answer) ||
        (type == LITEWEBRTC_P2P_ANSWER && (!p->remote_set || p->offerer)) ||
        (type == LITEWEBRTC_P2P_OFFER && p->remote_set) ||
        (p->local_set && p->offerer != (type == LITEWEBRTC_P2P_OFFER)))
        return LITEWEBRTC_P2P_STATE;
    char ice[JUICE_MAX_SDP_STRING_LEN], fingerprint[96];
    if (juice_get_local_description(p->ice, ice, sizeof(ice)))
        return LITEWEBRTC_P2P_SYSTEM;
    for (unsigned i = 0; i < 32; ++i)
        snprintf(fingerprint + 3 * i, sizeof(fingerprint) - 3 * i,
                 i == 31 ? "%02X" : "%02X:", p->context->fingerprint[i]);
    int data = type == LITEWEBRTC_P2P_OFFER ? p->config.data_channels : p->negotiated_data;
    int video = type == LITEWEBRTC_P2P_OFFER ? p->config.media : p->negotiated_media;
    int audio = type == LITEWEBRTC_P2P_OFFER ? p->config.audio : p->negotiated_audio;
    const char *data_mid = type == LITEWEBRTC_P2P_OFFER ? "data" : p->data_mid;
    const char *video_mid = type == LITEWEBRTC_P2P_OFFER ? "video" : p->video_mid;
    const char *audio_mid = type == LITEWEBRTC_P2P_OFFER ? "audio" : p->audio_mid;
    const char *setup = type == LITEWEBRTC_P2P_OFFER ? "actpass" : p->client ? "active" : "passive";
    size_t used = 0;
    litewebrtc_p2p_codec tx_codec = type == LITEWEBRTC_P2P_OFFER ? p->config.video_codec : p->video_codec;
    litewebrtc_p2p_codec rx_codec = type == LITEWEBRTC_P2P_OFFER ?
        (p->config.video_asymmetric ? p->config.video_receive_codec : tx_codec) : p->video_receive_codec;
    /* Legacy singleton offers retain PT=96 (and 97 for asymmetric receive). */
    unsigned vtx = type == LITEWEBRTC_P2P_OFFER ? 96 : p->video_pt;
    unsigned vrx = type == LITEWEBRTC_P2P_OFFER ? vtx + (rx_codec != tx_codec) : p->video_receive_pt;
    uint8_t video_offer[LITEWEBRTC_P2P_CODEC_COUNT] = {0}, audio_offer[LITEWEBRTC_P2P_CODEC_COUNT] = {0};
    unsigned vdir = type == LITEWEBRTC_P2P_OFFER ? p->config.video_direction : p->video_direction;
    unsigned adir = type == LITEWEBRTC_P2P_OFFER ? p->config.audio_direction : p->audio_direction;
    unsigned order[3] = {0}, count = 0;
    const char *mids[4] = {NULL, data_mid, video_mid, audio_mid};
    if (type == LITEWEBRTC_P2P_ANSWER) {
        memcpy(order, p->media_order, sizeof(order));
        count = p->media_count;
    } else {
        if (data) order[count++] = APPLICATION;
        if (video) order[count++] = VIDEO;
        if (audio) order[count++] = AUDIO;
    }
    char bundle[128] = {0};
    size_t bundle_size = 0;
    if (type == LITEWEBRTC_P2P_ANSWER && p->bundle[0]) strcpy(bundle, p->bundle);
    else for (unsigned i = 0; i < count; ++i)
        if (append(bundle, sizeof(bundle), &bundle_size, "%s%s", i ? " " : "", mids[order[i]])) return LITEWEBRTC_P2P_INVALID;
    int rc = append(out, size, &used,
        "v=0\r\no=- 1 1 IN IP4 0.0.0.0\r\ns=LiteWebRTC\r\nt=0 0\r\n"
        "a=group:BUNDLE %s\r\na=ice-options:trickle\r\n", bundle);
    for (unsigned i = 0; !rc && i < count; ++i) {
        unsigned track = order[i];
        if (track == VIDEO || track == AUDIO) {
            int is_audio = track == AUDIO;
            litewebrtc_p2p_codec list[LITEWEBRTC_P2P_CODEC_COUNT];
            unsigned pts[LITEWEBRTC_P2P_CODEC_COUNT], n = 0;
            unsigned dir = is_audio ? adir : vdir;
            if (type == LITEWEBRTC_P2P_OFFER) {
                n = litewebrtc_codec_preferences(&p->config, is_audio, 0, list);
                for (unsigned k = 0; k < n; ++k) pts[k] = is_audio || p->config.video_codec_count ? local_payload(list[k]) : vtx;
                if (!is_audio && p->config.video_asymmetric) {
                    if (!(dir & LITEWEBRTC_P2P_SEND) && dir != LITEWEBRTC_P2P_INACTIVE) { list[0] = rx_codec; pts[0] = vrx; }
                    else if ((dir & LITEWEBRTC_P2P_RECEIVE) && rx_codec != tx_codec) { list[n] = rx_codec; pts[n++] = vrx; }
                }
            } else if (is_audio) {
                list[0] = p->audio_codec; pts[0] = p->audio_pt; n = 1;
            } else {
                int sending = (dir & LITEWEBRTC_P2P_SEND) || dir == LITEWEBRTC_P2P_INACTIVE;
                list[0] = sending ? tx_codec : rx_codec; pts[0] = sending ? vtx : vrx; n = 1;
                if (sending && (dir & LITEWEBRTC_P2P_RECEIVE) && rx_codec != tx_codec) { list[n] = rx_codec; pts[n++] = vrx; }
            }
            rc = append(out, size, &used, "m=%s 9 UDP/TLS/RTP/SAVPF", is_audio ? "audio" : "video");
            for (unsigned k = 0; !rc && k < n; ++k) {
                rc = append(out, size, &used, " %u", pts[k]);
                (is_audio ? audio_offer : video_offer)[list[k]] = (uint8_t)(pts[k] + 1);
            }
            if (!rc) rc = append(out, size, &used, "\r\nc=IN IP4 0.0.0.0\r\na=mid:%s\r\na=%s\r\na=rtcp-mux\r\n",
                is_audio ? audio_mid : video_mid, direction_name[dir]);
            for (unsigned k = 0; !rc && k < n; ++k) {
                if (is_audio) rc = append(out, size, &used, "a=rtpmap:%u %s\r\n", pts[k], litewebrtc_codec_rtpmap(list[k]));
                else rc = write_video_codec(out, size, &used, list[k], pts[k]);
#if LITEWEBRTC_HAS_RTCP_TOOLS
                unsigned fb=type==LITEWEBRTC_P2P_OFFER ? (is_audio?p->feedback_audio:p->feedback_video) :
                    (is_audio?p->negotiated_feedback_audio:p->negotiated_feedback_video);
                if(!rc && (fb&LITEWEBRTC_FEEDBACK_NACK))rc=append(out,size,&used,"a=rtcp-fb:%u nack\r\n",pts[k]);
                if(!rc && (fb&LITEWEBRTC_FEEDBACK_PLI))rc=append(out,size,&used,"a=rtcp-fb:%u nack pli\r\n",pts[k]);
#endif
            }
#if LITEWEBRTC_HAS_RTCP_TOOLS
            unsigned fb=type==LITEWEBRTC_P2P_OFFER ? (is_audio?p->feedback_audio:p->feedback_video) :
                (is_audio?p->negotiated_feedback_audio:p->negotiated_feedback_video);
            if(!rc && (fb&LITEWEBRTC_FEEDBACK_REDUCED_SIZE))rc=append(out,size,&used,"a=rtcp-rsize\r\n");
#endif
            uint32_t ssrc = is_audio ? p->config.audio_ssrc : p->config.video_ssrc;
            if (!rc && (dir & LITEWEBRTC_P2P_SEND) && ssrc)
                rc = append(out, size, &used, "a=ssrc:%u cname:litewebrtc\r\n", ssrc);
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
    p->offerer = type == LITEWEBRTC_P2P_OFFER;
    if (p->offerer) {
        p->media_count = count;
        memcpy(p->media_order, order, sizeof(order));
        if (data) strcpy(p->data_mid, data_mid);
        if (video) strcpy(p->video_mid, video_mid);
        if (audio) strcpy(p->audio_mid, audio_mid);
        memcpy(p->offered_video, video_offer, sizeof(video_offer));
        memcpy(p->offered_audio, audio_offer, sizeof(audio_offer));
        p->video_pt = vtx;
        p->video_receive_pt = vrx;
        p->audio_pt = p->config.audio_codec_count ? local_payload(p->config.audio_codecs[0]) : local_payload(p->config.audio_codec);
    }
    return 0;
}
