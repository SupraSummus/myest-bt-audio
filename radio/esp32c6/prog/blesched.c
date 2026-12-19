/*
 * A BLE advertisement through the scheduler in hardware, as Espressif's controller sends packets,
 * see hw/btsched.md: an item and its link state in RAM, the item's offset written to 0x600a18fc,
 * and the scheduler started, as the controller's DTM does, with no controller.
 * The registers come up as r_ble_phy_init_registers brings them, and the item's words are br_c6_radio.c's.
 *
 * Each adv event, every 30 ms, sends ADV_NONCONN_IND named "rvuos-sched" on channels 37, 38 and 39 in turn,
 * one item a channel, and waits for the scheduler to end it; each second tells what the hardware showed.
 * With swwhite=1, the default, the PDU's CRC and whitening are computed here and the hardware's whitening is off,
 * the access address the advertising channels', so that what goes out is right whatever the hardware's own does;
 * with swwhite=0 the hardware whitens, with the channel's index in item word 5's low 7 bits, a hypothesis.
 * With receive=1 it sends nothing and receives on channel 37 instead, windows of window= ticks, 20000 by default,
 * with search= in item word 7, 0x000f0001 by default as the DTM's, and tells what the RX buffer caught.
 * lead= is how many us before the item's start it is handed over, 1000 by default.
 *
 * Run it with make radio PROG=blesched RADIO_CONFIG=file from this repository,
 * while the computer's adapter scans: bluetoothctl scan le.
 */

#include <stdint.h>

#include "btbb.h"
#include "devices.h"
#include "drv.h"
#include "osi.h"
#include "rvuos.h"
#include "wifi/conf.h"

DRV_PROGRAM("the BLE scheduler", 0);

#define REG(addr) (*(volatile uint32_t *)(addr))

/* The modem's clocks and resets of BLE, as prog/bleadv.c's. */
#define MODEM_SYSCON_CLK_CONF  (MODEM_SYSCON_BASE + 0x04u)
#define MODEM_SYSCON_RST_CONF  (MODEM_SYSCON_BASE + 0x10u)
#define MODEM_SYSCON_CLK_CONF1 (MODEM_SYSCON_BASE + 0x14u)
#define MODEM_LPCON_CLK_CONF   (MODEM_LPCON_BASE + 0x18u)

/* The scheduler's words, hw/btsched.md. */
#define SCHED_START   0x600a1028u
#define PHY_STOP      0x600a102cu
#define INT_ENA       0x600a1304u
#define INT_CLR       0x600a1308u
#define INT_ST        0x600a130cu
#define INT1_ENA      0x600a1314u
#define INT1_CLR      0x600a1318u
#define INT1_ST       0x600a131cu
#define ITEM_BASE     0x600a1844u
#define FIRST_ITEM    0x600a18fcu
#define CUR_ITEM      0x600a1900u
#define NEXT_ITEM     0x600a1904u
#define LL_CLOCK      0x600a1924u
#define LL_CLOCK_CONF 0x600a1928u
#define SRAM_BASE     0x40800000u
#define OFFSET(p)     ((uint32_t)(uintptr_t)(p) & 0x000fffffu)

#define ADV_AA 0x8e89bed6u

/* An item, its link state, the TX descriptor and buffer, as br_c6_radio.c lays them out. */
static uint32_t sch[18] __attribute__((aligned(8)));
static uint32_t ls[30] __attribute__((aligned(8)));
static uint8_t tx_hdr[16] __attribute__((aligned(8)));
static uint8_t tx_buf[288] __attribute__((aligned(8)));
static uint8_t rx_hdr[16] __attribute__((aligned(8)));
static uint8_t rx_buf[304] __attribute__((aligned(8)));
static uint8_t scratch[128] __attribute__((aligned(8))); /* what 0x600a18a0 points into, the controller's env + 0x30 */

static int up;
static uint32_t sent, ended, late, skipped;
static uint32_t last_st, last_st1, last_cur, last_w10, last_b55, took_min = 0xffffffffu, took_max;

void drv_radio_off(void)
{
    if (up) {
        up = 0;
        REG(PHY_STOP) = 1;
        drv_phy_off();
    }
}

static void clocks_on(void)
{
    REG(MODEM_SYSCON_CLK_CONF) |= (1u << 22) | (0x1fu << 25) | (1u << 30); /* ETM, modem security, BLE timer */
    REG(MODEM_SYSCON_CLK_CONF1) |= (1u << 17) | (1u << 18);                 /* BT APB, BT */
    REG(MODEM_LPCON_CLK_CONF) |= 1u << 1;                                    /* coexistence */
    REG(MODEM_SYSCON_RST_CONF) |= (1u << 15) | (1u << 16) | (1u << 30);      /* BT MAC APB, BT MAC, BLE timer */
    REG(MODEM_SYSCON_RST_CONF) &= ~((1u << 15) | (1u << 16) | (1u << 30));
}

static void field(uint32_t addr, uint32_t clear, uint32_t set)
{
    REG(addr) = (REG(addr) & ~clear) | set;
}

/* r_ble_phy_init_registers' writes, in its order, without the resolving list, the baseband's hook and the ETM. */
static void init_registers(void)
{
    REG(0x600a1ff0u) = 0;
    REG(0x600a1ff0u) = 1;
    REG(INT_ENA) &= 0x20000u;
    REG(INT_CLR) = 0xffffffffu;
    REG(0x600a1538u) = 0x65bu;
    REG(ITEM_BASE) = SRAM_BASE;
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
    field(0x600a1950u, 0x000000ffu, 0x04u);
    field(0x600a1950u, 0x0000ff00u, 0x0300u);
    field(0x600a1950u, 0x00ff0000u, 0x440000u);
    field(0x600a1954u, 0x000000ffu, 0x04u);
    field(0x600a1954u, 0x0000ff00u, 0x0400u);
    field(0x600a1954u, 0x00ff0000u, 0x0f0000u);
    field(0x600a1954u, 0xff000000u, 0x0a000000u);
    field(0x600a195cu, 0x000000ffu, 0x04u);
    field(0x600a195cu, 0x0000ff00u, 0x0300u);
    field(0x600a195cu, 0x00ff0000u, 0x040000u);
    field(0x600a195cu, 0xff000000u, 0x04000000u);
    field(0x600a1958u, 0x000000ffu, 0x04u);
    field(0x600a1958u, 0x0000ff00u, 0x0300u);
    field(0x600a1958u, 0x00ff0000u, 0x040000u);
    field(0x600a1958u, 0xff000000u, 0x04000000u);
    field(0x600a1858u, 0xffff0000u, 0x000f0000u);
    field(0x600a194cu, 0x0000000fu, 0x0au);
    field(0x600a1908u, 0x000000ffu, 0x14u);
    field(0x600a1908u, 0x0000ff00u, 0x2300u);
    field(0x600a191cu, 0x000000ffu, 0x01u);
    REG(0x600a1034u) = 1;
    REG(0x600a1038u) = 1;
    field(LL_CLOCK_CONF, 0x0000000fu, 0x4u);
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
}

/* The three clocks, each read twice 100 us apart: the link layer's, the RTC timer's and the BLE timer's. */
#define RTC_TIMER_NOW 0x600ae058u
#define BLE_TIMER_CAP 0x600a84f4u
#define BLE_TIMER_VAL 0x600a8524u
#define ETM_SET       0x600a8804u
#define ETM_CLR       0x600a8808u
#define LPCON_LP_TIMER (MODEM_LPCON_BASE + 0x04u)
#define LPCON_CLK      (MODEM_LPCON_BASE + 0x18u)
#define LPCON_RST      (MODEM_LPCON_BASE + 0x24u)

static uint32_t ble_timer_now(void)
{
    REG(BLE_TIMER_VAL) = 0;
    REG(BLE_TIMER_CAP) = 1;
    ets_delay_us(2);
    return REG(BLE_TIMER_VAL);
}

static void clocks_tell(const char *step)
{
    uint32_t ll = REG(LL_CLOCK), rtc = REG(RTC_TIMER_NOW), ble = ble_timer_now();
    ets_delay_us(100);
    uint32_t ll2 = REG(LL_CLOCK), rtc2 = REG(RTC_TIMER_NOW), ble2 = ble_timer_now();
    drv_say("blesched: %s: LL %x +%u, RTC %x +%u, BLE timer %x +%u\n", step, (unsigned)ll2, (unsigned)(ll2 - ll),
            (unsigned)rtc2, (unsigned)(rtc2 - rtc), (unsigned)ble2, (unsigned)(ble2 - ble));
}

static uint32_t clock_moves(void)
{
    uint32_t a = REG(LL_CLOCK);
    ets_delay_us(100);
    return REG(LL_CLOCK) - a;
}

/*
 * The link layer's clock started, step by step, each told:
 * the LP timer's clock from the main crystal, as ESP-IDF's modem_clock_select_lp_clock_source for BT;
 * the RTC timer as r_hal_timer_init starts it; the BLE timer as ble_hw_rst_ble_timer_init, with 39, a hypothesis
 * for 1 us of 40 MHz; then the link layer's clock loaded from the BLE timer's compare through the ETM, as
 * ble_hw_rst_lc_timer_restore does, and else as r_ble_lll_rfmgmt_enable does.
 */
static void clock_start(uint32_t lpdiv, uint32_t bletdiv)
{
    clocks_tell("cold");
    drv_say("blesched: syscon clk %x conf1 %x power %x force %x; lpcon lp_timer %x clk %x force %x power %x\n",
            (unsigned)REG(MODEM_SYSCON_CLK_CONF), (unsigned)REG(MODEM_SYSCON_CLK_CONF1),
            (unsigned)REG(MODEM_SYSCON_BASE + 0x0cu), (unsigned)REG(MODEM_SYSCON_BASE + 0x08u),
            (unsigned)REG(MODEM_LPCON_BASE + 0x04u), (unsigned)REG(MODEM_LPCON_BASE + 0x18u),
            (unsigned)REG(MODEM_LPCON_BASE + 0x1cu), (unsigned)REG(MODEM_LPCON_BASE + 0x20u));
    REG(LPCON_LP_TIMER) = 0x4u | (lpdiv << 4);
    REG(LPCON_CLK) |= 1u << 3;
    REG(LPCON_RST) |= 1u << 3;
    REG(LPCON_RST) &= ~(1u << 3);
    clocks_tell("LP timer's clock from the crystal");
    REG(0x600ae048u) = 0;
    REG(0x600ae004u) = 1;
    REG(0x600ae008u) = 1;
    REG(0x600ae014u) = 0xffffffffu;
    REG(0x600ae030u) = 0xffffffffu;
    REG(0x600ae000u) = 1;
    REG(0x600ae010u) = 2;
    clocks_tell("RTC timer's init");
    REG(0x600a84e4u) = 1;
    REG(0x600a84ecu) = 1;
    REG(0x600a8518u) = 3;
    REG(0x600a8514u) = 0;
    REG(0x600a851cu) = bletdiv | 0x20000u;
    clocks_tell("BLE timer's init");
    if (clock_moves() == 0u) {
        uint32_t now = ble_timer_now();
        REG(0x600a8520u) = now + 0x1eu;
        REG(0x600a851cu) |= 0x20000u;
        REG(0x600a8534u) = 0;
        REG(0x600a192cu) = 0x1000u;
        REG(LL_CLOCK_CONF) |= 0x80000000u;
        REG(ETM_CLR) = 0x200u;
        REG(ETM_SET) = 0x200u;
        ets_delay_us(200);
        clocks_tell("loaded from the BLE timer");
    }
    if (clock_moves() == 0u) {
        /* rftest_open_clk's: every clock of the modem on, and forced on. */
        REG(MODEM_SYSCON_BASE + 0x0cu) = 0xffffffffu;
        REG(MODEM_SYSCON_BASE + 0x08u) = 0xffffffffu;
        REG(MODEM_LPCON_BASE + 0x18u) = 0xffffffffu;
        REG(MODEM_LPCON_BASE + 0x1cu) = 0xffffffffu;
        REG(MODEM_LPCON_BASE + 0x20u) = 0xffffffffu;
        REG(LL_CLOCK_CONF) |= 0x80000000u;
        ets_delay_us(200);
        clocks_tell("every modem clock forced on");
    }
    if (clock_moves() == 0u) {
        REG(0x600ae040u) = 0x10000u;
        REG(ETM_CLR) = 0x20u;
        REG(ETM_SET) = 0x10u;
        REG(0x600a192cu) = 0x1000u;
        REG(LL_CLOCK_CONF) |= 0x80000000u;
        REG(0x600ae01cu) = 0;
        REG(0x600ae03cu) = 0x10000u;
        ets_delay_us(200);
        clocks_tell("as the RF's enable");
    }
}

/* r_ble_lll_sched_run's writes: the interrupts' enables, then the start. */
static void sched_run(void)
{
    REG(INT1_ENA) |= 0x8u;
    REG(INT_ENA) |= 0x200000u | 0x10000000u | 0x8000000u | 0x8000u;
    REG(INT1_ENA) |= 0x100u | 0x80u;
    REG(INT_ENA) |= 0x8u;
    REG(SCHED_START) = 1;
}

/* BLE's CRC-24 over data, from init, as it goes on the air: Vol 6, Part B, 3.1.1. */
static uint32_t crc24(const uint8_t *data, uint32_t len, uint32_t init)
{
    uint32_t crc = init;
    for (uint32_t i = 0; i < len; i++) {
        uint8_t byte = data[i];
        for (uint32_t b = 0; b < 8; b++) {
            uint32_t bit = ((crc >> 23) ^ (byte >> b)) & 1u;
            crc = (crc << 1) & 0xffffffu;
            if (bit) {
                crc ^= 0x00065bu;
            }
        }
    }
    return crc;
}

/* BLE's whitening of data in place, the LFSR x^7 + x^4 + 1 from the channel's index: Vol 6, Part B, 3.2. */
static void whiten(uint8_t *data, uint32_t len, uint32_t index)
{
    uint8_t lfsr = (uint8_t)(0x40u | index); /* position 0 is 1, positions 1 to 6 the index, high bit first */
    uint8_t r = 0;
    for (uint32_t i = 0; i < 7; i++) {
        r |= (uint8_t)(((lfsr >> (6u - i)) & 1u) << i);
    }
    for (uint32_t i = 0; i < len; i++) {
        uint8_t out = 0;
        for (uint32_t b = 0; b < 8; b++) {
            uint8_t w = r & 1u;
            out |= (uint8_t)((((data[i] >> b) & 1u) ^ w) << b);
            r >>= 1;
            if (w) {
                r ^= 0x44u; /* x^7 + x^4 + 1, the bit that left fed back at positions 6 and 2 */
            }
        }
        data[i] = out;
    }
}

static uint32_t pdu(uint8_t *p, const uint8_t *mac)
{
    static const char name[] = "rvuos-sched";
    uint32_t n = 0;
    p[n++] = 0x42; /* ADV_NONCONN_IND, TxAdd */
    p[n++] = 0;
    p[n++] = 0x5a; /* AdvA, a static random address */
    for (uint32_t i = 1; i < 6; i++) {
        p[n++] = mac[6u - i];
    }
    p[n - 1] |= 0xc0u;
    p[n++] = 2;
    p[n++] = 0x01;
    p[n++] = 0x06;
    p[n++] = (uint8_t)(sizeof(name));
    p[n++] = 0x09;
    for (uint32_t i = 0; i + 1u < sizeof(name); i++) {
        p[n++] = (uint8_t)name[i];
    }
    p[1] = (uint8_t)(n - 2u);
    return n;
}

static uint32_t adv_mhz(uint32_t index)
{
    return index == 37u ? 0u : index == 38u ? 24u : 78u;
}

/* The item of one advertisement on channel index, to start at start. */
static void build(const uint8_t *mac, uint32_t index, uint32_t start, int swwhite)
{
    uint8_t p[40];
    uint32_t n = pdu(p, mac);
    uint32_t air;
    for (uint32_t i = 0; i < sizeof(ls) / 4u; i++) {
        ls[i] = 0;
    }
    for (uint32_t i = 0; i < sizeof(sch) / 4u; i++) {
        sch[i] = 0;
    }
    if (swwhite) {
        /* The whole PDU and its CRC, whitened here, go as the hardware's "header", "length" and payload. */
        uint32_t crc = crc24(p, n, 0x555555u);
        p[n++] = (uint8_t)crc;
        p[n++] = (uint8_t)(crc >> 8);
        p[n++] = (uint8_t)(crc >> 16);
        whiten(p, n, index);
        tx_buf[16] = p[0];
        tx_buf[17] = p[1];
        for (uint32_t i = 2; i < n; i++) {
            tx_buf[18u + i - 2u] = p[i];
        }
        air = n - 2u;
        ls[0] = 0x8ff00000u | OFFSET(tx_hdr + 4);
    } else {
        tx_buf[16] = p[0];
        tx_buf[17] = p[1];
        for (uint32_t i = 2; i < n; i++) {
            tx_buf[18u + i - 2u] = p[i];
        }
        air = n - 2u;
        ls[0] = 0x9ff00000u | OFFSET(tx_hdr + 4);
    }
    *(uint16_t *)tx_hdr = (uint16_t)(air << 3);
    *(uint32_t *)(tx_hdr + 8) = OFFSET(tx_buf);
    *(uint32_t *)(rx_hdr + 8) = OFFSET(rx_buf);
    ls[1] = 11u << 20;
    ls[2] = (0xffu << 20) | OFFSET(rx_hdr + 4);
    ls[5] = 0x0c000000u;
    ls[9] = 0x555555u;
    ls[10] = 0xffu;
    ls[12] = ADV_AA;

    uint8_t *b = (uint8_t *)sch;
    sch[0] = 0x00100000u;
    b[2] = (uint8_t)((b[2] & ~0x50u) | 0x10u);
    sch[1] = OFFSET(ls);
    sch[4] = 0x00100000u;
    sch[5] = (adv_mhz(index) << 8) | (swwhite ? 0x7fu : index);
    sch[6] = 0x18000000u;
    sch[7] = 0x000f0001u;
    sch[2] = start;
    sch[11] = start;
    sch[12] = start + 200u + (10u + n) * 8u;
    *(uint16_t *)(b + 32) = 0xfe;
    b[53] = 5;
}

/* The RX item of a window on channel index, from start for window ticks, with search in item word 7. */
static void build_rx(uint32_t index, uint32_t start, uint32_t window, uint32_t search)
{
    for (uint32_t i = 0; i < sizeof(ls) / 4u; i++) {
        ls[i] = 0;
    }
    for (uint32_t i = 0; i < sizeof(sch) / 4u; i++) {
        sch[i] = 0;
    }
    for (uint32_t i = 0; i < sizeof(rx_buf); i++) {
        rx_buf[i] = 0;
    }
    *(uint32_t *)(rx_buf + 12) = 0x00ffffffu;
    *(uint32_t *)(rx_hdr + 8) = OFFSET(rx_buf);
    *(uint32_t *)(tx_hdr + 8) = OFFSET(tx_buf);
    ls[0] = 0x9ff00000u | OFFSET(tx_hdr + 4);
    ls[1] = 11u << 20;
    ls[2] = (0xffu << 20) | OFFSET(rx_hdr + 4);
    ls[5] = 0x08000000u;
    ls[9] = 0x555555u;
    ls[10] = 0xffu;
    ls[11] = 0;
    ls[12] = ADV_AA;
    uint8_t *b = (uint8_t *)sch;
    sch[0] = 0x00100000u;
    b[2] = (uint8_t)((b[2] & ~0x50u) | 0x40u);
    sch[1] = OFFSET(ls);
    sch[4] = 0x00100000u;
    sch[5] = (adv_mhz(index) << 8) | index;
    sch[6] = 0x18000000u;
    sch[7] = search;
    sch[2] = start;
    sch[11] = start;
    sch[12] = start + window;
    *(uint16_t *)(b + 32) = 0xfe;
    b[53] = 5;
}

/* One item handed over and waited for; whether it ended. */
static uint32_t wait_us = 5000u;

static int run_item(void)
{
    REG(INT_CLR) = 0xffffffffu;
    REG(INT1_CLR) = 0xffffffffu;
    REG(PHY_STOP) = 1;
    REG(FIRST_ITEM) = OFFSET(sch);
    sched_run();
    sent++;
    uint32_t at = REG(LL_CLOCK);
    uint64_t until = osi_now_us() + wait_us;
    for (;;) {
        uint32_t st = REG(INT_ST);
        if (st & 0x8u) {
            uint32_t took = REG(LL_CLOCK) - at;
            took_min = took < took_min ? took : took_min;
            took_max = took > took_max ? took : took_max;
            ended++;
            break;
        }
        if (osi_now_us() > until) {
            late++;
            break;
        }
    }
    last_st = REG(INT_ST);
    last_st1 = REG(INT1_ST);
    last_cur = REG(CUR_ITEM);
    last_w10 = sch[10];
    last_b55 = ((uint8_t *)sch)[55];
    if (last_b55 & 2u) {
        skipped++;
    }
    REG(INT_CLR) = 0xffffffffu;
    REG(INT1_CLR) = 0xffffffffu;
    return (last_st & 0x8u) != 0u;
}

void drv_run(struct drv *d, struct self *own)
{
    (void)own;
    int swwhite = (int)config_number(d->conf, d->conf_len, "swwhite", 1);
    uint32_t lead = config_number(d->conf, d->conf_len, "lead", 1000);

    clocks_on();
    drv_wifi_clock_enable();
    drv_phy_on();
    btbb_init();
    up = 1;
    init_registers();
    REG(0x600a1030u) = 1; /* r_ble_phy_init's write after r_ble_phy_init_registers */
    clock_start(config_number(d->conf, d->conf_len, "lpdiv", 0), config_number(d->conf, d->conf_len, "bletdiv", 39));
    drv_say("blesched: items at %x, link state %x, TX descriptor %x; whitening %s\n", (unsigned)OFFSET(sch),
            (unsigned)OFFSET(ls), (unsigned)OFFSET(tx_hdr), swwhite ? "here" : "the hardware's");
    child_report(&d->c, DRV_LISTENING);

    if (config_number(d->conf, d->conf_len, "receive", 0) != 0u) {
        uint32_t window = config_number(d->conf, d->conf_len, "window", 20000);
        uint32_t search = config_number(d->conf, d->conf_len, "search", 0x000f0001u);
        uint32_t heard = 0, windows = 0, crc_ok = 0;
        wait_us = window + 5000u;
        uint64_t told_rx = osi_now_us();
        for (;;) {
            child_answer(&d->c);
            if (d->leave) {
                break;
            }
            build_rx(37, REG(LL_CLOCK) + lead, window, search);
            run_item();
            windows++;
            uint32_t status = *(uint32_t *)(rx_buf + 12);
            if (rx_buf[28] != 0 || rx_buf[29] != 0) {
                heard++;
                if ((status & 0xffu) == 0u) {
                    crc_ok++;
                }
                if (heard <= 12u) {
                    drv_say("blesched: rx status %x rssi %d stamp %x hdr %02x len %u: %02x %02x %02x %02x %02x %02x "
                            "%02x %02x %02x %02x %02x %02x\n",
                            (unsigned)status, (int)(int8_t)rx_buf[15], (unsigned)*(uint32_t *)(rx_buf + 16), rx_buf[28],
                            rx_buf[29], rx_buf[30], rx_buf[31], rx_buf[32], rx_buf[33], rx_buf[34], rx_buf[35],
                            rx_buf[36], rx_buf[37], rx_buf[38], rx_buf[39], rx_buf[40], rx_buf[41]);
                }
            }
            if (osi_now_us() - told_rx >= 1000000u) {
                told_rx = osi_now_us();
                drv_say("blesched: rx windows %u heard %u, status low byte 0 in %u; last status %x 130c %x w10 %x\n",
                        (unsigned)windows, (unsigned)heard, (unsigned)crc_ok, (unsigned)status, (unsigned)last_st,
                        (unsigned)last_w10);
            }
        }
        drv_radio_off();
        child_stop(&d->c, DRV_LEFT);
    }

    uint64_t told = osi_now_us(), event = told;
    for (;;) {
        child_answer(&d->c);
        if (d->leave) {
            break;
        }
        uint64_t now = osi_now_us();
        if (now - event >= 30000u) {
            event = now;
            for (uint32_t index = 37; index <= 39; index++) {
                build(d->mac, index, REG(LL_CLOCK) + lead, swwhite);
                run_item();
            }
        }
        if (now - told >= 1000000u) {
            told = now;
            drv_say("blesched: sent %u ended %u late %u skipped %u, %u to %u ticks; 130c %x 131c %x 1900 %x "
                    "w10 %x b55 %x clock %x\n",
                    (unsigned)sent, (unsigned)ended, (unsigned)late, (unsigned)skipped, (unsigned)took_min,
                    (unsigned)took_max, (unsigned)last_st, (unsigned)last_st1, (unsigned)last_cur,
                    (unsigned)last_w10, (unsigned)last_b55, (unsigned)REG(LL_CLOCK));
        }
        ets_delay_us(1000);
    }
    drv_radio_off();
    drv_say("blesched: %u items, %u ended; the radio is off\n", (unsigned)sent, (unsigned)ended);
    child_stop(&d->c, DRV_LEFT);
}
