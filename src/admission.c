#include "internal.h"
#include <string.h>

/* Exactly four static slots. They are reserved by peer_create, retained by
 * close for config/diagnostics access, and released only by peer_destroy. */
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
typedef struct { litewebrtc_p2p_datagram_admission value; litewebrtc_p2p_peer *active_peer; int reserved, busy; } slot;
static slot slots[LITEWEBRTC_P2P_MAX_PEERS];
#endif

int litewebrtc_p2p_datagram_admission_supported(void) { return LITEWEBRTC_HAS_DATAGRAM_ADMISSION; }

int litewebrtc_admission_register(unsigned i)
{
    if (i >= LITEWEBRTC_P2P_MAX_PEERS) return LITEWEBRTC_P2P_INVALID;
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    if (slots[i].reserved) return LITEWEBRTC_P2P_STATE;
    slots[i] = (slot){.reserved = 1};
#else
    (void)i;
#endif
    return 0;
}
void litewebrtc_admission_unregister(unsigned i)
{
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    if (i < LITEWEBRTC_P2P_MAX_PEERS) memset(&slots[i], 0, sizeof(slots[i]));
#else
    (void)i;
#endif
}
int litewebrtc_admission_attach(unsigned i, litewebrtc_p2p_peer *p)
{
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    if (i >= LITEWEBRTC_P2P_MAX_PEERS || !p || !slots[i].reserved || slots[i].active_peer)
        return LITEWEBRTC_P2P_STATE;
    slots[i].active_peer = p;
    return 0;
#else
    (void)i; (void)p; return 0;
#endif
}
int litewebrtc_admission_busy(const litewebrtc_p2p_peer *p)
{
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    for (unsigned i = 0; i < LITEWEBRTC_P2P_MAX_PEERS; ++i) if (slots[i].active_peer == p) return slots[i].busy;
#else
    (void)p;
#endif
    return 0;
}
int litewebrtc_admission_set(unsigned i, litewebrtc_p2p_peer *p, const litewebrtc_p2p_datagram_admission *a)
{
    if (!p || i >= LITEWEBRTC_P2P_MAX_PEERS) return LITEWEBRTC_P2P_INVALID;
#if !LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    return a ? LITEWEBRTC_P2P_DISABLED : 0;
#else
    if (!slots[i].reserved || slots[i].busy || (slots[i].active_peer && slots[i].active_peer != p) ||
        !p->ice || p->state != LITEWEBRTC_P2P_NEW || p->gathering || p->local_set || p->remote_set)
        return LITEWEBRTC_P2P_STATE;
    if (a && !a->callback && (a->user || a->burst_hint_packets)) return LITEWEBRTC_P2P_INVALID;
    slots[i].value = a ? *a : (litewebrtc_p2p_datagram_admission){0};
    return 0;
#endif
}
int litewebrtc_admission_get(unsigned i, const litewebrtc_p2p_peer *p, litewebrtc_p2p_datagram_admission *a)
{
    if (!p || !a || i >= LITEWEBRTC_P2P_MAX_PEERS) return LITEWEBRTC_P2P_INVALID;
    if (litewebrtc_admission_busy(p)) return LITEWEBRTC_P2P_STATE;
    memset(a, 0, sizeof(*a));
#if !LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    return LITEWEBRTC_P2P_DISABLED;
#else
    if (!slots[i].reserved || (slots[i].active_peer && slots[i].active_peer != p)) return LITEWEBRTC_P2P_STATE;
    *a = slots[i].value; return 0;
#endif
}
int litewebrtc_admission_send(const litewebrtc_p2p_peer *p, const void *data, size_t n)
{
#if LITEWEBRTC_HAS_DATAGRAM_ADMISSION
    for (unsigned i = 0; i < LITEWEBRTC_P2P_MAX_PEERS; ++i) if (slots[i].active_peer == p && slots[i].value.callback) {
        if (slots[i].busy) return LITEWEBRTC_P2P_STATE;
        slots[i].busy = 1;
        int rc = slots[i].value.callback(p, data, n, slots[i].value.burst_hint_packets, slots[i].value.user);
        slots[i].busy = 0;
        if (rc && rc != LITEWEBRTC_P2P_AGAIN) { DIAG_ERROR(slots[i].active_peer, LITEWEBRTC_STAGE_ICE, rc); }
        switch (rc) {
        case LITEWEBRTC_P2P_OK: case LITEWEBRTC_P2P_AGAIN: case LITEWEBRTC_P2P_INVALID:
        case LITEWEBRTC_P2P_SYSTEM: case LITEWEBRTC_P2P_STATE: case LITEWEBRTC_P2P_CRYPTO:
        case LITEWEBRTC_P2P_TIMEOUT: case LITEWEBRTC_P2P_PROTOCOL: case LITEWEBRTC_P2P_NOMEM:
        case LITEWEBRTC_P2P_DISABLED: case LITEWEBRTC_P2P_TOO_LARGE: return rc;
        default: return LITEWEBRTC_P2P_SYSTEM;
        }
    }
#else
    (void)p; (void)data; (void)n;
#endif
    return 0;
}
