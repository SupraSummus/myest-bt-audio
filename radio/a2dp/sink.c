/*
 * The speaker's side of A2DP over one ACL link, see sink.h.
 * One link, one stream: a few L2CAP channels, the SDP server's one record, one AVDTP sink endpoint, SEID 1.
 */

#include <stdarg.h>
#include <stddef.h>
#include <string.h>

#include "sink.h"

int snprintf(char *buf, size_t size, const char *fmt, ...); /* rvuos's radio glue */

/* ---- L2CAP, Core v5.4 Vol 3 Part A ---- */
#define CID_SIGNALLING 0x0001u
#define PSM_SDP        0x0001u
#define PSM_AVDTP      0x0019u
#define LOCAL_MTU      668u
#define CHANS          6u

enum { CH_FREE = 0, CH_WAIT_CONN, CH_CONFIG, CH_OPEN };
enum { ROLE_SDP = 1, ROLE_SIG, ROLE_MEDIA };

struct chan {
    uint8_t state, role;
    bool ours; /* we asked for it */
    bool cfg_out_ok, cfg_in_ok;
    uint16_t psm, local, remote;
    uint8_t conn_id; /* the identifier of our connection request */
};

/* ---- AVDTP 1.3 ---- */
enum {
    AV_DISCOVER = 0x01, AV_GET_CAPS = 0x02, AV_SET_CONF = 0x03, AV_GET_CONF = 0x04, AV_RECONF = 0x05,
    AV_OPEN = 0x06, AV_START = 0x07, AV_CLOSE = 0x08, AV_SUSPEND = 0x09, AV_ABORT = 0x0a,
    AV_GET_ALL_CAPS = 0x0c, AV_DELAY_REPORT = 0x0d,
};
enum { MSG_CMD = 0, MSG_GENERAL_REJECT = 1, MSG_ACCEPT = 2, MSG_REJECT = 3 };
#define OUR_SEID 1u

/* What the initiator waits for, where the source does not begin. */
enum { INI_IDLE = 0, INI_SIG_CONNECTING, INI_DISCOVER, INI_GET_CAPS, INI_SET_CONF, INI_OPEN, INI_MEDIA_CONNECTING,
       INI_START, INI_DONE };

static struct {
    struct a2dp_sink_ops ops;
    struct chan chans[CHANS];
    uint16_t next_cid;
    uint8_t next_sig_id;
    bool link_up;
    uint32_t ticks_since_up;
    bool av_configured, av_open, av_streaming;
    uint8_t av_cfg[4];
    uint8_t peer_seid;
    uint8_t ini, ini_label;
    struct a2dp_sink_stats st;
} s;

static void say(const char *fmt, ...)
{
    if (!s.ops.log) {
        return;
    }
    char line[120];
    va_list ap;
    va_start(ap, fmt);
    int vsnprintf(char *buf, size_t size, const char *f, va_list args);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    s.ops.log(s.ops.ctx, line);
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static void send_on(uint16_t cid, const uint8_t *p, uint16_t n)
{
    static uint8_t frame[4 + LOCAL_MTU];
    if (n > LOCAL_MTU) {
        return;
    }
    put16(frame, n);
    put16(frame + 2, cid);
    memcpy(frame + 4, p, n);
    if (s.ops.send(s.ops.ctx, frame, (uint16_t)(4u + n))) {
        s.st.frames_out++;
    }
}

static void sig(uint8_t code, uint8_t id, const uint8_t *data, uint16_t n)
{
    uint8_t p[4 + 32];
    p[0] = code;
    p[1] = id;
    put16(p + 2, n);
    memcpy(p + 4, data, n);
    send_on(CID_SIGNALLING, p, (uint16_t)(4u + n));
}

static struct chan *by_local(uint16_t cid)
{
    for (uint32_t i = 0; i < CHANS; i++) {
        if (s.chans[i].state != CH_FREE && s.chans[i].local == cid) {
            return &s.chans[i];
        }
    }
    return 0;
}

static struct chan *by_role(uint8_t role)
{
    for (uint32_t i = 0; i < CHANS; i++) {
        if (s.chans[i].state == CH_OPEN && s.chans[i].role == role) {
            return &s.chans[i];
        }
    }
    return 0;
}

static struct chan *new_chan(uint16_t psm, bool ours)
{
    for (uint32_t i = 0; i < CHANS; i++) {
        struct chan *c = &s.chans[i];
        if (c->state == CH_FREE) {
            memset(c, 0, sizeof(*c));
            c->psm = psm;
            c->ours = ours;
            c->local = s.next_cid++;
            if (psm == PSM_SDP) {
                c->role = ROLE_SDP;
            } else {
                /* AVDTP's first channel signals, the one after the stream's OPEN carries the media. */
                c->role = (by_role(ROLE_SIG) || s.av_open) ? ROLE_MEDIA : ROLE_SIG;
            }
            return c;
        }
    }
    return 0;
}

static void send_config_req(struct chan *c)
{
    uint8_t d[8];
    put16(d, c->remote);
    put16(d + 2, 0);
    d[4] = 0x01; /* MTU */
    d[5] = 2;
    put16(d + 6, LOCAL_MTU);
    sig(0x04, s.next_sig_id++, d, sizeof(d));
}

static void av_send(uint8_t label, uint8_t msg, uint8_t id, const uint8_t *p, uint16_t n);
static void chan_opened(struct chan *c);

static void connect_psm(uint16_t psm)
{
    struct chan *c = new_chan(psm, true);
    if (!c) {
        return;
    }
    c->state = CH_WAIT_CONN;
    c->conn_id = s.next_sig_id++;
    uint8_t d[4];
    put16(d, psm);
    put16(d + 2, c->local);
    sig(0x02, c->conn_id, d, sizeof(d));
    say("l2cap: connecting psm %x as %x", psm, c->local);
}

static void maybe_open(struct chan *c)
{
    if (c->state == CH_CONFIG && c->cfg_in_ok && c->cfg_out_ok) {
        c->state = CH_OPEN;
        say("l2cap: channel %x open, psm %x, role %u, peer %x", c->local, c->psm, c->role, c->remote);
        chan_opened(c);
    }
}

static void on_signalling(const uint8_t *p, uint16_t n)
{
    while (n >= 4) {
        uint8_t code = p[0], id = p[1];
        uint16_t len = get16(p + 2);
        const uint8_t *d = p + 4;
        if ((uint32_t)len + 4u > n) {
            return;
        }
        switch (code) {
        case 0x02: { /* connection request */
            uint16_t psm = get16(d), scid = get16(d + 2);
            uint8_t r[8];
            struct chan *c = (psm == PSM_SDP || psm == PSM_AVDTP) ? new_chan(psm, false) : 0;
            put16(r, c ? c->local : 0);
            put16(r + 2, scid);
            put16(r + 4, c ? 0x0000 : 0x0002); /* success, or PSM not supported */
            put16(r + 6, 0);
            sig(0x03, id, r, sizeof(r));
            say("l2cap: the peer asks for psm %x: %s", psm, c ? "taken" : "refused");
            if (c) {
                c->remote = scid;
                c->state = CH_CONFIG;
                send_config_req(c);
            }
            break;
        }
        case 0x03: { /* connection response */
            uint16_t dcid = get16(d), scid = get16(d + 2), result = get16(d + 4);
            struct chan *c = by_local(scid);
            if (!c || c->state != CH_WAIT_CONN) {
                break;
            }
            if (result == 0) {
                c->remote = dcid;
                c->state = CH_CONFIG;
                send_config_req(c);
            } else if (result != 1) {
                say("l2cap: psm %x refused, %x", c->psm, result);
                c->state = CH_FREE;
            }
            break;
        }
        case 0x04: { /* configuration request */
            uint16_t dcid = get16(d);
            struct chan *c = by_local(dcid);
            uint8_t r[6];
            put16(r, c ? c->remote : 0);
            put16(r + 2, 0);
            put16(r + 4, 0); /* success: whatever MTU the peer takes, ours is LOCAL_MTU */
            sig(0x05, id, r, sizeof(r));
            if (c) {
                c->cfg_in_ok = true;
                maybe_open(c);
            }
            break;
        }
        case 0x05: { /* configuration response */
            struct chan *c = by_local(get16(d));
            if (c && get16(d + 4) == 0) {
                c->cfg_out_ok = true;
                maybe_open(c);
            }
            break;
        }
        case 0x06: { /* disconnection request */
            uint16_t dcid = get16(d), scid = get16(d + 2);
            sig(0x07, id, d, 4);
            struct chan *c = by_local(dcid);
            if (c) {
                say("l2cap: the peer closes %x, role %u", dcid, c->role);
                if (c->role == ROLE_MEDIA) {
                    s.av_streaming = false;
                }
                if (c->role == ROLE_SIG) {
                    s.av_configured = s.av_open = s.av_streaming = false;
                }
                c->state = CH_FREE;
            }
            (void)scid;
            break;
        }
        case 0x07: /* disconnection response */
            break;
        case 0x08: /* echo request */
            sig(0x09, id, d, len);
            break;
        case 0x0a: { /* information request */
            uint16_t type = get16(d);
            uint8_t r[12];
            put16(r, type);
            if (type == 0x0002) { /* extended features: none */
                put16(r + 2, 0);
                memset(r + 4, 0, 4);
                sig(0x0b, id, r, 8);
            } else if (type == 0x0003) { /* fixed channels: signalling alone */
                put16(r + 2, 0);
                memset(r + 4, 0, 8);
                r[4] = 0x02;
                sig(0x0b, id, r, 12);
            } else {
                put16(r + 2, 1); /* not supported */
                sig(0x0b, id, r, 4);
            }
            break;
        }
        case 0x0b: /* information response */
        case 0x01: /* command reject */
            break;
        default: {
            uint8_t r[2];
            put16(r, 0); /* command not understood */
            sig(0x01, id, r, 2);
            break;
        }
        }
        p += 4u + len;
        n = (uint16_t)(n - 4u - len);
    }
}

/* ---- SDP, Core v5.4 Vol 3 Part B: one record, an A2DP sink's ---- */

#define RECORD_HANDLE 0x00010001u

/* The record's attributes in ascending order, each its ID and its value as a data element. */
static const uint8_t attr_handle[] = { 0x0a, 0x00, 0x01, 0x00, 0x01 };
static const uint8_t attr_classes[] = { 0x35, 0x03, 0x19, 0x11, 0x0b };
static const uint8_t attr_protocols[] = { 0x35, 0x10, 0x35, 0x06, 0x19, 0x01, 0x00, 0x09, 0x00, 0x19,
                                          0x35, 0x06, 0x19, 0x00, 0x19, 0x09, 0x01, 0x03 };
static const uint8_t attr_browse[] = { 0x35, 0x03, 0x19, 0x10, 0x02 };
static const uint8_t attr_profiles[] = { 0x35, 0x08, 0x35, 0x06, 0x19, 0x11, 0x0d, 0x09, 0x01, 0x03 };
static const uint8_t attr_name[] = { 0x25, 0x0d, 'r', 'v', 'u', 'o', 's', ' ', 's', 'p', 'e', 'a', 'k', 'e', 'r' };
static const uint8_t attr_features[] = { 0x09, 0x00, 0x02 }; /* speaker */

static const struct {
    uint16_t id;
    const uint8_t *v;
    uint8_t n;
} attrs[] = {
    { 0x0000, attr_handle, sizeof(attr_handle) },     { 0x0001, attr_classes, sizeof(attr_classes) },
    { 0x0004, attr_protocols, sizeof(attr_protocols) }, { 0x0005, attr_browse, sizeof(attr_browse) },
    { 0x0009, attr_profiles, sizeof(attr_profiles) }, { 0x0100, attr_name, sizeof(attr_name) },
    { 0x0311, attr_features, sizeof(attr_features) },
};

/* A data element's header: its size in bytes and the size of its value, or false if it is not whole in n. */
static bool de(const uint8_t *p, uint16_t n, uint16_t *head, uint32_t *size)
{
    if (n < 1) {
        return false;
    }
    uint8_t type = p[0] >> 3, idx = p[0] & 7u;
    if (type == 0) {
        *head = 1;
        *size = 0;
    } else if (idx <= 4) {
        *head = 1;
        *size = 1u << idx;
    } else if (idx == 5 && n >= 2) {
        *head = 2;
        *size = p[1];
    } else if (idx == 6 && n >= 3) {
        *head = 3;
        *size = (uint32_t)(p[1] << 8 | p[2]);
    } else {
        return false;
    }
    return *head + *size <= n;
}

/* Whether a service search pattern names one of the record's UUIDs. */
static bool pattern_matches(const uint8_t *p, uint16_t n)
{
    uint16_t head;
    uint32_t size;
    if (!de(p, n, &head, &size)) {
        return false;
    }
    const uint8_t *q = p + head, *end = p + head + size;
    while (q < end) {
        uint16_t h;
        uint32_t sz;
        if (!de(q, (uint16_t)(end - q), &h, &sz)) {
            return false;
        }
        uint16_t u = 0;
        if ((q[0] >> 3) == 3 && sz >= 2) {
            u = (uint16_t)(q[h + (sz == 16 ? 2 : sz == 4 ? 2 : 0)] << 8 | q[h + (sz == 16 ? 3 : sz == 4 ? 3 : 1)]);
        }
        if (u == 0x110b || u == 0x110d || u == 0x0100 || u == 0x0019 || u == 0x1002) {
            return true;
        }
        q += h + sz;
    }
    return false;
}

/* The record's attributes the ID list asks for, as one data element sequence, into out; its length. */
static uint16_t record_attrs(const uint8_t *ids, uint16_t n, uint8_t *out)
{
    uint16_t head;
    uint32_t size;
    uint16_t len = 0;
    if (!de(ids, n, &head, &size)) {
        return 0;
    }
    uint8_t *body = out + 2;
    for (uint32_t a = 0; a < sizeof(attrs) / sizeof(attrs[0]); a++) {
        bool want = false;
        const uint8_t *q = ids + head, *end = ids + head + size;
        while (q < end && !want) {
            if (q[0] == 0x09 && end - q >= 3) {
                want = attrs[a].id == (uint16_t)(q[1] << 8 | q[2]);
                q += 3;
            } else if (q[0] == 0x0a && end - q >= 5) {
                uint16_t lo = (uint16_t)(q[1] << 8 | q[2]), hi = (uint16_t)(q[3] << 8 | q[4]);
                want = attrs[a].id >= lo && attrs[a].id <= hi;
                q += 5;
            } else {
                break;
            }
        }
        if (want) {
            body[len++] = 0x09;
            body[len++] = (uint8_t)(attrs[a].id >> 8);
            body[len++] = (uint8_t)attrs[a].id;
            memcpy(body + len, attrs[a].v, attrs[a].n);
            len = (uint16_t)(len + attrs[a].n);
        }
    }
    out[0] = 0x35;
    out[1] = (uint8_t)len;
    return (uint16_t)(len + 2u);
}

static void on_sdp(struct chan *c, const uint8_t *p, uint16_t n)
{
    if (n < 5) {
        return;
    }
    s.st.sdp_requests++;
    uint8_t pdu = p[0];
    uint16_t tid = (uint16_t)(p[1] << 8 | p[2]);
    const uint8_t *q = p + 5;
    uint16_t qn = (uint16_t)(n - 5u);
    static uint8_t r[400];
    uint16_t rn = 0;
    uint16_t head;
    uint32_t size;
    if (pdu == 0x06 && de(q, qn, &head, &size)) { /* service search attribute */
        bool match = pattern_matches(q, qn);
        const uint8_t *ids = q + head + size + 2;
        uint16_t idn = (uint16_t)(qn - head - size - 2u);
        uint8_t inner[300];
        uint16_t in = match ? record_attrs(ids, idn, inner) : 0;
        r[0] = 0x07;
        r[5 + 2] = 0x35;
        r[5 + 3] = (uint8_t)in;
        memcpy(r + 5 + 4, inner, in);
        uint16_t lists = (uint16_t)(2u + in);
        r[5] = (uint8_t)(lists >> 8);
        r[6] = (uint8_t)lists;
        r[5 + 2 + lists] = 0; /* no continuation */
        rn = (uint16_t)(5u + 2u + lists + 1u);
        say("sdp: search attributes, %s, %u bytes", match ? "ours" : "not ours", in);
    } else if (pdu == 0x02 && de(q, qn, &head, &size)) { /* service search */
        bool match = pattern_matches(q, qn);
        r[0] = 0x03;
        r[5] = 0;
        r[6] = match;
        r[7] = 0;
        r[8] = match;
        rn = 9;
        if (match) {
            r[9] = 0x00;
            r[10] = 0x01;
            r[11] = 0x00;
            r[12] = 0x01;
            rn = 13;
        }
        r[rn++] = 0;
        say("sdp: search, %s", match ? "ours" : "not ours");
    } else if (pdu == 0x04 && qn >= 6) { /* service attribute */
        uint8_t inner[300];
        uint16_t in = record_attrs(q + 6, (uint16_t)(qn - 6u), inner);
        r[0] = 0x05;
        r[5] = (uint8_t)(in >> 8);
        r[6] = (uint8_t)in;
        memcpy(r + 7, inner, in);
        rn = (uint16_t)(7u + in);
        r[rn++] = 0;
        say("sdp: attributes, %u bytes", in);
    } else {
        r[0] = 0x01; /* error: invalid request syntax */
        r[5] = 0x00;
        r[6] = 0x03;
        rn = 7;
        say("sdp: pdu %x answered with an error", pdu);
    }
    r[1] = (uint8_t)(tid >> 8);
    r[2] = (uint8_t)tid;
    r[3] = (uint8_t)((rn - 5u) >> 8);
    r[4] = (uint8_t)(rn - 5u);
    send_on(c->remote, r, rn);
}

/* ---- AVDTP ---- */

static const uint8_t our_caps[] = {
    0x01, 0x00,                                     /* media transport */
    0x07, 0x06, 0x00, 0x00, 0xff, 0xff, 0x02, 0x35, /* media codec: audio, SBC, everything, bitpool 2 to 53 */
};

static void av_send(uint8_t label, uint8_t msg, uint8_t id, const uint8_t *p, uint16_t n)
{
    struct chan *c = by_role(ROLE_SIG);
    if (!c) {
        return;
    }
    uint8_t b[2 + 32];
    b[0] = (uint8_t)(label << 4 | msg);
    b[1] = id;
    memcpy(b + 2, p, n);
    send_on(c->remote, b, (uint16_t)(2u + n));
}

/* One of the initiator's commands, under a label of its own, which its response comes back with. */
static void av_command(uint8_t id, const uint8_t *p, uint16_t n)
{
    s.ini_label = (uint8_t)((s.ini_label + 1u) & 0x0fu);
    av_send(s.ini_label, MSG_CMD, id, p, n);
}

/* The codec bytes of a configuration's or capability's media codec, or null. */
static const uint8_t *find_codec(const uint8_t *p, uint16_t n)
{
    while (n >= 2) {
        uint8_t cat = p[0], len = p[1];
        if ((uint16_t)(2u + len) > n) {
            return 0;
        }
        if (cat == 0x07 && len >= 6 && p[2] == 0x00 && p[3] == 0x00) {
            return p + 4;
        }
        p += 2u + len;
        n = (uint16_t)(n - 2u - len);
    }
    return 0;
}

static void ini_next(void);

static void on_avdtp(const uint8_t *p, uint16_t n)
{
    if (n < 2) {
        return;
    }
    uint8_t label = p[0] >> 4, msg = p[0] & 3u, id = p[1] & 0x3fu;
    const uint8_t *d = p + 2;
    uint16_t dn = (uint16_t)(n - 2u);
    if (msg == MSG_CMD) {
        s.st.avdtp_cmds++;
        say("avdtp: command %u", id);
        switch (id) {
        case AV_DISCOVER: {
            uint8_t r[2] = { (uint8_t)(OUR_SEID << 2 | (s.av_configured ? 2u : 0u)), 0x08 }; /* audio, sink */
            av_send(label, MSG_ACCEPT, id, r, 2);
            break;
        }
        case AV_GET_CAPS:
        case AV_GET_ALL_CAPS:
            av_send(label, MSG_ACCEPT, id, our_caps, sizeof(our_caps));
            break;
        case AV_SET_CONF:
        case AV_RECONF: {
            const uint8_t *codec = find_codec(d + (id == AV_SET_CONF ? 2 : 1), (uint16_t)(dn - (id == AV_SET_CONF ? 2 : 1)));
            if (codec) {
                memcpy(s.av_cfg, codec, 4);
                s.av_configured = true;
                if (id == AV_SET_CONF && dn >= 2) {
                    s.peer_seid = d[1] >> 2;
                }
                say("avdtp: configured, SBC %02x %02x bitpool %u to %u", codec[0], codec[1], codec[2], codec[3]);
                av_send(label, MSG_ACCEPT, id, 0, 0);
            } else {
                uint8_t r[2] = { 0x07, 0x29 }; /* media codec: unsupported configuration */
                av_send(label, MSG_REJECT, id, r, 2);
            }
            break;
        }
        case AV_GET_CONF: {
            uint8_t r[10] = { 0x01, 0x00, 0x07, 0x06, 0x00, 0x00, s.av_cfg[0], s.av_cfg[1], s.av_cfg[2], s.av_cfg[3] };
            av_send(label, MSG_ACCEPT, id, r, sizeof(r));
            break;
        }
        case AV_OPEN:
            s.av_open = true;
            av_send(label, MSG_ACCEPT, id, 0, 0);
            break;
        case AV_START:
            s.av_streaming = true;
            av_send(label, MSG_ACCEPT, id, 0, 0);
            say("avdtp: streaming");
            break;
        case AV_SUSPEND:
            s.av_streaming = false;
            av_send(label, MSG_ACCEPT, id, 0, 0);
            break;
        case AV_CLOSE:
            s.av_streaming = false;
            s.av_open = false;
            av_send(label, MSG_ACCEPT, id, 0, 0);
            break;
        case AV_ABORT:
            s.av_streaming = s.av_open = s.av_configured = false;
            av_send(label, MSG_ACCEPT, id, 0, 0);
            break;
        case AV_DELAY_REPORT:
            av_send(label, MSG_ACCEPT, id, 0, 0);
            break;
        default:
            av_send(label, MSG_GENERAL_REJECT, id, 0, 0);
            break;
        }
        return;
    }
    if (label != s.ini_label) {
        return;
    }
    if (msg != MSG_ACCEPT) {
        say("avdtp: our command %u refused, %02x", id, dn ? d[dn - 1u] : 0);
        s.ini = INI_DONE;
        return;
    }
    switch (s.ini) {
    case INI_DISCOVER:
        s.peer_seid = 0;
        for (uint16_t i = 0; i + 1u < dn; i += 2) {
            bool in_use = (d[i] >> 1) & 1u;
            uint8_t media = d[i + 1] >> 4, tsep = (d[i + 1] >> 3) & 1u;
            say("avdtp: the peer's endpoint %u, media %u, %s%s", d[i] >> 2, media, tsep ? "sink" : "source",
                in_use ? ", in use" : "");
            if (!s.peer_seid && !in_use && media == 0 && tsep == 0) {
                s.peer_seid = d[i] >> 2;
            }
        }
        s.ini = s.peer_seid ? INI_GET_CAPS : INI_DONE;
        ini_next();
        break;
    case INI_GET_CAPS: {
        const uint8_t *codec = find_codec(d, dn);
        if (!codec) {
            say("avdtp: the peer's endpoint has no SBC");
            s.ini = INI_DONE;
            break;
        }
        uint8_t freq = (codec[0] & 0x20) ? 0x20 : 0x10, mode = (codec[0] & 0x01) ? 0x01 : 0x02;
        uint8_t alloc = (codec[1] & 0x01) ? 0x01 : 0x02;
        uint8_t lo = codec[2] > 2 ? codec[2] : 2, hi = codec[3] < 53 ? codec[3] : 53;
        s.av_cfg[0] = (uint8_t)(freq | mode);
        s.av_cfg[1] = (uint8_t)(0x10 | 0x04 | alloc); /* 16 blocks, 8 subbands */
        s.av_cfg[2] = lo;
        s.av_cfg[3] = hi;
        s.ini = INI_SET_CONF;
        ini_next();
        break;
    }
    case INI_SET_CONF:
        s.av_configured = true;
        s.ini = INI_OPEN;
        ini_next();
        break;
    case INI_OPEN:
        s.av_open = true;
        s.ini = INI_MEDIA_CONNECTING;
        connect_psm(PSM_AVDTP);
        break;
    case INI_START:
        s.av_streaming = true;
        s.ini = INI_DONE;
        say("avdtp: streaming, as we asked");
        break;
    default:
        break;
    }
}

/* The initiator's next command, as its state says. */
static void ini_next(void)
{
    uint8_t b[12];
    switch (s.ini) {
    case INI_DISCOVER:
        av_command(AV_DISCOVER, b, 0);
        break;
    case INI_GET_CAPS:
        b[0] = (uint8_t)(s.peer_seid << 2);
        av_command(AV_GET_CAPS, b, 1);
        break;
    case INI_SET_CONF:
        b[0] = (uint8_t)(s.peer_seid << 2);
        b[1] = OUR_SEID << 2;
        b[2] = 0x01;
        b[3] = 0x00;
        b[4] = 0x07;
        b[5] = 0x06;
        b[6] = 0x00;
        b[7] = 0x00;
        memcpy(b + 8, s.av_cfg, 4);
        av_command(AV_SET_CONF, b, 12);
        break;
    case INI_OPEN:
        b[0] = (uint8_t)(s.peer_seid << 2);
        av_command(AV_OPEN, b, 1);
        break;
    case INI_START:
        b[0] = (uint8_t)(s.peer_seid << 2);
        av_command(AV_START, b, 1);
        break;
    default:
        break;
    }
}

/* ---- media: RTP and SBC's payload header, then SBC frames ---- */

static uint16_t sbc_frame_len(const uint8_t *f, uint16_t n)
{
    if (n < 4 || f[0] != 0x9c) {
        return 0;
    }
    uint8_t blocks = (uint8_t)(4u * (((f[1] >> 4) & 3u) + 1u));
    uint8_t mode = (f[1] >> 2) & 3u, subbands = (f[1] & 1u) ? 8 : 4, bitpool = f[2];
    uint8_t ch = mode == 0 ? 1 : 2;
    uint32_t bits;
    if (mode < 2) {
        bits = (uint32_t)blocks * ch * bitpool;
    } else if (mode == 2) {
        bits = (uint32_t)blocks * bitpool;
    } else {
        bits = (uint32_t)subbands + (uint32_t)blocks * bitpool;
    }
    return (uint16_t)(4u + (4u * subbands * ch) / 8u + (bits + 7u) / 8u);
}

static void on_media(const uint8_t *p, uint16_t n)
{
    if (n < 13 || (p[0] >> 6) != 2) {
        return;
    }
    uint16_t at = (uint16_t)(12u + 4u * (p[0] & 0x0fu));
    if (p[0] & 0x10) { /* an extension */
        if (n < at + 4u) {
            return;
        }
        at = (uint16_t)(at + 4u + 4u * (p[at + 2] << 8 | p[at + 3]));
    }
    if (n <= at) {
        return;
    }
    uint8_t count = p[at] & 0x0fu;
    at++;
    s.st.media_packets++;
    uint16_t off = at;
    for (uint8_t i = 0; i < count; i++) {
        uint16_t fl = sbc_frame_len(p + off, (uint16_t)(n - off));
        if (!fl || off + fl > n) {
            s.st.sbc_bad++;
            break;
        }
        s.st.sbc_frames++;
        off = (uint16_t)(off + fl);
    }
    if (s.ops.media) {
        s.ops.media(s.ops.ctx, p + at, (uint16_t)(n - at), count);
    }
}

static void chan_opened(struct chan *c)
{
    if (c->role == ROLE_SIG && c->ours && s.ini == INI_SIG_CONNECTING) {
        s.ini = INI_DISCOVER;
        ini_next();
    } else if (c->role == ROLE_MEDIA && c->ours && s.ini == INI_MEDIA_CONNECTING) {
        s.ini = INI_START;
        ini_next();
    }
}

/* ---- the link ---- */

void a2dp_sink_init(const struct a2dp_sink_ops *ops)
{
    memset(&s, 0, sizeof(s));
    s.ops = *ops;
    s.next_cid = 0x0040;
    s.next_sig_id = 1;
}

void a2dp_sink_link_up(void)
{
    s.link_up = true;
    s.ticks_since_up = 0;
}

void a2dp_sink_link_down(void)
{
    struct a2dp_sink_ops ops = s.ops;
    struct a2dp_sink_stats st = s.st;
    a2dp_sink_init(&ops);
    s.st = st;
}

void a2dp_sink_on_frame(const uint8_t *f, uint16_t n)
{
    if (n < 4) {
        return;
    }
    s.st.frames_in++;
    uint16_t len = get16(f), cid = get16(f + 2);
    if ((uint32_t)len + 4u > n) {
        return;
    }
    if (cid == CID_SIGNALLING) {
        on_signalling(f + 4, len);
        return;
    }
    struct chan *c = by_local(cid);
    if (!c || c->state != CH_OPEN) {
        return;
    }
    if (c->role == ROLE_SDP) {
        on_sdp(c, f + 4, len);
    } else if (c->role == ROLE_SIG) {
        on_avdtp(f + 4, len);
    } else {
        on_media(f + 4, len);
    }
}

void a2dp_sink_tick(void)
{
    if (!s.link_up) {
        return;
    }
    s.ticks_since_up++;
    /* A source that has not begun within 3 s is approached: the speaker opens AVDTP's signalling itself. */
    if (s.ticks_since_up == 30u && s.ini == INI_IDLE && !by_role(ROLE_SIG)) {
        say("avdtp: the source has not begun, so we do");
        s.ini = INI_SIG_CONNECTING;
        connect_psm(PSM_AVDTP);
    }
}

bool a2dp_sink_streaming(void)
{
    return s.av_streaming;
}

void a2dp_sink_config(uint8_t out[4])
{
    memcpy(out, s.av_cfg, 4);
}

void a2dp_sink_stats(struct a2dp_sink_stats *out)
{
    *out = s.st;
}
