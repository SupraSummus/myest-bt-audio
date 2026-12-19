/*
 * A BLE advertisement sent through the BT MAC's packet engine, btmac, with no link layer and no controller:
 * the first packet this driver sends with it, see hw/btbb.md, "The test's BLE engine, `btmac`".
 * What is known of btmac comes from Espressif's RF test firmware's disassembly, and none of it was run before this
 * program, so the run tries the open questions as variants, a name each, and a scanner tells which were heard:
 * - layout 0 puts the PDU's header and length at the buffer's start, layout 1 one byte later;
 * - start is the value written to 0x600a1200 before the start, 0x21 or 3, as the test firmware writes either.
 * Each variant advertises for secs= seconds, 4 by default, on channels 37, 38 and 39 every 30 ms,
 * as ADV_NONCONN_IND from a static random address whose lowest byte is the variant's number,
 * named "rvuos-L<layout>S<start>"; then the next, round again until the root task asks the program to leave.
 * Each second tells how many packets the engine started, how many it ended and how many it did not end in time,
 * and the status words of the last.
 *
 * With receive=1 it sends nothing and receives on channel 37 instead, windows of window= ms, 200 by default,
 * with each mode word of rxmodes= in turn, hexadecimal, 21,1,20,0 by default, and tells what each window caught.
 * With probe=1 it sends one packet a time on channel 37 with mode 3 and times it, with each of a list of btmac's
 * words given other low bytes in turn, to find the word that sets the length.
 * With clk=2 the modem's clocks are set as the RF test firmware sets them for BLE, see hw/rftest.md.
 *
 * Run it with make radio PROG=bleadv RADIO_CONFIG=file from this repository,
 * while the computer's adapter scans: bluetoothctl scan le.
 */

#include <stdint.h>

#include "btbb.h"
#include "devices.h"
#include "drv.h"
#include "osi.h"
#include "rvuos.h"
#include "wifi/conf.h"

DRV_PROGRAM("the BLE advertisement", 0);

#define REG(addr) (*(volatile uint32_t *)(addr))

/*
 * The modem's clocks and resets of BLE, ESP-IDF v5.5's modem_clock.c, BLE_CLOCK_DEPS,
 * the bits from soc/esp32c6/include/modem/modem_syscon_struct.h and modem_lpcon_struct.h.
 */
#define MODEM_SYSCON_CLK_CONF  (MODEM_SYSCON_BASE + 0x04u)
#define MODEM_SYSCON_RST_CONF  (MODEM_SYSCON_BASE + 0x10u)
#define MODEM_SYSCON_CLK_CONF1 (MODEM_SYSCON_BASE + 0x14u)
#define MODEM_LPCON_CLK_CONF   (MODEM_LPCON_BASE + 0x18u)
#define CLK_ETM_EN           (1u << 22)
#define CLK_MODEM_SEC_ECB_EN (1u << 25)
#define CLK_MODEM_SEC_CCM_EN (1u << 26)
#define CLK_MODEM_SEC_BAH_EN (1u << 27)
#define CLK_MODEM_SEC_APB_EN (1u << 28)
#define CLK_MODEM_SEC_EN     (1u << 29)
#define CLK_BLE_TIMER_EN     (1u << 30)
#define CLK_BT_APB_EN        (1u << 17)
#define CLK_BT_EN            (1u << 18)
#define CLK_COEX_EN          (1u << 1)
#define RST_BTMAC_APB        (1u << 15)
#define RST_BTMAC            (1u << 16)

/* btmac's words, hw/btbb.md's table; the names are this file's, from the roles the test firmware suggests. */
#define BTMAC_START     0x600a1000u
#define BTMAC_ABORT     0x600a1010u
#define BTMAC_TXED      0x600a1100u
#define BTMAC_DONE_ACK  0x600a110cu
#define BTMAC_DONE      0x600a1110u
#define BTMAC_TX_STATUS 0x600a113cu
#define BTMAC_MODE      0x600a1200u
#define BTMAC_RF_CHAN   0x600a1508u
#define BTMAC_POWER     0x600a150cu
#define BTMAC_PHY       0x600a1510u
#define BTMAC_PHY_TIME  0x600a1514u
#define BTMAC_1518      0x600a1518u
#define BTMAC_AA_LOW    0x600a151cu
#define BTMAC_AA_HIGH   0x600a1524u
#define BTMAC_152C      0x600a152cu
#define BTMAC_1530      0x600a1530u
#define BTMAC_1534      0x600a1534u
#define BTMAC_1538      0x600a1538u
#define BTMAC_CRC_INIT  0x600a153cu
#define BTMAC_WHITEN    0x600a1554u
#define BTMAC_IDLE      0x600a1550u
#define BTMAC_TX_PTR    0x600a1830u
#define BTMAC_RX_PTR    0x600a1834u
#define BTMAC_RXED      0x600a1130u
#define BTMAC_RX_BAD    0x600a1134u
#define BTMAC_1548      0x600a1548u
#define BB_CUR_RX_INFO  0x600a20b0u

#define ADV_AA       0x8e89bed6u /* the advertising channels' access address, Core v5.4, Vol 6, Part B, 2.1.2 */
#define ADV_CRC_INIT 0x555555u   /* their CRC's initial value, Vol 6, Part B, 3.1.1 */
#define DONE_WAIT_US 2000u

struct variant {
    uint8_t layout;
    uint8_t start;
};

static const struct variant variants[] = { { 0, 0x21 }, { 0, 0x03 }, { 1, 0x21 }, { 1, 0x03 } };
#define VARIANTS (sizeof(variants) / sizeof(variants[0]))

static uint8_t tx[64] __attribute__((aligned(4)));
static uint8_t rx[300] __attribute__((aligned(4)));
static int up;

static uint32_t started, ended, late;
static uint32_t last_ack, last_status, last_txed;
static uint32_t took_min = 0xffffffffu, took_max; /* microseconds from the start to the end, of the packets that ended */

void drv_radio_off(void)
{
    if (up) {
        up = 0;
        REG(BTMAC_ABORT) = 1;
        drv_phy_off();
    }
}

static void clocks_on(void)
{
    REG(MODEM_SYSCON_CLK_CONF) |= CLK_ETM_EN | CLK_MODEM_SEC_ECB_EN | CLK_MODEM_SEC_CCM_EN | CLK_MODEM_SEC_BAH_EN |
                                  CLK_MODEM_SEC_APB_EN | CLK_MODEM_SEC_EN | CLK_BLE_TIMER_EN;
    REG(MODEM_SYSCON_CLK_CONF1) |= CLK_BT_EN | CLK_BT_APB_EN;
    REG(MODEM_LPCON_CLK_CONF) |= CLK_COEX_EN;
    REG(MODEM_SYSCON_RST_CONF) |= RST_BTMAC_APB | RST_BTMAC;
    REG(MODEM_SYSCON_RST_CONF) &= ~(RST_BTMAC_APB | RST_BTMAC);
}

/* The RF channel, in MHz above 2402, of BLE's advertising channel index 37, 38 or 39, Vol 6, Part B, 1.4.1. */
static uint32_t adv_mhz(uint32_t index)
{
    return index == 37u ? 0u : index == 38u ? 24u : 78u;
}

/* The PDU of a variant into tx: ADV_NONCONN_IND, AdvA, the flags and the name; its length in bytes is returned. */
static uint32_t pdu(const uint8_t *mac, uint32_t number, const struct variant *v)
{
    static const char hex[] = "0123456789abcdef";
    char name[] = "rvuos-L0S00";
    name[7] = (char)('0' + v->layout);
    name[9] = hex[v->start >> 4];
    name[10] = hex[v->start & 0xfu];
    uint32_t at = v->layout;
    for (uint32_t i = 0; i < at; i++) {
        tx[i] = 0;
    }
    uint8_t *p = tx + at + 2u;
    /* AdvA, lowest byte first, a static random address: its two highest bits set, Vol 6, Part B, 1.3.2.1. */
    p[0] = (uint8_t)number;
    for (uint32_t i = 1; i < 6; i++) {
        p[i] = mac[6u - i];
    }
    p[5] |= 0xc0u;
    p += 6;
    *p++ = 2;
    *p++ = 0x01; /* flags */
    *p++ = 0x06; /* LE General Discoverable, BR/EDR not supported */
    *p++ = (uint8_t)(sizeof(name) - 1u + 1u);
    *p++ = 0x09; /* complete local name */
    for (uint32_t i = 0; i + 1u < sizeof(name); i++) {
        *p++ = (uint8_t)name[i];
    }
    uint32_t payload = (uint32_t)(p - (tx + at + 2u));
    tx[at] = 0x42u; /* ADV_NONCONN_IND, 0x2, with TxAdd set: the address is random */
    tx[at + 1u] = (uint8_t)payload;
    return at + 2u + payload;
}

static void setup(uint32_t index)
{
    if (REG(BTMAC_IDLE) != 0u) {
        REG(BTMAC_ABORT) = 1;
        ets_delay_us(50);
    }
    REG(BTMAC_RF_CHAN) = adv_mhz(index);
    REG(BTMAC_POWER) = 15;
    REG(BTMAC_PHY) = 0;
    REG(BTMAC_PHY_TIME) = 0;
    REG(BTMAC_1518) = 0x000300ffu;
    REG(BTMAC_AA_LOW) = (ADV_AA & 0x00ffffffu) << 8;
    REG(BTMAC_AA_HIGH) = (REG(BTMAC_AA_HIGH) & ~0xffu) | (ADV_AA >> 24);
    REG(BTMAC_152C) = 0;
    REG(BTMAC_1530) = 1;
    REG(BTMAC_1534) = 0x103;
    REG(BTMAC_1538) = 0x65b;
    REG(BTMAC_CRC_INIT) = ADV_CRC_INIT;
    REG(BTMAC_WHITEN) = index | 0x40u;
    REG(BTMAC_TX_PTR) = (uint32_t)(uintptr_t)tx;
    REG(BTMAC_RX_PTR) = (uint32_t)(uintptr_t)rx;
}

static void send(uint32_t index, const struct variant *v)
{
    setup(index);
    REG(BTMAC_DONE) = 0;
    REG(BTMAC_TXED) = 0;
    REG(BTMAC_MODE) = v->start;
    uint64_t at = osi_now_us();
    REG(BTMAC_START) = 1;
    started++;
    uint64_t until = at + DONE_WAIT_US;
    while (REG(BTMAC_DONE) != 1u) {
        if (osi_now_us() > until) {
            late++;
            REG(BTMAC_ABORT) = 1;
            return;
        }
    }
    uint32_t took = (uint32_t)(osi_now_us() - at);
    took_min = took < took_min ? took : took_min;
    took_max = took > took_max ? took : took_max;
    ended++;
    last_ack = REG(BTMAC_DONE_ACK);
    last_status = REG(BTMAC_TX_STATUS);
    last_txed = REG(BTMAC_TXED);
    REG(BTMAC_DONE_ACK) = 0;
    REG(BTMAC_DONE) = 0;
    REG(BTMAC_TXED) = 0;
}

/*
 * A receive on channel index with the mode word mode, up to window microseconds:
 * what the engine reports, and the buffer's first bytes where it moved from the 0x55 it was filled with.
 */
static void receive(uint32_t index, uint32_t mode, uint32_t window)
{
    for (uint32_t i = 0; i < sizeof(rx); i++) {
        rx[i] = 0x55;
    }
    setup(index);
    REG(BTMAC_DONE) = 0;
    REG(BTMAC_TXED) = 0;
    REG(BTMAC_RXED) = 0;
    REG(BTMAC_MODE) = mode;
    uint64_t at = osi_now_us();
    REG(BTMAC_START) = 1;
    uint32_t done;
    while ((done = REG(BTMAC_DONE)) != 1u && osi_now_us() - at < window) {
    }
    uint32_t took = (uint32_t)(osi_now_us() - at);
    uint32_t rxed = REG(BTMAC_RXED), bad = REG(BTMAC_RX_BAD), w1548 = REG(BTMAC_1548), info = REG(BB_CUR_RX_INFO);
    uint32_t ack = REG(BTMAC_DONE_ACK), txed = REG(BTMAC_TXED);
    if (done != 1u) {
        REG(BTMAC_ABORT) = 1;
    }
    uint32_t moved = 0;
    for (uint32_t i = 0; i < sizeof(rx); i++) {
        moved += rx[i] != 0x55u;
    }
    drv_say("bleadv: rx ch %u mode %x: done %u after %u us, 1130 %x 1134 %x 1548 %x info %x 110c %x 1100 %x, "
            "%u bytes moved: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
            (unsigned)index, (unsigned)mode, (unsigned)done, (unsigned)took, (unsigned)rxed, (unsigned)bad,
            (unsigned)w1548, (unsigned)info, (unsigned)ack, (unsigned)txed, (unsigned)moved, rx[0], rx[1], rx[2],
            rx[3], rx[4], rx[5], rx[6], rx[7], rx[8], rx[9], rx[10], rx[11]);
    REG(BTMAC_DONE_ACK) = 0;
    REG(BTMAC_DONE) = 0;
    REG(BTMAC_TXED) = 0;
    REG(BTMAC_RXED) = 0;
}

/* The receive's mode words to try, rxmodes=, hexadecimal, comma-separated, each a window in turn. */
static uint32_t parse_modes(const struct drv *d, uint32_t *modes, uint32_t most)
{
    static const char key[] = "rxmodes=";
    const char *c = d->conf, *end = d->conf + d->conf_len;
    uint32_t n = 0;
    for (; c + sizeof(key) - 1 <= end; c++) {
        uint32_t k = 0;
        while (k + 1 < sizeof(key) && c[k] == key[k]) {
            k++;
        }
        if (k + 1 < sizeof(key) || (c != d->conf && c[-1] != '\n')) {
            continue;
        }
        c += k;
        uint32_t v = 0, digits = 0;
        for (; c < end && *c != '\n'; c++) {
            uint32_t h = *c >= '0' && *c <= '9' ? (uint32_t)(*c - '0') : *c >= 'a' && *c <= 'f' ? (uint32_t)(*c - 'a' + 10) : 16u;
            if (h < 16u) {
                v = v << 4 | h;
                digits++;
            } else if (*c == ',' && digits && n < most) {
                modes[n++] = v;
                v = digits = 0;
            }
        }
        if (digits && n < most) {
            modes[n++] = v;
        }
        break;
    }
    return n;
}

/* One packet with mode 3 on channel 37: the microseconds from the start to the end, or 0 if it did not end. */
static uint32_t timed(void)
{
    REG(BTMAC_DONE) = 0;
    REG(BTMAC_TXED) = 0;
    REG(BTMAC_MODE) = 3;
    uint64_t at = osi_now_us();
    REG(BTMAC_START) = 1;
    while (REG(BTMAC_DONE) != 1u) {
        if (osi_now_us() - at > DONE_WAIT_US) {
            REG(BTMAC_ABORT) = 1;
            return 0;
        }
    }
    uint32_t took = (uint32_t)(osi_now_us() - at);
    REG(BTMAC_DONE_ACK) = 0;
    REG(BTMAC_DONE) = 0;
    REG(BTMAC_TXED) = 0;
    ets_delay_us(500);
    return took;
}

/*
 * Which word sets the packet's length: each of btmac's set-up words, and those beside them, written with other low
 * bytes in turn, and the packet's time told against the baseline's; the word is put back after.
 */
static void probe_run(struct drv *d)
{
    static const uint32_t words[] = { 0x600a1504u, 0x600a1518u, 0x600a1520u, 0x600a1528u, 0x600a152cu, 0x600a1530u,
                                      0x600a1534u, 0x600a1538u, 0x600a1540u, 0x600a1544u, 0x600a154cu, 0x600a1558u,
                                      0x600a155cu, 0x600a1560u };
    static const uint32_t values[] = { 0x00u, 0x10u, 0x20u, 0x40u };
    pdu(d->mac, 0, &variants[1]);
    setup(37);
    uint32_t base = timed();
    drv_say("bleadv: probe baseline %u us\n", (unsigned)base);
    for (uint32_t w = 0; w < sizeof(words) / sizeof(words[0]); w++) {
        child_answer(&d->c);
        if (d->leave) {
            return;
        }
        uint32_t was = REG(words[w]);
        uint32_t t[4];
        for (uint32_t v = 0; v < 4; v++) {
            setup(37);
            REG(words[w]) = (was & ~0xffu) | values[v];
            t[v] = timed();
            REG(words[w]) = was;
        }
        drv_say("bleadv: probe %x (was %x): low byte 0 %u us, 0x10 %u, 0x20 %u, 0x40 %u\n", (unsigned)words[w],
                (unsigned)was, (unsigned)t[0], (unsigned)t[1], (unsigned)t[2], (unsigned)t[3]);
    }
}

static void receive_run(struct drv *d)
{
    uint32_t modes[8];
    uint32_t count = parse_modes(d, modes, 8);
    if (count == 0) {
        modes[0] = 0x21;
        modes[1] = 0x01;
        modes[2] = 0x20;
        modes[3] = 0x00;
        count = 4;
    }
    uint32_t window = config_number(d->conf, d->conf_len, "window", 200) * 1000u;
    uint32_t round = 0;
    for (;;) {
        child_answer(&d->c);
        if (d->leave) {
            break;
        }
        receive(37, modes[round % count], window);
        round++;
    }
}

void drv_run(struct drv *d, struct self *own)
{
    (void)own;
    uint32_t secs = config_number(d->conf, d->conf_len, "secs", 4);
    drv_must("secs= of 1 to 60", secs >= 1u && secs <= 60u ? ESP_OK : ESP_FAIL);

    clocks_on();
    drv_wifi_clock_enable();
    drv_phy_on();
    btbb_init();
    up = 1;
    if (config_number(d->conf, d->conf_len, "clk", 0) == 2u) {
        /* The RF test firmware's clocks for BLE, phy_set_clk_conf(2), see hw/rftest.md. */
        REG(MODEM_SYSCON_CLK_CONF) = 0;
        REG(MODEM_SYSCON_CLK_CONF1) = 0x00076000u;
        drv_say("bleadv: the modem's clocks as the RF test's for BLE\n");
    }
    drv_say("bleadv: btmac idle word %x, mode %x, start %x\n", (unsigned)REG(BTMAC_IDLE),
            (unsigned)REG(BTMAC_MODE), (unsigned)REG(BTMAC_START));
    child_report(&d->c, DRV_LISTENING);
    if (config_number(d->conf, d->conf_len, "probe", 0) != 0u) {
        probe_run(d);
        drv_radio_off();
        child_stop(&d->c, DRV_LEFT);
    }
    if (config_number(d->conf, d->conf_len, "receive", 0) != 0u) {
        receive_run(d);
        drv_radio_off();
        child_stop(&d->c, DRV_LEFT);
    }

    uint32_t number = 0;
    uint64_t now = osi_now_us();
    uint64_t told = now, switched = now, event = now;
    pdu(d->mac, number, &variants[0]);
    drv_say("bleadv: variant %u, layout %u, start %x\n", (unsigned)number, variants[0].layout, variants[0].start);
    for (;;) {
        child_answer(&d->c);
        if (d->leave) {
            break;
        }
        now = osi_now_us();
        if (now - switched >= (uint64_t)secs * 1000000u) {
            switched = now;
            number = (number + 1u) % VARIANTS;
            pdu(d->mac, number, &variants[number]);
            drv_say("bleadv: variant %u, layout %u, start %x\n", (unsigned)number, variants[number].layout,
                    variants[number].start);
        }
        if (now - event >= 30000u) {
            event = now;
            for (uint32_t index = 37; index <= 39; index++) {
                send(index, &variants[number]);
                ets_delay_us(300);
            }
        }
        if (now - told >= 1000000u) {
            told = now;
            drv_say("bleadv: started %u ended %u late %u, %u to %u us; last 110c %x 113c %x 1100 %x\n",
                    (unsigned)started, (unsigned)ended, (unsigned)late, (unsigned)took_min, (unsigned)took_max,
                    (unsigned)last_ack, (unsigned)last_status, (unsigned)last_txed);
        }
        ets_delay_us(1000);
    }
    drv_radio_off();
    drv_say("bleadv: %u packets started, %u ended; the radio is off\n", (unsigned)started, (unsigned)ended);
    child_stop(&d->c, DRV_LEFT);
}
