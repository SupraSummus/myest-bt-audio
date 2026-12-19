/*
 * br_ll's radio on the ESP32-C6's BLE scheduler, see br_c6.h.
 * The items' layout is br_c6_radio.c's of esp32-p4-c6-le-audio, the bring-up libble_app.a's r_ble_phy_init,
 * and the times measured with prog/speaker.c, see radio/esp32c6/hw/btsched.md.
 */

#include "br_c6.h"

#include <stdbool.h>
#include <stdint.h>

#include "btbb.h"
#include "devices.h"
#include "drv.h"
#include "lib/libc.h"
#include "osi.h"

#define REG(addr) (*(volatile uint32_t *)(addr))

#define MODEM_SYSCON_CLK_CONF  (MODEM_SYSCON_BASE + 0x04u)
#define MODEM_SYSCON_RST_CONF  (MODEM_SYSCON_BASE + 0x10u)
#define MODEM_SYSCON_CLK_CONF1 (MODEM_SYSCON_BASE + 0x14u)
#define MODEM_LPCON_CLK_CONF   (MODEM_LPCON_BASE + 0x18u)

#define SCHED_START 0x600a1028u
#define PHY_STOP    0x600a102cu
#define INT_ENA     0x600a1304u
#define INT_CLR     0x600a1308u
#define INT1_ENA    0x600a1314u
#define INT1_CLR    0x600a1318u
#define FIRST_ITEM  0x600a18fcu
#define CUR_ITEM    0x600a1900u
#define LL_CLOCK    0x600a1924u
#define OFFSET(p)   ((uint32_t)(uintptr_t)(p) & 0x000fffffu)

/* The times, each measured, hw/btsched.md, "Basic Rate". */
#define ITEMS        8u
#define LEAD_US      150u /* an item starts this long before its air time */
#define RX_EARLY_US  50u  /* an RX opens this long before its anchor, br_c6_radio.c's BR_RX_EARLY_US */
#define RX_MIN_US    500u /* the shortest RX window: an ID's answer comes in either half of a slot */
#define SETTLE_US    40u  /* past an RX's end before its buffer is read, br_c6_radio.c's BR_RX_SETTLE_US */
#define ID_WAIT_US   50u  /* past an ID packet's arrival before its bytes are whole */
#define CAPTURE_EXTRA_US 100u /* past a capture's 8 us a byte before its bytes are whole */
#define MIN_AHEAD_US 30u  /* an item handed over later than this before its start is given up as late */

enum { FREE = 0, PENDING, RUNNING };

struct item {
    uint32_t sch[18];
    uint32_t ls[30];
    uint8_t tx_hdr[16];
    uint8_t rx_hdr[16];
    uint8_t tx_buf[288];
    uint8_t rx_buf[304];
    uint8_t state;
    bool is_tx;
    bool id_only; /* an RX that waits for an ID packet */
    bool caught;  /* an RX whose packet has come */
    uint32_t tag;
    uint32_t start; /* the item's start on the link layer's clock */
    uint32_t done;  /* when its buffer is read: past its end, or, once an RX has caught a packet, its capture */
    struct item *next; /* a TX's RX, which the scheduler runs after it through item word 0 */
} __attribute__((aligned(8)));

static struct item items[ITEMS];
static struct item *running; /* the scheduler's, with what follows it through next */
static br_engine_t *engine;
static uint32_t capture_us;  /* an RX's capture of a packet with our access code, see br_c6_attach */
static bool timer_armed;
static uint32_t timer_at;
static bool up;
static uint8_t scratch[128] __attribute__((aligned(8)));
static struct br_c6_stats st;

static uint32_t now(void)
{
    return REG(LL_CLOCK);
}

static int32_t before(uint32_t t)
{
    return (int32_t)(t - now());
}

/* ---- bring-up, r_ble_phy_init_registers as hw/btsched.md transcribes it ---- */

static void field(uint32_t addr, uint32_t clear, uint32_t set)
{
    REG(addr) = (REG(addr) & ~clear) | set;
}

void br_c6_up(void)
{
    REG(MODEM_SYSCON_CLK_CONF) |= (1u << 22) | (0x1fu << 25) | (1u << 30);
    REG(MODEM_SYSCON_CLK_CONF1) |= (1u << 17) | (1u << 18);
    REG(MODEM_LPCON_CLK_CONF) |= 1u << 1;
    REG(MODEM_SYSCON_RST_CONF) |= (1u << 15) | (1u << 16) | (1u << 30);
    REG(MODEM_SYSCON_RST_CONF) &= ~((1u << 15) | (1u << 16) | (1u << 30));
    drv_wifi_clock_enable();
    drv_phy_on();
    btbb_init();
    up = true;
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
    field(0x600a1950u, 0x00ffffffu, 0x00440304u);
    field(0x600a1954u, 0xffffffffu, 0x0a0f0404u);
    field(0x600a195cu, 0xffffffffu, 0x04040304u);
    field(0x600a1958u, 0xffffffffu, 0x04040304u);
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

void br_c6_off(void)
{
    if (up) {
        up = false;
        REG(PHY_STOP) = 1;
        drv_phy_off();
    }
}

/* ---- items ---- */

/* An item with the words TX and RX share, br_c6_radio.c's prep_common_ls and its item's; null if none is free. */
static struct item *queue(bool is_tx, uint32_t aa, uint32_t chan, uint32_t air, uint32_t end, uint32_t tag)
{
    struct item *it = 0;
    for (uint32_t i = 0; i < ITEMS && !it; i++) {
        it = items[i].state == FREE ? &items[i] : 0;
    }
    if (!it) {
        st.busy++;
        return 0;
    }
    uint32_t start = air - LEAD_US;
    memset(it->sch, 0, sizeof(it->sch));
    memset(it->ls, 0, sizeof(it->ls));
    *(uint32_t *)(it->tx_hdr + 8) = OFFSET(it->tx_buf);
    *(uint32_t *)(it->rx_hdr + 8) = OFFSET(it->rx_buf);
    it->ls[0] = 0x8ff00000u | OFFSET(it->tx_hdr + 4); /* bit 28 clear: no whitening of the hardware's */
    it->ls[1] = 11u << 20;
    it->ls[2] = (0xffu << 20) | OFFSET(it->rx_hdr + 4);
    it->ls[5] = is_tx ? 0x0c000000u : 0x08000000u;
    it->ls[9] = 0x555555u; /* the CRC's preset */
    it->ls[10] = 0xffu;
    it->ls[12] = aa;
    it->sch[0] = is_tx ? 0x00100000u : 0x00400000u; /* below bit 20, the next item's offset, see start */
    it->sch[1] = OFFSET(it->ls);
    it->sch[2] = start;
    it->sch[4] = 0x00100000u;
    it->sch[5] = ((chan & 0x7fu) << 8) | 0x7fu; /* the channel; 0x7f, no whitening's index */
    it->sch[6] = 0x18000000u;
    it->sch[11] = start;
    it->sch[12] = end;
    *(uint16_t *)((uint8_t *)it->sch + 32) = 0xfe;
    ((uint8_t *)it->sch)[53] = 5;
    it->is_tx = is_tx;
    it->id_only = false;
    it->caught = false;
    it->tag = tag;
    it->start = start;
    it->done = end + (is_tx ? 0u : SETTLE_US);
    it->next = 0;
    it->state = PENDING;
    return it;
}

static struct item *queue_tx(const br_radio_tx_req_t *r)
{
    uint32_t air = r->anchor_us - r->lead_us;
    struct item *it = queue(true, r->access_addr, r->chan_1mhz, air, air + (10u + r->tx_len) * 8u, r->slot_tag);
    if (it) {
        if (r->crc_preset_set) {
            it->ls[9] = r->crc_preset & 0x00ffffffu;
        }
        it->tx_buf[16] = r->tx_hdr;
        it->tx_buf[17] = r->tx_len;
        memcpy(it->tx_buf + 18, r->tx_payload, r->tx_len);
        *(uint16_t *)it->tx_hdr = (uint16_t)(r->tx_len << 3);
        it->sch[7] = 0x000f0001u;
    }
    return it;
}

static struct item *queue_rx(const br_radio_rx_req_t *r)
{
    uint32_t window = r->max_duration_us > RX_MIN_US ? r->max_duration_us : RX_MIN_US;
    uint32_t air = r->anchor_us - RX_EARLY_US;
    struct item *it = queue(false, r->access_addr, r->chan_1mhz, air, r->anchor_us + window, r->slot_tag);
    if (it) {
        memset(it->rx_buf, 0, sizeof(it->rx_buf));
        *(uint32_t *)(it->rx_buf + 12) = 0x00ffffffu;
        uint32_t search = it->sch[12] - it->start + 32u;
        it->sch[7] = (0x000fu << 16) | (search > 0xffffu ? 0xffffu : search);
        it->id_only = r->id_only;
    }
    return it;
}

/* An item told to the engine, and free again: a TX's end, an RX's buffer, br_c6_radio.c's recycle callback's. */
static void finish(struct item *it, bool skipped)
{
    it->state = FREE;
    if (it->is_tx) {
        st.tx++;
        br_engine_on_tx_done(engine, it->tag, skipped);
        return;
    }
    br_radio_rx_ind_t ind;
    static uint8_t copy[256]; /* the item may be queued again before the engine is done with its bytes */
    memset(&ind, 0, sizeof(ind));
    ind.skipped = skipped;
    ind.rssi_dbm = -127;
    if (!skipped && it->caught) {
        ind.sync_matched = true;
        ind.rssi_dbm = (int8_t)it->rx_buf[15];
        ind.rx_timestamp_us = *(const uint32_t *)(it->rx_buf + 16);
        ind.rx_hdr = it->rx_buf[28];
        ind.rx_len = it->rx_buf[29];
        memcpy(copy, it->rx_buf + 30, ind.rx_len);
        ind.raw_payload = copy;
        ind.raw_len = ind.rx_len;
        st.sync++;
    }
    st.rx++;
    br_engine_on_rx_done(engine, it->tag, &ind);
}

/*
 * Whether the running item has ended. An RX has caught a packet once the bytes past its access address appear,
 * as the scheduler's bit 3 of 0x600a130c does not say an RX has ended; it ends when the capture is whole,
 * soon for an ID, which has no bytes, or after its capture's length, however long its window was to be.
 */
static bool ended(struct item *it)
{
    if (!it->is_tx && !it->caught && *(volatile uint32_t *)(it->rx_buf + 28) != 0u) {
        it->caught = true;
        it->done = now() + (it->id_only ? ID_WAIT_US : capture_us);
    }
    return before(it->done) <= 0;
}

/* The earliest pending item, with what follows it, handed to the scheduler, or given up if it is too late. */
static void start_next(void)
{
    struct item *it = 0;
    for (uint32_t i = 0; i < ITEMS; i++) {
        struct item *c = &items[i];
        if (c->state == PENDING && (!it || (int32_t)(c->start - it->start) < 0)) {
            it = c;
        }
    }
    if (!it) {
        return;
    }
    if (before(it->start) < (int32_t)MIN_AHEAD_US) {
        if (st.late++ < 8u) {
            drv_say("br_c6: late %s by %d us\n", it->is_tx ? "tx" : "rx", (int)-before(it->start));
        }
        while (it) {
            struct item *next = it->next;
            finish(it, true);
            it = next;
        }
        return;
    }
    for (struct item *c = it; c; c = c->next) {
        c->state = RUNNING;
    }
    if (it->next) {
        it->sch[0] |= OFFSET(it->next->sch);
    }
    running = it;
    REG(INT_CLR) = 0xffffffffu;
    REG(INT1_CLR) = 0xffffffffu;
    REG(PHY_STOP) = 1;
    REG(FIRST_ITEM) = OFFSET(it->sch);
    REG(INT1_ENA) |= 0x8u;
    REG(INT_ENA) |= 0x200000u | 0x10000000u | 0x8000000u | 0x8000u;
    REG(INT1_ENA) |= 0x100u | 0x80u;
    REG(INT_ENA) |= 0x8u;
    REG(SCHED_START) = 1;
}

void br_c6_service(void)
{
    if (running && ended(running)) {
        struct item *it = running;
        running = it->next; /* the scheduler's already */
        if (!running) {
            if (REG(CUR_ITEM) & 0x80000000u) {
                REG(PHY_STOP) = 1;
            }
            REG(INT_CLR) = 0xffffffffu;
            REG(INT1_CLR) = 0xffffffffu;
        }
        finish(it, false);
    }
    if (!running) {
        start_next();
    }
    if (timer_armed && before(timer_at) <= 0) {
        timer_armed = false;
        br_engine_on_timer(engine);
    }
}

void br_c6_stats(struct br_c6_stats *out)
{
    *out = st;
}

/* ---- the engine's platform ---- */

static int op_tx(void *ctx, const br_radio_tx_req_t *tx)
{
    (void)ctx;
    return queue_tx(tx) ? 0 : -1;
}

static int op_rx(void *ctx, const br_radio_rx_req_t *rx)
{
    (void)ctx;
    return queue_rx(rx) ? 0 : -1;
}

static int op_tx_rx(void *ctx, const br_radio_tx_req_t *tx, const br_radio_rx_req_t *rx)
{
    (void)ctx;
    struct item *t = queue_tx(tx);
    struct item *r = t ? queue_rx(rx) : 0;
    if (!r) {
        if (t) {
            t->state = FREE;
        }
        return -1;
    }
    t->next = r; /* never the earliest by itself, as it starts after t */
    return 0;
}

static void op_cancel(void *ctx)
{
    (void)ctx;
    REG(PHY_STOP) = 1;
    running = 0;
    for (uint32_t i = 0; i < ITEMS; i++) {
        items[i].state = FREE;
    }
}

static void op_caps(void *ctx, br_radio_caps_t *out)
{
    (void)ctx;
    out->sched_lead_us = LEAD_US + 150u;
    out->max_pipelined_slots = ITEMS;
    out->supports_gauss_scale = false;
}

static void op_gauss(void *ctx, bool enable)
{
    (void)ctx;
    (void)enable;
}

static uint32_t op_now(void *ctx)
{
    (void)ctx;
    return now();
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

void br_c6_platform(br_platform_ops_t *ops)
{
    ops->schedule_tx = op_tx;
    ops->schedule_rx = op_rx;
    ops->schedule_tx_rx = op_tx_rx;
    ops->cancel_all = op_cancel;
    ops->radio_caps = op_caps;
    ops->set_gauss_bt05 = op_gauss;
    ops->now_us = op_now;
    ops->timer_start = op_timer_start;
    ops->timer_stop = op_timer_stop;
}

void br_c6_attach(br_engine_t *e)
{
    engine = e;
    /* The C6 captures the bytes its sync word's fifth byte says, (LAP >> 6) & 0xff, which the address is made to
     * hold, br_derive_c6_bdaddr; at 1 Mb/s, 8 us a byte. */
    uint8_t a[6];
    br_engine_get_bdaddr(e, a);
    uint32_t lap = (uint32_t)a[0] | (uint32_t)a[1] << 8 | (uint32_t)a[2] << 16;
    capture_us = ((lap >> 6) & 0xffu) * 8u + CAPTURE_EXTRA_US;
}
