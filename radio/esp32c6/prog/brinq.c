/*
 * Basic Rate on the BLE scheduler: br_ll's engine, radio/br_ll/, driven through items as prog/blesched.c sends them,
 * and an inquiry run on it, its results told; see DESIGN.md, "Basic Rate on the ESP32-C6's scheduler".
 *
 * The engine asks for TX and RX items at microseconds of the link layer's clock, on the 1 MHz grid,
 * with the 32 low bits of a sync word as the access address; this file builds each as an item,
 * hands it to the scheduler when the one before has ended, and gives the engine what came back:
 * a TX's end, an RX's buffer once its end has passed, as br_c6_radio.c collects them.
 * The engine's HCI events come here and are told; the program's own HCI command starts the inquiry.
 *
 * Keys: lead= the us an item starts before its air time, 150 by default;
 * inq= the inquiry's length in units of 1.28 s, 8 by default;
 * page= a device's address, aa:bb:cc:dd:ee:ff, to page instead of the inquiry, which needs it connectable alone.
 * Run it with make radio PROG=brinq RADIO_CONFIG=file while the PC is discoverable: bluetoothctl discoverable on.
 */

#include <stdbool.h>
#include <stdint.h>

#include "br_engine.h"
#include "btc_lmp.h"
#include "sbc.h"
#include "sink.h"
#include "btbb.h"
#include "devices.h"
#include "drv.h"
#include "lib/libc.h"
#include "osi.h"
#include "rvuos.h"
#include "wifi/conf.h"

DRV_PROGRAM("Basic Rate's inquiry", DRV_NEED_RNG);

#define REG(addr) (*(volatile uint32_t *)(addr))

#define MODEM_SYSCON_CLK_CONF  (MODEM_SYSCON_BASE + 0x04u)
#define MODEM_SYSCON_RST_CONF  (MODEM_SYSCON_BASE + 0x10u)
#define MODEM_SYSCON_CLK_CONF1 (MODEM_SYSCON_BASE + 0x14u)
#define MODEM_LPCON_CLK_CONF   (MODEM_LPCON_BASE + 0x18u)

#define SCHED_START 0x600a1028u
#define PHY_STOP    0x600a102cu
#define INT_ENA     0x600a1304u
#define INT_CLR     0x600a1308u
#define INT_ST      0x600a130cu
#define INT1_ENA    0x600a1314u
#define INT1_CLR    0x600a1318u
#define FIRST_ITEM  0x600a18fcu
#define CUR_ITEM    0x600a1900u
#define LL_CLOCK    0x600a1924u
#define OFFSET(p)   ((uint32_t)(uintptr_t)(p) & 0x000fffffu)

#define SLOTS        8u
#define SETTLE_US    40u  /* past an item's end before its buffer is read, br_c6_radio.c's BR_RX_SETTLE_US */
#define MIN_AHEAD_US 30u  /* an item handed over later than this before its start is given up as skipped */

enum { FREE = 0, PENDING, RUNNING };

struct slot {
    uint32_t sch[18];
    uint32_t ls[30];
    uint8_t tx_hdr[16];
    uint8_t rx_hdr[16];
    uint8_t tx_buf[288];
    uint8_t rx_buf[304];
    uint8_t state;
    bool is_tx;
    uint8_t chan;
    uint32_t tag;
    uint32_t start; /* the item's start, the link layer's clock */
    uint32_t end;
    uint32_t anchor;
    struct slot *chain; /* the RX of a TX+RX pair, which the scheduler runs after it through item word 0 */
    bool id_only;       /* an RX that waits for an ID packet */
} __attribute__((aligned(8)));

static struct slot slots[SLOTS];
static struct slot *running;
static bool chain_pairs = true; /* chain= */
static struct slot *last_queued;  /* the slot queue_tx or queue_rx filled last */
static uint8_t engine_mem[20480] __attribute__((aligned(8)));
static br_engine_t *engine;
static uint32_t lead_us = 150u;
static uint32_t id_min_us = 500u; /* the shortest window for an ID packet, id= */
static uint32_t early_us = 50u;
static uint32_t rx_early_us = 50u;
static uint32_t conn_wait_us = 380u; /* the same for any other packet: its header and a short payload, connwait= */   /* after the bytes past an access address appear, before the buffer is read */
static bool timer_armed;
static uint32_t timer_at;
static int up;
static struct {
    uint32_t tx_done, rx_done, rx_sync, skipped, late, busy, conn_told;
} st;

void drv_radio_off(void)
{
    if (up) {
        up = 0;
        REG(PHY_STOP) = 1;
        drv_phy_off();
    }
}

static uint32_t now(void)
{
    return REG(LL_CLOCK);
}

static int32_t before(uint32_t t)
{
    return (int32_t)(t - now());
}

/* ---- the radio's bring-up, as prog/blesched.c's ---- */

static void field(uint32_t addr, uint32_t clear, uint32_t set)
{
    REG(addr) = (REG(addr) & ~clear) | set;
}

static uint8_t scratch[128] __attribute__((aligned(8)));

static void radio_up(void)
{
    REG(MODEM_SYSCON_CLK_CONF) |= (1u << 22) | (0x1fu << 25) | (1u << 30);
    REG(MODEM_SYSCON_CLK_CONF1) |= (1u << 17) | (1u << 18);
    REG(MODEM_LPCON_CLK_CONF) |= 1u << 1;
    REG(MODEM_SYSCON_RST_CONF) |= (1u << 15) | (1u << 16) | (1u << 30);
    REG(MODEM_SYSCON_RST_CONF) &= ~((1u << 15) | (1u << 16) | (1u << 30));
    drv_wifi_clock_enable();
    drv_phy_on();
    btbb_init();
    up = 1;
    REG(0x600a1ff0u) = 0;
    REG(0x600a1ff0u) = 1;
    REG(INT_ENA) &= 0x20000u;
    REG(INT_CLR) = 0xffffffffu;
    REG(0x600a1538u) = 0x65bu;
    REG(0x600a1844u) = 0x40800000u;
    REG(0x600a18a4u) = 0x02020202u;
    REG(0x600a18a8u) = 0x02020202u;
    REG(0x600a18a0u) = (uint32_t)(uintptr_t)scratch;
    REG(0x600a18acu) = 0x00ff0002u;
    REG(0x600a185cu) = 8;
    field(0x600a1654u, 0x00007f00u, 0x00008100u);
    field(0x600a1654u, 0x007f0000u, 0x00b20000u);
    REG(0x600a1134u) = 0;
    REG(0x600a8810u) = 0x20000u;
    REG(0x600a9400u) = 0x408u;
    field(0x600a9400u, 0x000ff000u, 0x00080000u);
    REG(0x600a1800u) = 0x80000000u;
    REG(0x600a1940u) = 0x3e8u;
    static const uint32_t words[] = { 0x600a1950u, 0x600a1954u, 0x600a195cu, 0x600a1958u };
    static const uint32_t bytes[4][4] = { { 0x04, 0x03, 0x44, 0 }, { 0x04, 0x04, 0x0f, 0x0a },
                                          { 0x04, 0x03, 0x04, 0x04 }, { 0x04, 0x03, 0x04, 0x04 } };
    for (uint32_t w = 0; w < 4; w++) {
        for (uint32_t b = 0; b < 4; b++) {
            if (w == 0 && b == 3) {
                continue;
            }
            field(words[w], 0xffu << (8u * b), bytes[w][b] << (8u * b));
        }
    }
    field(0x600a1858u, 0xffff0000u, 0x000f0000u);
    field(0x600a194cu, 0x0000000fu, 0x0au);
    field(0x600a1908u, 0x000000ffu, 0x14u);
    field(0x600a1908u, 0x0000ff00u, 0x2300u);
    field(0x600a191cu, 0x000000ffu, 0x01u);
    REG(0x600a1034u) = 1;
    REG(0x600a1038u) = 1;
    field(0x600a1928u, 0x0000000fu, 0x4u);
    REG(0x600a8808u) = 8;
    REG(0x600a8830u) = 0x32u;
    REG(0x600a8834u) = 0xfu;
    REG(0x600a1b20u) = 0x100u;
    REG(0x600a1b24u) = 0xfffffu;
    REG(0x600a1b20u) |= 0x80000000u;
    REG(0x600a1a0cu) |= 0xc8000u;
    REG(0x600a1a0cu) |= 0xc8u;
    REG(0x600a1a08u) |= 0x80000000u;
    REG(0x600a8808u) = 0x100u;
    REG(0x600a8858u) = 0x17u;
    REG(0x600a885cu) = 0x14u;
    REG(0x600a8804u) = 0x100u;
    REG(0x600a8818u) = 8;
    REG(0x600a881cu) = 0x14u;
    REG(0x600a8804u) = 1;
    REG(0x600a1030u) = 1; /* the link layer's clock runs from here, see hw/btsched.md */
}

static void sched_run(void)
{
    REG(INT1_ENA) |= 0x8u;
    REG(INT_ENA) |= 0x200000u | 0x10000000u | 0x8000000u | 0x8000u;
    REG(INT1_ENA) |= 0x100u | 0x80u;
    REG(INT_ENA) |= 0x8u;
    REG(SCHED_START) = 1;
}

/* ---- items ---- */

static struct slot *take_slot(void)
{
    for (uint32_t i = 0; i < SLOTS; i++) {
        if (slots[i].state == FREE) {
            return &slots[i];
        }
    }
    st.busy++;
    return 0;
}

/* The words every item of a slot shares, br_c6_radio.c's prep_common_ls and its item's. */
static void common(struct slot *s, uint32_t aa, bool is_tx, uint32_t chan, uint32_t start, uint32_t end)
{
    memset(s->sch, 0, sizeof(s->sch));
    memset(s->ls, 0, sizeof(s->ls));
    *(uint32_t *)(s->tx_hdr + 8) = OFFSET(s->tx_buf);
    *(uint32_t *)(s->rx_hdr + 8) = OFFSET(s->rx_buf);
    s->ls[0] = 0x8ff00000u | OFFSET(s->tx_hdr + 4); /* bit 28 clear: no whitening of the hardware's */
    s->ls[1] = 11u << 20;
    s->ls[2] = (0xffu << 20) | OFFSET(s->rx_hdr + 4);
    s->ls[5] = is_tx ? 0x0c000000u : 0x08000000u;
    s->ls[9] = 0x555555u;
    s->ls[10] = 0xffu;
    s->ls[12] = aa;
    uint8_t *b = (uint8_t *)s->sch;
    s->sch[0] = 0x00100000u;
    b[2] = (uint8_t)((b[2] & ~0x50u) | (is_tx ? 0x10u : 0x40u));
    s->sch[1] = OFFSET(s->ls);
    s->sch[4] = 0x00100000u;
    s->sch[5] = ((chan & 0x7fu) << 8) | 0x7fu;
    s->sch[6] = 0x18000000u;
    s->sch[2] = start;
    s->sch[11] = start;
    s->sch[12] = end;
    *(uint16_t *)(b + 32) = 0xfe;
    b[53] = 5;
    s->is_tx = is_tx;
    s->chan = (uint8_t)chan;
    s->start = start;
    s->end = end;
}

static int queue_tx(const br_radio_tx_req_t *r)
{
    struct slot *s = take_slot();
    if (!s) {
        return -1;
    }
    uint32_t air = r->anchor_us - r->lead_us;
    uint32_t start = air - lead_us;
    uint32_t end = air + (10u + r->tx_len) * 8u;
    common(s, r->access_addr, true, r->chan_1mhz, start, end);
    if (r->crc_preset_set) {
        s->ls[9] = r->crc_preset & 0x00ffffffu;
    }
    s->tx_buf[16] = r->tx_hdr;
    s->tx_buf[17] = r->tx_len;
    memcpy(s->tx_buf + 18, r->tx_payload, r->tx_len);
    *(uint16_t *)s->tx_hdr = (uint16_t)(r->tx_len << 3);
    s->sch[7] = 0x000f0001u;
    s->tag = r->slot_tag;
    s->anchor = r->anchor_us;
    s->chain = 0;
    s->state = PENDING;
    last_queued = s;
    return 0;
}

static int queue_rx(const br_radio_rx_req_t *r)
{
    struct slot *s = take_slot();
    if (!s) {
        return -1;
    }
    uint32_t air = r->anchor_us - rx_early_us; /* open early, as br_c6_radio.c's BR_RX_EARLY_US, rxearly= */
    uint32_t start = air - lead_us;
    uint32_t floor = r->id_only ? id_min_us : 500u;
    uint32_t dur = r->max_duration_us > floor ? r->max_duration_us : floor;
    uint32_t end = r->anchor_us + dur;
    common(s, r->access_addr, false, r->chan_1mhz, start, end);
    memset(s->rx_buf, 0, sizeof(s->rx_buf));
    *(uint32_t *)(s->rx_buf + 12) = 0x00ffffffu;
    uint32_t search = end - start + 32u;
    s->sch[7] = (0x000fu << 16) | (search > 0xffffu ? 0xffffu : search);
    s->id_only = r->id_only;
    s->tag = r->slot_tag;
    s->anchor = r->anchor_us;
    s->chain = 0;
    s->state = PENDING;
    last_queued = s;
    return 0;
}

/* The RX slot's buffer to the engine, br_c6_radio.c's recycle callback's report. */
static void rx_report(struct slot *s, bool skipped)
{
    br_radio_rx_ind_t ind;
    static uint8_t copy[256];
    memset(&ind, 0, sizeof(ind));
    ind.skipped = skipped;
    ind.rssi_dbm = -127;
    if (!skipped && *(const uint32_t *)(s->rx_buf + 28) != 0u) {
        ind.sync_matched = true;
        ind.rssi_dbm = (int8_t)s->rx_buf[15];
        ind.rx_timestamp_us = *(const uint32_t *)(s->rx_buf + 16);
        ind.rx_hdr = s->rx_buf[28];
        ind.rx_len = s->rx_buf[29];
        memcpy(copy, s->rx_buf + 30, ind.rx_len);
        ind.raw_payload = copy;
        ind.raw_len = ind.rx_len;
        st.rx_sync++;
        if (br_engine_get_state(engine) >= BR_STATE_NEW_CONN_POLL && st.conn_told++ < 16u) {
            drv_say("brinq: conn rx ch %u, %d us from the anchor, rssi %d, aa %08x, hdr %02x len %u: %02x %02x %02x %02x "
                    "%02x %02x %02x %02x\n",
                    s->chan, (int)(ind.rx_timestamp_us - s->anchor), ind.rssi_dbm, (unsigned)s->ls[12], ind.rx_hdr,
                    ind.rx_len, s->rx_buf[30], s->rx_buf[31], s->rx_buf[32], s->rx_buf[33], s->rx_buf[34],
                    s->rx_buf[35], s->rx_buf[36], s->rx_buf[37]);
        }
    }
    st.rx_done++;
    s->state = FREE;
    br_engine_on_rx_done(engine, s->tag, &ind);
}

static void finish(struct slot *s, bool skipped)
{
    if (s->is_tx) {
        st.tx_done++;
        s->state = FREE;
        br_engine_on_tx_done(engine, s->tag, skipped);
    } else {
        rx_report(s, skipped);
    }
}

static uint32_t pending_count(void)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < SLOTS; i++) {
        n += slots[i].state == PENDING;
    }
    return n;
}

/* The scheduler's turn: the running item collected once its end has passed, the next handed over. */
static void service(void)
{
    if (running) {
        /*
         * Ended: its end has passed, or, for an RX, the bytes after the access address have come, so that an ID's
         * answer is acted on in time; the scheduler's bit 3 of 0x600a130c does not say an RX item has ended.
         */
        bool caught = !running->is_tx && *(volatile uint32_t *)(running->rx_buf + 28) != 0u;
        if (!caught && before(running->end + (running->is_tx ? 0u : SETTLE_US)) > 0) {
            return;
        }
        if (caught) {
            ets_delay_us(running->id_only ? early_us : conn_wait_us);
        }
        struct slot *s = running;
        running = 0;
        if (!s->chain && (REG(CUR_ITEM) & 0x80000000u)) {
            REG(PHY_STOP) = 1;
        }
        if (s->chain) {
            running = s->chain; /* already the scheduler's, after the TX */
            s->chain = 0;
            finish(s, false);
            return;
        }
        REG(INT_CLR) = 0xffffffffu;
        REG(INT1_CLR) = 0xffffffffu;
        finish(s, false);
    }
    struct slot *next = 0;
    for (uint32_t i = 0; i < SLOTS; i++) {
        struct slot *s = &slots[i];
        if (s->state == PENDING && (!next || (int32_t)(s->start - next->start) < 0)) {
            next = s;
        }
    }
    if (!next) {
        return;
    }
    if (before(next->start) < (int32_t)MIN_AHEAD_US) {
        st.late++;
        if (next->chain) {
            struct slot *r = next->chain;
            next->chain = 0;
            finish(next, true);
            finish(r, true);
            return;
        }
        if (st.late <= 8u) {
            drv_say("brinq: late %s ch %u by %d us, anchor %x, %u pending\n", next->is_tx ? "tx" : "rx", next->chan,
                    (int)-before(next->start), (unsigned)next->anchor, (unsigned)pending_count());
        }
        finish(next, true);
        return;
    }
    next->state = RUNNING;
    running = next;
    if (next->chain) {
        next->chain->state = RUNNING;
        next->sch[0] = 0x00100000u | OFFSET(next->chain->sch);
    }
    REG(INT_CLR) = 0xffffffffu;
    REG(INT1_CLR) = 0xffffffffu;
    REG(PHY_STOP) = 1;
    REG(FIRST_ITEM) = OFFSET(next->sch);
    sched_run();
}

/* ---- the engine's platform ---- */

static int op_tx(void *ctx, const br_radio_tx_req_t *tx)
{
    (void)ctx;
    return queue_tx(tx);
}

static int op_rx(void *ctx, const br_radio_rx_req_t *rx)
{
    (void)ctx;
    return queue_rx(rx);
}

static int op_tx_rx(void *ctx, const br_radio_tx_req_t *tx, const br_radio_rx_req_t *rx)
{
    (void)ctx;
    if (queue_tx(tx) != 0) {
        return -1;
    }
    struct slot *t = last_queued;
    if (queue_rx(rx) != 0) {
        return -1;
    }
    if (chain_pairs) {
        t->chain = last_queued;
    }
    return 0;
}

static void op_cancel(void *ctx)
{
    (void)ctx;
    REG(PHY_STOP) = 1;
    running = 0;
    for (uint32_t i = 0; i < SLOTS; i++) {
        slots[i].state = FREE;
    }
}

static void op_caps(void *ctx, br_radio_caps_t *out)
{
    (void)ctx;
    out->sched_lead_us = lead_us + 150u;
    out->max_pipelined_slots = SLOTS;
    out->supports_gauss_scale = false;
}

static void op_gauss(void *ctx, bool enable)
{
    (void)ctx;
    (void)enable;
}

/* ---- the link manager, radio/lmp/, above the engine ---- */

static btc_lmp_t lmp;
static bool early_setup; /* earlysetup=: LMP_setup_complete before pairing */
static uint8_t peer_slots = 1; /* slots=: the longest packet the peer may send, 1 or 3 */
static bool lmp_on;

static void vendor(uint8_t sub, const uint8_t *data, uint8_t len)
{
    uint8_t cmd[4 + 7 + 40];
    cmd[0] = 0x01;
    cmd[1] = (uint8_t)(BR_HCI_OP_VENDOR_BRC6 & 0xffu);
    cmd[2] = (uint8_t)(BR_HCI_OP_VENDOR_BRC6 >> 8);
    cmd[3] = (uint8_t)(7u + len);
    cmd[4] = BR_VENDOR_MAGIC_0;
    cmd[5] = BR_VENDOR_MAGIC_1;
    cmd[6] = BR_VENDOR_MAGIC_2;
    cmd[7] = BR_VENDOR_MAGIC_3;
    cmd[8] = sub;
    cmd[9] = 0x00; /* the ACL handle, 0x0b00 */
    cmd[10] = 0x0b;
    memcpy(cmd + 11, data, len);
    br_engine_hci_from_host(engine, cmd, (uint16_t)(11u + len));
}

static void lmp_send(void *ctx, const uint8_t *pdu, uint8_t len)
{
    (void)ctx;
    uint8_t b[1 + 17];
    b[0] = len;
    memcpy(b + 1, pdu, len);
    drv_say("brinq: LMP out op %u%s, %u bytes: %02x %02x %02x\n", pdu[0] >> 1,
            (pdu[0] >> 1) == 127u ? " ext" : "", len, len > 1 ? pdu[1] : 0, len > 2 ? pdu[2] : 0, len > 3 ? pdu[3] : 0);
    vendor(BR_VS_SEND_LMP, b, (uint8_t)(1u + len));
}

static void lmp_start_enc(void *ctx, const uint8_t en_rand[16], const uint8_t kc_prime[16])
{
    (void)ctx;
    uint8_t b[32];
    memcpy(b, en_rand, 16);
    memcpy(b + 16, kc_prime, 16);
    drv_say("brinq: LMP starts encryption\n");
    vendor(BR_VS_START_ENC, b, 32);
}

static void lmp_random(void *ctx, uint8_t *out, size_t len)
{
    (void)ctx;
    drv_random(out, len);
}

static void lmp_name(void *ctx, const char *name)
{
    (void)ctx;
    drv_say("brinq: the peer's name is \"%s\"\n", name);
}

static void lmp_key(void *ctx, const uint8_t peer[6], const uint8_t key[16])
{
    (void)ctx;
    (void)key;
    drv_say("brinq: a link key with %02x:%02x:%02x:%02x:%02x:%02x\n", peer[5], peer[4], peer[3], peer[2], peer[1],
            peer[0]);
}

static void lmp_done(void *ctx, bool ok, uint8_t err)
{
    (void)ctx;
    drv_say("brinq: LMP setup %s, reason %02x\n", ok ? "done" : "failed", err);
    if (ok) {
        a2dp_sink_link_up();
    }
}

static void lmp_slots(void *ctx, uint8_t n, uint8_t why, uint8_t err)
{
    (void)ctx;
    drv_say("brinq: the peer lets us %u slots (why %u, err %02x)\n", n, why, err);
    vendor(BR_VS_SET_TX_SLOTS, &n, 1);
}

static const btc_lmp_ops_t lmp_ops = {
    .send_lmp = lmp_send,
    .start_encryption = lmp_start_enc,
    .random_bytes = lmp_random,
    .on_remote_name = lmp_name,
    .on_link_key = lmp_key,
    .on_setup_done = lmp_done,
    .on_peer_max_slots = lmp_slots,
};

/* ---- A2DP's sink, radio/a2dp/, on the link: its frames out through a queue the main loop empties ---- */

#define ACL_QUEUE 8u
static struct {
    uint16_t len;
    uint8_t h4[5 + 672];
} acl_q[ACL_QUEUE];
static uint32_t acl_head, acl_tail;
static volatile uint32_t sbc_frames_seen; /* what the decoder, still to come, will take */

static bool a2dp_send(void *ctx, const uint8_t *frame, uint16_t len)
{
    (void)ctx;
    if (acl_tail - acl_head >= ACL_QUEUE || len > 672u) {
        return false;
    }
    uint8_t *h = acl_q[acl_tail % ACL_QUEUE].h4;
    h[0] = 0x02;
    h[1] = 0x00; /* the ACL handle, 0x0b00 */
    h[2] = 0x0b;
    h[3] = (uint8_t)len;
    h[4] = (uint8_t)(len >> 8);
    memcpy(h + 5, frame, len);
    acl_q[acl_tail % ACL_QUEUE].len = (uint16_t)(5u + len);
    acl_tail++;
    return true;
}

static void a2dp_log(void *ctx, const char *line)
{
    (void)ctx;
    drv_say("a2dp: %s\n", line);
}

/* A run of consecutive SBC frames kept for the check of the decoder, see check_audio. */
#define CHECK_FRAMES 8u
static uint8_t check_buf[CHECK_FRAMES][128];
static uint16_t check_len[CHECK_FRAMES];
static uint32_t check_n;
static bool check_want;

static void a2dp_media(void *ctx, const uint8_t *sbc, uint16_t len, uint8_t count)
{
    (void)ctx;
    sbc_frames_seen += count;
    uint16_t off = 0;
    for (uint8_t i = 0; i < count && check_want && check_n < CHECK_FRAMES; i++) {
        if (off + 4u > len || sbc[off] != 0x9c) {
            break;
        }
        sbc_params_t p = { (sbc_freq_t)(sbc[off + 1] >> 6), (uint8_t)(4u * (((sbc[off + 1] >> 4) & 3u) + 1u)),
                           (sbc_mode_t)((sbc[off + 1] >> 2) & 3u), (sbc_alloc_t)((sbc[off + 1] >> 1) & 1u), 8,
                           sbc[off + 2] };
        uint16_t fl = sbc_frame_length(&p);
        if (fl > sizeof(check_buf[0]) || off + fl > len) {
            break;
        }
        memcpy(check_buf[check_n], sbc + off, fl);
        check_len[check_n++] = fl;
        off = (uint16_t)(off + fl);
    }
    if (check_n == CHECK_FRAMES) {
        check_want = false;
    }
}

/* Goertzel's power of a tone of hz in n samples at rate, of the left channel of interleaved stereo. */
static float goertzel(const int16_t *pcm, uint32_t n, uint32_t rate, float c)
{
    (void)rate;
    float s1 = 0, s2 = 0;
    for (uint32_t i = 0; i < n; i++) {
        float s0 = (float)pcm[2u * i] + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return s1 * s1 + s2 * s2 - c * s1 * s2;
}

/* The kept frames decoded and told: the decoder's time, the left channel's RMS, and its power at 440 Hz, the
 * test tone's, against 1 kHz's. 2 cos(2 pi f / 48000) for each, computed beforehand: the C6 has no cos. */
static void check_audio(void)
{
    static sbc_dec_t dec;
    static int16_t pcm[CHECK_FRAMES * 128u * 2u];
    sbc_dec_init(&dec);
    uint32_t n = 0;
    uint64_t t0 = osi_now_us();
    for (uint32_t i = 0; i < check_n; i++) {
        sbc_params_t p;
        if (sbc_decode_frame(&dec, check_buf[i], check_len[i], pcm + 2u * n, 128u, &p) != 0u) { /* bytes taken */
            n += (uint32_t)p.blocks * 8u;
        }
    }
    uint32_t us = (uint32_t)(osi_now_us() - t0);
    uint64_t sq = 0;
    for (uint32_t i = 256; i < n; i++) { /* past the first two frames, while the filter fills */
        sq += (uint64_t)((int32_t)pcm[2u * i] * pcm[2u * i]);
    }
    uint32_t rms = 0;
    uint64_t m = n > 256u ? sq / (n - 256u) : 0;
    while ((uint64_t)(rms + 1u) * (rms + 1u) <= m) {
        rms++;
    }
    float p440 = goertzel(pcm + 512, n > 256u ? n - 256u : 0, 48000, 1.9966836f); /* 2 cos(2 pi 440 / 48000) */
    float p1k = goertzel(pcm + 512, n > 256u ? n - 256u : 0, 48000, 1.9828897f); /* 2 cos(2 pi 1000 / 48000) */
    int ratio = p1k > 0.0f ? (int)(p440 / p1k) : -1;
    uint32_t crossings = 0;
    for (uint32_t i = 257; i < n; i++) {
        crossings += (pcm[2u * i] >= 0) != (pcm[2u * i - 2u] >= 0);
    }
    uint32_t hz = n > 256u ? crossings * 48000u / 2u / (n - 256u) : 0; /* from the zero crossings */
    drv_say("brinq: decoded %u frames, %u samples in %u us; left RMS %u, %u Hz by its zero crossings; "
            "440 Hz over 1 kHz: %d\n",
            (unsigned)check_n, (unsigned)n, (unsigned)us, (unsigned)rms, (unsigned)hz, ratio);
    check_n = 0;
}

static const struct a2dp_sink_ops a2dp_ops = { .send = a2dp_send, .log = a2dp_log, .media = a2dp_media };

static bool repage;      /* the last page failed: page again */
static uint32_t pages, conns;

static void op_hci(void *ctx, const uint8_t *h4, uint16_t len)
{
    (void)ctx;
    if (len >= 4 && h4[0] == 0x04 && h4[1] == 0x03) {
        if (h4[3] == 0) {
            conns++;
            uint8_t own[6], peer[6];
            br_engine_get_bdaddr(engine, own);
            memcpy(peer, h4 + 6, 6);
            btc_lmp_init(&lmp, &lmp_ops, own, "rvuos speaker", "0000");
            btc_lmp_start(&lmp, peer, BTC_LMP_GOAL_CONNECT);
            lmp.early_setup_complete = early_setup;
            lmp.peer_slots_we_take = peer_slots;
            lmp_on = true;
        } else {
            repage = true;
        }
    }
    if (len >= 3 && h4[0] == 0x04 && (h4[1] == 0x02 || h4[1] == 0x22 || h4[1] == 0x2f) && len >= 10) {
        const uint8_t *a = h4 + 4;
        drv_say("brinq: inquiry result %02x:%02x:%02x:%02x:%02x:%02x (event %02x)\n", a[5], a[4], a[3], a[2], a[1],
                a[0], h4[1]);
        return;
    }
    if (len >= 13 && h4[0] == 0x04 && h4[1] == 0xff && h4[7] == BR_VSEVT_LMP_RX) {
        drv_say("brinq: LMP in op %u, %u bytes: %02x %02x %02x %02x\n", h4[11] >> 1, h4[10], len > 12 ? h4[12] : 0,
                len > 13 ? h4[13] : 0, len > 14 ? h4[14] : 0, len > 15 ? h4[15] : 0);
        if (lmp_on) {
            btc_lmp_on_pdu(&lmp, h4 + 11, h4[10]);
        }
        return;
    }
    if (len >= 11 && h4[0] == 0x04 && h4[1] == 0xff && h4[7] == BR_VSEVT_ENC_STATE) {
        drv_say("brinq: encryption status %02x, %s\n", h4[10], len > 11 && h4[11] ? "on" : "off");
        if (lmp_on) {
            btc_lmp_on_encryption_state(&lmp, h4[10], len > 11 && h4[11]);
        }
        return;
    }
    if (len >= 6 && h4[0] == 0x04 && h4[1] == 0x0e && h4[4] == 0x31 && h4[5] == 0xfc) {
        if (len > 6 && h4[6] != 0) {
            drv_say("brinq: vendor command refused: %02x\n", h4[6]);
        }
        return;
    }
    if (len >= 5 && h4[0] == 0x02) {
        a2dp_sink_on_frame(h4 + 5, (uint16_t)(len - 5u));
        return;
    }
    if (len >= 2 && h4[0] == 0x04 && h4[1] == 0x13) { /* number of completed packets */
        return;
    }
    if (len >= 4 && h4[0] == 0x04 && h4[1] == 0x05) {
        a2dp_sink_link_down();
        lmp_on = false;
        repage = true;
    }
    drv_say("brinq: HCI %02x %02x, %u bytes: %02x %02x %02x %02x %02x %02x\n", len > 0 ? h4[0] : 0,
            len > 1 ? h4[1] : 0, len, len > 3 ? h4[3] : 0, len > 4 ? h4[4] : 0, len > 5 ? h4[5] : 0,
            len > 6 ? h4[6] : 0, len > 7 ? h4[7] : 0, len > 8 ? h4[8] : 0);
}

static uint32_t op_now(void *ctx)
{
    (void)ctx;
    return now();
}

static void op_random(void *ctx, uint8_t *buf, uint16_t len)
{
    (void)ctx;
    drv_random(buf, len);
}

static void op_timer_start(void *ctx, uint32_t delay_us)
{
    (void)ctx;
    timer_at = now() + delay_us;
    timer_armed = true;
}

static void op_timer_stop(void *ctx)
{
    (void)ctx;
    timer_armed = false;
}

static void op_log(void *ctx, int level, const char *msg)
{
    (void)ctx;
    drv_say("brinq: engine %d: %s\n", level, msg);
}

static void op_trace(void *ctx, const br_trace_t *tr)
{
    (void)ctx;
    (void)tr;
}

static const br_platform_ops_t ops = {
    .schedule_tx = op_tx,
    .schedule_rx = op_rx,
    .schedule_tx_rx = op_tx_rx,
    .cancel_all = op_cancel,
    .radio_caps = op_caps,
    .set_gauss_bt05 = op_gauss,
    .hci_to_host = op_hci,
    .now_us = op_now,
    .random = op_random,
    .timer_start = op_timer_start,
    .timer_stop = op_timer_stop,
    .log = op_log,
    .trace = op_trace,
};

void drv_run(struct drv *d, struct self *own)
{
    (void)own;
    lead_us = config_number(d->conf, d->conf_len, "lead", 150);
    id_min_us = config_number(d->conf, d->conf_len, "id", 500);
    early_us = config_number(d->conf, d->conf_len, "early", 50);
    chain_pairs = config_number(d->conf, d->conf_len, "chain", 1) != 0u;
    rx_early_us = config_number(d->conf, d->conf_len, "rxearly", 50);
    conn_wait_us = config_number(d->conf, d->conf_len, "connwait", 380);
    early_setup = config_number(d->conf, d->conf_len, "earlysetup", 0) != 0u;
    peer_slots = (uint8_t)config_number(d->conf, d->conf_len, "slots", 1);
    br_rx_len_target = (uint8_t)config_number(d->conf, d->conf_len, "rxlen", 46);
    uint32_t inq = config_number(d->conf, d->conf_len, "inq", 8);

    radio_up();
    uint32_t c0 = now();
    uint64_t t0 = osi_now_us();
    ets_delay_us(10000);
    drv_say("brinq: the link layer's clock moved %u in %u us; the engine takes %u of %u bytes\n",
            (unsigned)(now() - c0), (unsigned)(osi_now_us() - t0), (unsigned)br_engine_storage_size(),
            (unsigned)sizeof(engine_mem));
    drv_must("room for the engine", br_engine_storage_size() <= sizeof(engine_mem) ? ESP_OK : ESP_FAIL);
    engine = br_engine_init(engine_mem, sizeof(engine_mem), &ops, d->mac);
    drv_must("the engine's init", engine ? ESP_OK : ESP_FAIL);
    child_report(&d->c, DRV_LISTENING);
    uint8_t own_addr[6];
    br_engine_get_bdaddr(engine, own_addr);
    drv_say("brinq: our BD_ADDR %02x:%02x:%02x:%02x:%02x:%02x\n", own_addr[5], own_addr[4], own_addr[3], own_addr[2],
            own_addr[1], own_addr[0]);

    const uint8_t reset[] = { 0x01, 0x03, 0x0c, 0x00 };
    br_engine_hci_from_host(engine, reset, sizeof(reset));
    uint8_t peer[6];
    bool paging = config_mac(d->conf, d->conf_len, "page", peer);
    if (paging) {
        pages++;
        /* HCI_Create_Connection: the address lowest byte first, DM1 and DH1, R1, no clock offset, no role switch. */
        const uint8_t page[] = { 0x01, 0x05, 0x04, 0x0d, peer[5], peer[4], peer[3], peer[2], peer[1], peer[0],
                                 0x18, 0xcc, 0x01, 0x00, 0x00, 0x00, 0x00 };
        drv_say("brinq: page of %02x:%02x:%02x:%02x:%02x:%02x %s\n", peer[0], peer[1], peer[2], peer[3], peer[4],
                peer[5], br_engine_hci_from_host(engine, page, sizeof(page)) ? "taken" : "refused");
    } else {
        const uint8_t inquiry[] = { 0x01, 0x01, 0x04, 0x05, 0x33, 0x8b, 0x9e, (uint8_t)inq, 0x00 };
        drv_say("brinq: inquiry %s\n", br_engine_hci_from_host(engine, inquiry, sizeof(inquiry)) ? "taken" : "refused");
    }

    uint64_t told = osi_now_us(), lmp_tick = told, a2dp_tick = told, check_at = told;
    a2dp_sink_init(&a2dp_ops);
    for (;;) {
        child_answer(&d->c);
        if (d->leave) {
            break;
        }
        service();
        if (paging && repage && br_engine_get_state(engine) == BR_STATE_IDLE) {
            repage = false;
            pages++;
            const uint8_t again[] = { 0x01, 0x05, 0x04, 0x0d, peer[5], peer[4], peer[3], peer[2], peer[1], peer[0],
                                      0x18, 0xcc, 0x01, 0x00, 0x00, 0x00, 0x00 };
            br_engine_hci_from_host(engine, again, sizeof(again));
        }
        while (acl_head != acl_tail) {
            br_engine_hci_from_host(engine, acl_q[acl_head % ACL_QUEUE].h4, acl_q[acl_head % ACL_QUEUE].len);
            acl_head++;
        }
        if (!check_want && check_n == CHECK_FRAMES) {
            check_audio();
            check_at = osi_now_us();
        }
        if (a2dp_sink_streaming() && !check_want && check_n == 0 && osi_now_us() - check_at >= 2000000u) {
            check_want = true;
        }
        if (osi_now_us() - a2dp_tick >= 100000u) {
            a2dp_tick = osi_now_us();
            a2dp_sink_tick();
        }
        if (lmp_on && osi_now_us() - lmp_tick >= 500000u) {
            lmp_tick = osi_now_us();
            btc_lmp_on_tick(&lmp);
        }
        if (timer_armed && before(timer_at) <= 0) {
            timer_armed = false;
            br_engine_on_timer(engine);
        }
        if (osi_now_us() - told >= 1000000u) {
            told = osi_now_us();
            br_diag_stats_t ds;
            br_engine_get_stats(engine, &ds);
            if (br_engine_get_state(engine) == BR_STATE_CONNECTED) {
                struct a2dp_sink_stats as;
                a2dp_sink_stats(&as);
                drv_say("brinq: a2dp: frames in %u out %u, sdp %u, avdtp %u, media %u, sbc %u bad %u%s\n",
                        (unsigned)as.frames_in, (unsigned)as.frames_out, (unsigned)as.sdp_requests,
                        (unsigned)as.avdtp_cmds, (unsigned)as.media_packets, (unsigned)as.sbc_frames,
                        (unsigned)as.sbc_bad, a2dp_sink_streaming() ? ", streaming" : "");
                (void)sbc_frames_seen;
                drv_say("brinq: link: crc %u/%u, lmp in %u out %u, acks %u naks %u\n", (unsigned)ds.rx_crc_ok,
                        (unsigned)ds.rx_crc_err, (unsigned)ds.lmp_rx_cnt, (unsigned)ds.lmp_tx_cnt, (unsigned)ds.tx_acks,
                        (unsigned)ds.tx_naks);
            }
            if (a2dp_sink_streaming()) {
                drv_say("brinq: crc by type ok/err: DM1 %u/%u DH1 %u/%u DM3 %u/%u DH3 %u/%u DM5 %u/%u DH5 %u/%u\n",
                        (unsigned)br_rx_type_ok[3], (unsigned)br_rx_type_err[3], (unsigned)br_rx_type_ok[4],
                        (unsigned)br_rx_type_err[4], (unsigned)br_rx_type_ok[10], (unsigned)br_rx_type_err[10],
                        (unsigned)br_rx_type_ok[11], (unsigned)br_rx_type_err[11], (unsigned)br_rx_type_ok[14],
                        (unsigned)br_rx_type_err[14], (unsigned)br_rx_type_ok[15], (unsigned)br_rx_type_err[15]);
            }
            br_page_progress_t pp;
            br_engine_get_page_progress(engine, &pp);
            if (pp.id_answers) {
                drv_say("brinq: page: id answers %u, fhs queued %u, fhs taken %u, polls %u\n", pp.id_answers,
                        pp.fhs_tx, pp.fhs_acks, pp.polls_tx);
            }
            drv_say("brinq: pages %u connections %u; state %u; tx %u rx %u sync %u late %u busy %u; engine tx %u rx %u sync %u hec %u/%u\n",
                    (unsigned)pages, (unsigned)conns, (unsigned)br_engine_get_state(engine), (unsigned)st.tx_done, (unsigned)st.rx_done,
                    (unsigned)st.rx_sync, (unsigned)st.late, (unsigned)st.busy, (unsigned)ds.slots_tx,
                    (unsigned)ds.slots_rx, (unsigned)ds.rx_sync_ok, (unsigned)ds.rx_hec_ok,
                    (unsigned)ds.rx_hec_err);
        }
    }
    drv_radio_off();
    child_stop(&d->c, DRV_LEFT);
}
