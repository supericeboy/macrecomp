/* appletalk.c - LLAP node numbers, DDP, NBP and ATP requests behind the .MPP and
 * .ATP driver calls (see appletalk.h). References: Inside Macintosh II, "The
 * AppleTalk Manager", and Inside AppleTalk, 2nd edition.
 *
 * Without a router everything is one network, number 0, and zone "*". A router is
 * noticed by its RTMP broadcasts; other networks and zones are reached through it. */
#include "macrecomp/appletalk.h"
#include "macrecomp/m68k.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The return address of calls made from here, where control comes back to C. */
#ifndef MR_NATIVE_RETURN
#define MR_NATIVE_RETURN 0u
#endif

enum { MPP = -10, ATP = -11 };                                   /* driver reference numbers */
enum { LLAP_SHORT = 1, LLAP_LONG = 2, LLAP_ENQ = 0x81, LLAP_ACK = 0x82 };
enum { DDP_RTMP = 1, DDP_NBP = 2, DDP_ATP = 3, DDP_RTMP_REQ = 5 };
enum { SKT_RTMP = 1, SKT_NBP = 2 };
enum { NBP_BRRQ = 1, NBP_LKUP = 2, NBP_REPLY = 3 };
enum { noErr = 0, controlErr = -17, openErr = -23, ddpSktErr = -91, ddpLenErr = -92, noBridgeErr = -93,
       nbpBuffOvr = -1024, nbpNoConfirm = -1025, nbpConfDiff = -1026, nbpDuplicate = -1027,
       nbpNotFound = -1028, reqFailed = -1096, reqAborted = -1105 };
#define DDP_DATA 586
#define BROADCAST 255

/* Guest memory: the driver's globals as programs read them through ABusVars, with
 * the received header area (RHA) at offset 1, then two entry points and a buffer. */
enum { V_NODE = 0, V_RHA = 1, V_BRIDGE = 25, V_NET = 26, V_READ = 64 };
enum { LM_PORTBUSE = 0x291, LM_SPCONFIG = 0x1FB, LM_ABUSVARS = 0x2D8 };

typedef struct { uint16_t net; uint8_t node, skt; } Addr;

static uint32_t vars;
static int up, node, tentative, enq_left;
static uint32_t enq_at;
static uint8_t self_send;
static Addr bridge;                    /* a router; node 0: none */
static uint32_t bridge_seen;
static uint32_t listeners[256];        /* by socket: guest routine, 0 closed, 1 no routine */
static uint32_t names;                 /* registered names: a guest list */
static uint8_t next_enum, next_id;
static uint16_t next_tid;
static int trace = -1;

static void say(const char *what, int a, int b)
{
    if (trace < 0) trace = getenv("MRATALK") != NULL;
    if (trace) fprintf(stderr, "[atalk %u] %s %d %d\n", ltoudp_clock() % 1000000, what, a, b);
}

/* ---- requests in progress ---- */
typedef struct {
    uint32_t pb;                       /* 0: free */
    int code, left;                    /* csCode; sends still to do */
    uint32_t every, at;                /* ms between sends; time of the next step */
    uint8_t id;                        /* NBP */
    uint8_t name[100];
    uint32_t used;                     /* bytes of the reply buffer filled */
    uint16_t tid;                      /* ATP */
    uint8_t skt, want;
} Request;
#define REQUESTS 8
static Request requests[REQUESTS];

static Request *new_request(uint32_t pb, int code)
{
    for (int i = 0; i < REQUESTS; i++)
        if (!requests[i].pb) {
            memset(&requests[i], 0, sizeof requests[i]);
            requests[i].pb = pb;
            requests[i].code = code;
            return &requests[i];
        }
    return NULL;
}

/* Sets ioResult and calls the completion routine, if the call had one. */
static void complete(uint32_t pb, int err)
{
    const int async = (m68k_r16(pb + 6) & 0x0400) != 0;
    const uint32_t routine = m68k_r32(pb + 12);
    m68k_w16(pb + 16, (uint32_t)err);
    if (async && routine) {
        const M68K saved = M;
        M.a[0] = pb;
        M.a[1] = routine;
        M.d[0] = (uint32_t)err;
        fl_logic((uint32_t)err, 2);
        MR_CALL(routine, MR_NATIVE_RETURN);
        M = saved;
    }
}

static void finish(Request *r, int err)
{
    const uint32_t pb = r->pb;
    say("done", r->code, err);
    if (r->code == 1255) listeners[r->skt] = 0;
    r->pb = 0;
    complete(pb, err);
}

/* ---- DDP ---- */
static const uint8_t *arrived;         /* data of the packet a listener is reading */
static int arrived_left;

/* ReadPacket: D3 bytes to A3. ReadRest: all that is left, at most D3 bytes. */
static void read_bytes(int rest)
{
    const int want = (int)(M.d[3] & 0xFFFF), n = want < arrived_left ? want : arrived_left;
    for (int i = 0; i < n; i++) m68k_w8(M.a[3] + (uint32_t)i, arrived[i]);
    M.a[3] += (uint32_t)n;
    arrived += n;
    arrived_left -= n;
    /* D3: what was asked for and not there; for ReadRest negative if data was left. */
    SET_DW(3, (uint32_t)(rest && arrived_left ? -arrived_left : want - n));
    if (rest) arrived_left = 0;
    SET_DW(1, (uint32_t)arrived_left);
    M.n = M.v = M.c = 0;
    M.z = 1;                           /* no error */
}
static MR_FUNC(read_packet) { (void)entry; read_bytes(0); MR_RTS(); }
static MR_FUNC(read_rest)   { (void)entry; read_bytes(1); MR_RTS(); }

static void nbp_receive(const uint8_t *d, int n);
static void atp_receive(Addr from, const uint8_t *d, int n);
static void rtmp_receive(Addr from, const uint8_t *d, int n);

/* A datagram for this node; `llap` is the packet with its LLAP and DDP headers. */
static void ddp_deliver(const uint8_t *llap, int head, Addr from, int skt, int type, const uint8_t *d, int n)
{
    if (skt == SKT_RTMP && type == DDP_RTMP) { rtmp_receive(from, d, n); return; }
    if (skt == SKT_NBP && type == DDP_NBP) { nbp_receive(d, n); return; }
    if (type == DDP_ATP && listeners[skt] == 1) { atp_receive(from, d, n); return; }
    if (listeners[skt] <= 1) { say("no socket", skt, type); return; }
    const M68K saved = M;
    for (int i = 0; i < head; i++) m68k_w8(vars + V_RHA + (uint32_t)i, llap[i]);
    arrived = d;
    arrived_left = n;
    M.a[2] = vars;
    M.a[3] = vars + V_RHA + (uint32_t)head;
    M.a[4] = vars + V_READ;
    M.d[0] = (uint32_t)skt;
    M.d[1] = (uint32_t)n;
    MR_CALL(listeners[skt], MR_NATIVE_RETURN);
    M = saved;
}

static void llap_receive(const uint8_t *p, int n)
{
    if (p[2] == LLAP_ENQ) {
        if (node && p[0] == node) {
            const uint8_t ack[3] = { (uint8_t)node, (uint8_t)node, LLAP_ACK };
            ltoudp_send(ack, 3);
        } else if (!node && p[0] == tentative) tentative = 0;    /* wanted by another */
        return;
    }
    if (p[2] == LLAP_ACK) { if (!node && p[0] == tentative) tentative = 0; return; }
    if (!node || (p[0] != node && p[0] != BROADCAST)) return;
    if (p[2] == LLAP_SHORT && n >= 8) {
        const int len = (p[3] & 3) << 8 | p[4];
        const Addr from = { bridge.node ? bridge.net : 0, p[1], p[6] };
        if (len >= 5 && len <= n - 3) ddp_deliver(p, 8, from, p[5], p[7], p + 8, len - 5);
    } else if (p[2] == LLAP_LONG && n >= 16) {
        const int len = (p[3] & 3) << 8 | p[4];
        const int to = p[11];
        const Addr from = { (uint16_t)(p[9] << 8 | p[10]), p[12], p[14] };
        if (len >= 13 && len <= n - 3 && (to == node || to == BROADCAST))
            ddp_deliver(p, 16, from, p[13], p[15], p + 16, len - 13);
    }
}

static int ddp_send(Addr to, int skt, int type, const uint8_t *d, int n)
{
    uint8_t p[3 + 13 + DDP_DATA];
    const int far = bridge.node && to.net && to.net != bridge.net;
    if (n < 0 || n > DDP_DATA) return ddpLenErr;
    if (!node) return noErr;
    p[1] = (uint8_t)node;
    if (far) {
        const uint16_t len = (uint16_t)(13 + n);
        p[0] = bridge.node; p[2] = LLAP_LONG;
        p[3] = (uint8_t)(len >> 8); p[4] = (uint8_t)len;
        p[5] = p[6] = 0;               /* no checksum */
        p[7] = (uint8_t)(to.net >> 8); p[8] = (uint8_t)to.net;
        p[9] = (uint8_t)(bridge.net >> 8); p[10] = (uint8_t)bridge.net;
        p[11] = to.node; p[12] = (uint8_t)node; p[13] = to.skt; p[14] = (uint8_t)skt; p[15] = (uint8_t)type;
    } else {
        const uint16_t len = (uint16_t)(5 + n);
        p[0] = to.node; p[2] = LLAP_SHORT;
        p[3] = (uint8_t)(len >> 8); p[4] = (uint8_t)len;
        p[5] = to.skt; p[6] = (uint8_t)skt; p[7] = (uint8_t)type;
    }
    const int head = far ? 16 : 8;
    memcpy(p + head, d, (size_t)n);
    if (!far && to.node == node) {     /* only heard by ourselves if asked for */
        if (self_send) ddp_deliver(p, head, (Addr){ to.net, (uint8_t)node, (uint8_t)skt }, to.skt, type, p + head, n);
        return noErr;
    }
    ltoudp_send(p, head + n);
    return noErr;
}

static int write_ddp(uint32_t pb)
{
    uint8_t d[DDP_DATA];
    const int skt = (int)m68k_r8(pb + 28);
    uint32_t wds = m68k_r32(pb + 30);
    const uint32_t h = m68k_r32(wds + 2);       /* first entry: the header block */
    const Addr to = { (uint16_t)(m68k_r8(h + 7) << 8 | m68k_r8(h + 8)), (uint8_t)m68k_r8(h + 11), (uint8_t)m68k_r8(h + 13) };
    const int type = (int)m68k_r8(h + 15);
    int n = 0;
    if (!listeners[skt]) return ddpSktErr;
    for (wds += 6; m68k_r16(wds); wds += 6) {
        const int k = (int)m68k_r16(wds);
        if (n + k > DDP_DATA) return ddpLenErr;
        for (int i = 0; i < k; i++) d[n + i] = (uint8_t)m68k_r8(m68k_r32(wds + 2) + (uint32_t)i);
        n += k;
    }
    say("send to node/socket", to.node, to.skt);
    return ddp_send(to, skt, type, d, n);
}

static int open_socket(int skt, uint32_t routine)
{
    if (skt == 0) {
        for (skt = 254; skt >= 128 && listeners[skt]; skt--) {}
        if (skt < 128) return 0;
    } else if (skt >= 128 || listeners[skt] || skt == SKT_RTMP || skt == SKT_NBP) return 0;
    listeners[skt] = routine ? routine : 1;
    return skt;
}

/* ---- RTMP: is there a router? ---- */
static void rtmp_receive(Addr from, const uint8_t *d, int n)
{
    if (n < 4 || d[2] != 8) return;
    if (!bridge.node) say("router: network/node", d[0] << 8 | d[1], d[3]);
    (void)from;
    bridge.net = (uint16_t)(d[0] << 8 | d[1]);
    bridge.node = d[3];
    bridge_seen = ltoudp_clock();
    m68k_w8(vars + V_BRIDGE, bridge.node);
    m68k_w16(vars + V_NET, bridge.net);
}

/* ---- NBP ---- */
static uint8_t upper(uint8_t c) { return c >= 'a' && c <= 'z' ? (uint8_t)(c - 32) : c; }

/* A name is three counted strings; `=` matches any object or type. */
static int name_size(const uint8_t *s, int max)
{
    int at = 0;
    for (int i = 0; i < 3; i++) {
        if (at >= max || s[at] > 32) return 0;
        at += s[at] + 1;
    }
    return at <= max ? at : 0;
}

static int part_matches(const uint8_t *want, const uint8_t *have)
{
    if (want[0] == 1 && want[1] == '=') return 1;
    if (want[0] != have[0]) return 0;
    for (int i = 1; i <= want[0]; i++) if (upper(want[i]) != upper(have[i])) return 0;
    return 1;
}

static int name_matches(const uint8_t *want, const uint8_t *have)
{
    return part_matches(want, have) && part_matches(want + want[0] + 1, have + have[0] + 1);
}

static int guest_name(uint32_t a, uint8_t *out)
{
    for (int i = 0; i < 99; i++) out[i] = (uint8_t)m68k_r8(a + (uint32_t)i);
    return name_size(out, 99);
}

static void nbp_send(int function, uint8_t id, Addr to, Addr entity, uint8_t enumerator, const uint8_t *name)
{
    uint8_t d[2 + 5 + 99];
    const int n = name_size(name, 99);
    d[0] = (uint8_t)(function << 4 | 1);
    d[1] = id;
    d[2] = (uint8_t)(entity.net >> 8); d[3] = (uint8_t)entity.net; d[4] = entity.node; d[5] = entity.skt;
    d[6] = enumerator;
    memcpy(d + 7, name, (size_t)n);
    ddp_send(to, SKT_NBP, DDP_NBP, d, 7 + n);
}

static Addr here(int skt) { return (Addr){ bridge.node ? bridge.net : 0, (uint8_t)node, (uint8_t)skt }; }

static void nbp_ask(Request *r)
{
    if (r->code == 250) {              /* confirm: ask the node itself */
        const uint32_t a = m68k_r32(r->pb + 34);
        nbp_send(NBP_LKUP, r->id, (Addr){ (uint16_t)(a >> 16), (uint8_t)(a >> 8), SKT_NBP }, here(SKT_NBP), 0, r->name);
    } else if (bridge.node)
        nbp_send(NBP_BRRQ, r->id, (Addr){ bridge.net, bridge.node, SKT_NBP }, here(SKT_NBP), 0, r->name);
    else
        nbp_send(NBP_LKUP, r->id, (Addr){ 0, BROADCAST, SKT_NBP }, here(SKT_NBP), 0, r->name);
}

/* One answer to a lookup: address, enumerator and name, added to the caller's
 * buffer unless it is there already. */
static void lookup_add(Request *r, const uint8_t *tuple, int n)
{
    const uint32_t buf = m68k_r32(r->pb + 34), size = m68k_r16(r->pb + 38);
    const int got = (int)m68k_r16(r->pb + 42);
    uint32_t at = buf;
    for (int i = 0; i < got; i++) {
        int same = 1;
        for (uint32_t k = 0; k < 5; k++) same &= m68k_r8(at + k) == tuple[k];
        if (same) return;
        at += 5;
        for (int s = 0; s < 3; s++) at += m68k_r8(at) + 1;
    }
    if (r->used + (uint32_t)n > size) { finish(r, nbpBuffOvr); return; }
    for (int i = 0; i < n; i++) m68k_w8(buf + r->used + (uint32_t)i, tuple[i]);
    r->used += (uint32_t)n;
    m68k_w16(r->pb + 42, (uint32_t)got + 1);
    if (got + 1 >= (int)m68k_r16(r->pb + 40)) finish(r, noErr);
}

static void nbp_receive(const uint8_t *d, int n)
{
    if (n < 2) return;
    const int function = d[0] >> 4, id = d[1];
    int left = d[0] & 15, at = 2;
    for (; left > 0 && at + 5 < n; left--) {
        const uint8_t *t = d + at;
        const int size = name_size(t + 5, n - at - 5);
        if (!size) return;
        at += 5 + size;
        if (function == NBP_LKUP) {
            const Addr asker = { (uint16_t)(t[0] << 8 | t[1]), t[2], t[3] };
            for (uint32_t e = names; e; e = m68k_r32(e)) {
                uint8_t mine[100];
                if (!guest_name(e + 9, mine) || !name_matches(t + 5, mine)) continue;
                nbp_send(NBP_REPLY, (uint8_t)id, asker, here((int)m68k_r8(e + 7)), (uint8_t)m68k_r8(e + 8), mine);
            }
        } else if (function == NBP_REPLY) {
            for (int i = 0; i < REQUESTS; i++) {
                Request *r = &requests[i];
                if (!r->pb || r->code == 1255 || r->id != id) continue;
                if (r->code == 251) lookup_add(r, t, 5 + size);
                else if (r->code == 253) {                       /* registering: it is taken */
                    finish(r, nbpDuplicate);
                } else if (r->code == 250) {
                    m68k_w8(r->pb + 38, t[3]);
                    finish(r, t[3] == (m68k_r32(r->pb + 34) & 255) ? noErr : nbpConfDiff);
                }
            }
        }
    }
}

static void add_name(uint32_t e)
{
    const Addr a = here(0);
    m68k_w16(e + 4, a.net);
    m68k_w8(e + 6, a.node);
    m68k_w8(e + 8, ++next_enum);
    m68k_w32(e, names);
    names = e;
}

static int remove_name(uint32_t name)
{
    uint8_t want[100], mine[100];
    uint32_t before = 0;
    if (!guest_name(name, want)) return nbpNotFound;
    for (uint32_t e = names; e; before = e, e = m68k_r32(e)) {
        if (!guest_name(e + 9, mine) || !name_matches(want, mine)) continue;
        if (before) m68k_w32(before, m68k_r32(e)); else names = m68k_r32(e);
        return noErr;
    }
    return nbpNotFound;
}

static int nbp_start(uint32_t pb, int code)
{
    const uint32_t arg = m68k_r32(pb + 30);
    uint8_t name[100], mine[100];
    if (!guest_name(code == 253 ? arg + 9 : arg, name)) return nbpNotFound;
    if (code == 253) {
        for (uint32_t e = names; e; e = m68k_r32(e))
            if (guest_name(e + 9, mine) && name_matches(name, mine)) return nbpDuplicate;
        if (!m68k_r8(pb + 34)) { add_name(arg); return noErr; }  /* no need to verify */
    }
    if (code == 251) m68k_w16(pb + 42, 0);
    Request *r = new_request(pb, code);
    if (!r) return nbpBuffOvr;
    memcpy(r->name, name, sizeof name);
    r->id = ++next_id;
    r->every = m68k_r8(pb + 28) * 8u * 1000u / 60u;
    r->left = m68k_r8(pb + 29) ? (int)m68k_r8(pb + 29) : 1;
    r->at = ltoudp_clock();
    return 1;
}

/* ---- ATP: at-least-once requests ---- */
static void atp_ask(Request *r)
{
    uint8_t d[DDP_DATA];
    const uint32_t a = m68k_r32(r->pb + 30), data = m68k_r32(r->pb + 36);
    const int n = (int)m68k_r16(r->pb + 34);
    d[0] = 0x40;
    d[1] = r->want;
    d[2] = (uint8_t)(r->tid >> 8); d[3] = (uint8_t)r->tid;
    for (uint32_t i = 0; i < 4; i++) d[4 + i] = (uint8_t)m68k_r8(r->pb + 18 + i);
    for (int i = 0; i < n; i++) d[8 + i] = (uint8_t)m68k_r8(data + (uint32_t)i);
    ddp_send((Addr){ (uint16_t)(a >> 16), (uint8_t)(a >> 8), (uint8_t)a }, r->skt, DDP_ATP, d, 8 + n);
}

static int atp_start(uint32_t pb)
{
    const int buffers = (int)m68k_r8(pb + 44);
    if (buffers < 1 || buffers > 8 || m68k_r16(pb + 34) > 578) return reqFailed;
    Request *r = new_request(pb, 1255);
    if (!r) return reqFailed;
    if (!(r->skt = (uint8_t)open_socket(0, 0))) { r->pb = 0; return ddpSktErr; }
    r->tid = ++next_tid;
    r->want = (uint8_t)((1 << buffers) - 1);
    r->every = m68k_r8(pb + 45) * 1000u;
    if (!r->every) r->every = 1000;
    r->left = m68k_r8(pb + 47) == 255 ? 0x7FFFFFFF : (int)m68k_r8(pb + 47) + 1;
    r->at = ltoudp_clock();
    m68k_w16(pb + 22, r->tid);
    m68k_w8(pb + 46, 0);
    return 1;
}

static void atp_receive(Addr from, const uint8_t *d, int n)
{
    (void)from;
    if (n < 8 || (d[0] & 0xC0) != 0x80 || d[1] > 7) return;
    for (int i = 0; i < REQUESTS; i++) {
        Request *r = &requests[i];
        const int seq = d[1];
        if (!r->pb || r->code != 1255 || r->tid != (d[2] << 8 | d[3]) || !(r->want >> seq & 1)) continue;
        const uint32_t bds = m68k_r32(r->pb + 40) + 12u * (uint32_t)seq, buf = m68k_r32(bds + 2);
        int k = n - 8;
        if (k > (int)m68k_r16(bds)) k = (int)m68k_r16(bds);
        for (int b = 0; b < k; b++) m68k_w8(buf + (uint32_t)b, d[8 + b]);
        m68k_w16(bds + 6, (uint32_t)k);
        for (uint32_t b = 0; b < 4; b++) m68k_w8(bds + 8 + b, d[4 + b]);
        m68k_w8(r->pb + 46, m68k_r8(r->pb + 46) + 1);
        r->want &= (uint8_t)~(1 << seq);
        if (d[0] & 0x10) r->want &= (uint8_t)((1 << seq) - 1);   /* end of message */
        if (!r->want) finish(r, noErr);
        return;
    }
}

/* ---- time and packets ---- */
static void step(Request *r, uint32_t now)
{
    if ((int32_t)(now - r->at) < 0) return;
    if (r->left > 0) {
        r->left--;
        r->at = now + r->every;
        if (r->code == 1255) atp_ask(r); else nbp_ask(r);
        return;
    }
    if (r->code == 253) { add_name(m68k_r32(r->pb + 30)); finish(r, noErr); }
    else finish(r, r->code == 251 ? noErr : r->code == 250 ? nbpNoConfirm : reqFailed);
}

static int busy;                       /* in at_poll, or in guest code it called */

void at_poll(void)
{
    uint8_t p[700];
    int n;
    if (!up || busy) return;
    busy = 1;
    while ((n = ltoudp_receive(p, sizeof p)) > 0) llap_receive(p, n);
    const uint32_t now = ltoudp_clock();
    if (!node && (int32_t)(now - enq_at) >= 0) {
        if (!tentative) { tentative = 1 + rand() % 127; enq_left = 16; }
        if (enq_left-- > 0) {
            const uint8_t enq[3] = { (uint8_t)tentative, (uint8_t)tentative, LLAP_ENQ };
            ltoudp_send(enq, 3);
            enq_at = now + 30;
        } else {
            node = tentative;
            say("node", node, 0);
            m68k_w8(vars + V_NODE, (uint32_t)node);
        }
    }
    if (bridge.node && now - bridge_seen > 90000) {
        memset(&bridge, 0, sizeof bridge);
        m68k_w8(vars + V_BRIDGE, 0);
        m68k_w16(vars + V_NET, 0);
    }
    for (int i = 0; i < REQUESTS; i++) if (requests[i].pb) step(&requests[i], now);
    busy = 0;
}

int at_node(void) { return node; }

int at_start(uint32_t block)
{
    if (ltoudp_open() != 0) return -1;
    vars = block;
    for (uint32_t i = 0; i < AT_GUEST_BYTES; i++) m68k_w8(vars + i, 0);
    m68k_register(vars + V_READ, vars + V_READ + 2, read_packet);
    m68k_register(vars + V_READ + 2, vars + V_READ + 4, read_rest);
    m68k_w8(LM_PORTBUSE, 0xFF);
    m68k_w8(LM_SPCONFIG, (m68k_r8(LM_SPCONFIG) & 0xF0) | 1);
    srand(ltoudp_clock() ^ (uint32_t)(uintptr_t)&block);
    up = 1;
    at_poll();
    return 0;
}

/* ---- the driver calls ---- */
static int control(uint32_t pb, int driver, int code)
{
    switch (driver == ATP ? code + 1000 : code) {
    case 246: return write_ddp(pb);
    case 247: {                                                  /* close socket */
        const int skt = (int)m68k_r8(pb + 28);
        if (!listeners[skt]) return ddpSktErr;
        listeners[skt] = 0;
        for (uint32_t e = names, before = 0; e; e = m68k_r32(e)) /* and its names */
            if ((int)m68k_r8(e + 7) == skt) { if (before) m68k_w32(before, m68k_r32(e)); else names = m68k_r32(e); }
            else before = e;
        return noErr;
    }
    case 248: {                                                  /* open socket */
        const int skt = open_socket((int)m68k_r8(pb + 28), m68k_r32(pb + 30));
        if (!skt) return ddpSktErr;
        m68k_w8(pb + 28, (uint32_t)skt);
        say("socket", skt, 0);
        return noErr;
    }
    case 249: case 255: return noErr;                            /* load, unload NBP */
    case 250: case 251: case 253: return nbp_start(pb, code);
    case 252: return remove_name(m68k_r32(pb + 30));
    case 254:                                                    /* abort an NBP call */
        for (int i = 0; i < REQUESTS; i++)
            if (requests[i].pb && requests[i].pb == m68k_r32(pb + 28)) { finish(&requests[i], reqAborted); return noErr; }
        return nbpNotFound;
    case 256:                                                    /* hear our own packets */
        m68k_w8(pb + 29, self_send);
        self_send = (uint8_t)m68k_r8(pb + 28);
        return noErr;
    case 1255: return atp_start(pb);
    default: say("unknown control call", driver, code); return controlErr;
    }
}

static int is_name(uint32_t a, const char *want)
{
    if (!a || m68k_r8(a) != strlen(want)) return 0;
    for (uint32_t i = 0; want[i]; i++) if (upper((uint8_t)m68k_r8(a + 1 + i)) != (uint8_t)want[i]) return 0;
    return 1;
}

int at_trap(uint16_t word)
{
    const int what = word & 0xF0FF;            /* without the flag bits */
    if (word & 0x0800 || (what != 0xA000 && what != 0xA001 && what != 0xA004) || !up) return 0;
    const uint32_t pb = M.a[0];
    int driver = (int16_t)m68k_r16(pb + 24), err;
    if (what == 0xA000) {
        driver = is_name(m68k_r32(pb + 18), ".MPP") ? MPP : is_name(m68k_r32(pb + 18), ".ATP") ? ATP : 0;
        if (!driver) return 0;
        for (int i = 0; i < 100 && !node; i++) { ltoudp_wait(10); at_poll(); }
        err = node ? noErr : openErr;
        if (node) {
            m68k_w16(pb + 24, (uint32_t)driver);
            m68k_w8(LM_PORTBUSE, 1);
            m68k_w32(LM_ABUSVARS, vars);
        }
    } else {
        if (driver != MPP && driver != ATP) return 0;
        m68k_w16(pb + 6, word);
        m68k_w16(pb + 16, 1);
        err = what == 0xA001 ? noErr : control(pb, driver, (int16_t)m68k_r16(pb + 26));
    }
    if (err == 1) {                            /* goes on in at_poll */
        if (word & 0x0400) err = noErr;
        else if (busy) {               /* a listener or completion routine must not wait */
            for (int i = 0; i < REQUESTS; i++) if (requests[i].pb == pb) finish(&requests[i], reqFailed);
            err = reqFailed;
        } else {
            while ((int16_t)m68k_r16(pb + 16) > 0) { at_poll(); if ((int16_t)m68k_r16(pb + 16) > 0) ltoudp_wait(10); }
            err = (int16_t)m68k_r16(pb + 16);
        }
    } else {
        m68k_w16(pb + 6, word);
        complete(pb, err);
    }
    M.d[0] = (uint32_t)err;
    fl_logic((uint32_t)err, 2);
    return 1;
}
