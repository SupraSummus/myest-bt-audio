/*
 * Audio out through I2S to the DAC: see i2s.h.
 *
 * I2S is the master, in Philips' format, as the UDA1334A takes it with SF0 and SF1 low (DESIGN.md, "The DAC"):
 * 16-bit samples in 16-bit slots, two to a frame, the left while WS is low, each a bit after WS changes.
 * BCK is 32 times the rate, and the UDA1334A takes no MCLK, so only BCK's rate matters.
 * MCLK is PLL_F160M divided by N + b/a, which the two words of PCR that rvuos lends as BOOT_CAP_I2S_CLOCK hold,
 * and BCK is MCLK divided by M in I2S's own TX_CONF1, so N + b/a is 160 MHz / (32 M rate), or 5 MHz / (M rate).
 * The fraction runs as Espressif's ESP-IDF, hal/esp32c6's i2s_ll.h, i2s_ll_tx_set_mclk, lays it out,
 * z of a divisions by N + 1, x and y laying them out, through a small divider first,
 * which it says the hardware needs ("the double division issue").
 * The board ignores the fraction whose z is 1 and y 0, as at 48 kHz with M 8, 13 + 1/48,
 * dividing by N, or N + 1 with yn1, measured as hw/i2s.md says;
 * so M is the least even one from 4 whose fraction fits the fields and is none such,
 * which makes every rate of A2DP's SBC exact against the crystal, which the core's clock comes from too:
 * 48 kHz with M 6, 17 + 13/36, and 44.1 kHz with M 4, 28 + 152/441.
 * Register addresses and fields are those of ESP-IDF's soc/esp32c6's i2s_reg.h and pcr_reg.h.
 *
 * I2S has no buffer the CPU writes: the GDMA reads the ring into it in a loop, DMA_LOOP, which never ends.
 * Where the channel is comes from the clock, since the rate is exact: frame (now - start) * rate of the run is playing.
 * The ring holds frames [cleared, cleared + RING) of the run:
 * those below written are what i2s_write wrote, the rest silence, which the reader plays when it catches up;
 * clean keeps cleared GUARD frames behind the reader, zeroing what it played,
 * and the writer writes no closer to the reader than GUARD, ahead or behind,
 * which covers what the channel and I2S's FIFO have read ahead of the frame playing, and the start's few microseconds.
 */

#include "i2s.h"

#include <stdbool.h>
#include <stdint.h>

#include "devices.h"
#include "drv.h"
#include "esp.h"
#include "lib/libc.h"
#include "osi.h"
#include "rvuos.h"

#define REG(a) (*(volatile uint32_t *)(uintptr_t)(a))

/* I2S's transmitter. */
#define I2S_TX_CONF        (I2S_BASE + 0x24u)
#define I2S_TX_CONF1       (I2S_BASE + 0x2cu)
#define I2S_TX_TDM_CTRL    (I2S_BASE + 0x54u)
#define TX_RESET           (1u << 0)
#define TX_FIFO_RESET      (1u << 1)
#define TX_START           (1u << 2)
#define TX_UPDATE          (1u << 8) /* the configuration over to I2S's clock, cleared once taken */
#define TX_MONO_FST_VLD    (1u << 9)
#define TX_PCM_BYPASS      (1u << 12)
#define TX_LEFT_ALIGN      (1u << 15)
#define TX_TDM_EN          (1u << 19) /* the C6's standard modes run on its TDM transmitter, two slots */
#define TX_WS_WIDTH(n)     ((n) - 1u)
#define TX_BCK_DIV(n)      (((n) - 1u) << 7)
#define TX_BITS(n)         (((n) - 1u) << 13)
#define TX_HALF_BITS(n)    (((n) - 1u) << 18)
#define TX_CHAN_BITS(n)    (((n) - 1u) << 24)
#define TX_MSB_SHIFT       (1u << 29) /* Philips': the sample's first bit a BCK after WS changes */
#define TX_BCK_NO_DLY      (1u << 30)
#define TX_TDM_CHANS(n)    (((n) - 1u) << 16)
#define TX_TDM_CHAN01      0x3u
#define UPDATE_POLLS       1000u

/* I2S's transmit clock, PCR's I2S_TX_CLKM_CONF and I2S_TX_CLKM_DIV_CONF. */
#define CLKM_CONF          (I2S_CLOCK_BASE + 0x0u)
#define CLKM_DIV           (I2S_CLOCK_BASE + 0x4u)
#define CLKM_DIV_NUM(n)    ((n) << 12)
#define CLKM_PLL_F160M     (2u << 20)
#define CLKM_EN            (1u << 22)
#define DIV_Z(n)           (n)
#define DIV_Y(n)           ((n) << 9)
#define DIV_X(n)           ((n) << 18)
#define DIV_YN1            (1u << 27)
#define DIV_FRACTION_MAX   511u
#define DIV_NUM_MAX        255u
#define BCK_DIV_MAX        64u
#define BCK_SOURCE         5000000u /* PLL_F160M over 32, a frame's BCKs */

/*
 * The ring: the longest transfer the GDMA takes, 32736 bytes (rvuos's manual, "ESP32-C6", DMA), of 4-byte frames,
 * 170 ms at 48 kHz; the writer keeps I2S_LEAD_MS ahead of the reader, and GUARD frames off it.
 */
#define RING        8184u
#define GUARD       256u
#define I2S_LEAD_MS 100u

static int16_t ring[RING * 2u] __attribute__((aligned(4)));

static struct {
    uint32_t dma, rate, lead, on;
    uint32_t bck_div;         /* M */
    uint64_t start;           /* when I2S started, in osi_now_us's microseconds */
    uint64_t written;         /* the frame of the run the next write goes to */
    uint64_t cleared;         /* frames below it are silence in the ring */
    uint32_t wrote, dropped, underruns;
} o;

static uint32_t gcd(uint32_t a, uint32_t b)
{
    while (b != 0) { /* bounded by Euclid's steps, a few dozen for 32 bits */
        uint32_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

/* PCR's divider's fields for BCK_SOURCE / (m rate), N + b/a with b/a in lowest terms; false if they cannot hold it. */
static bool divider(uint32_t rate, uint32_t m, uint32_t *n, uint32_t *word)
{
    uint32_t den = m * rate, b = BCK_SOURCE % den, a = den;
    uint32_t g = gcd(a, b == 0 ? a : b);
    a /= g;
    b /= g;
    *n = BCK_SOURCE / den;
    if (*n < 2u || *n > DIV_NUM_MAX || (b != 0 && a > DIV_FRACTION_MAX)) {
        return false;
    }
    uint32_t x = 0, y = 0, z = 0, yn1 = 0;
    if (b != 0) {
        yn1 = 2u * b > a;
        z = yn1 ? a - b : b;
        x = a / z - 1u;
        y = a % z;
        if (z == 1u && y == 0u) {
            return false; /* ignored by the board, see above */
        }
    }
    *word = (yn1 ? DIV_YN1 : 0u) | DIV_X(x) | DIV_Y(y) | DIV_Z(z);
    return true;
}

/* The least even M from 4 whose divider is exact, and the clock set so; false if there is none. */
static bool clock(uint32_t rate)
{
    uint32_t n = 0, word = 0, m = 4u;
    while (m <= BCK_DIV_MAX && !divider(rate, m, &n, &word)) { /* bounded by BCK_DIV_MAX */
        m += 2u;
    }
    if (m > BCK_DIV_MAX) {
        return false;
    }
    o.bck_div = m;
    REG(CLKM_CONF) = CLKM_EN | CLKM_PLL_F160M | CLKM_DIV_NUM(2u);
    REG(CLKM_DIV) = DIV_Y(1u);
    REG(CLKM_DIV) = word;
    REG(CLKM_CONF) = CLKM_EN | CLKM_PLL_F160M | CLKM_DIV_NUM(n);
    return true;
}

/* The transmitter reset and set for Philips' format, 16-bit stereo, BCK MCLK / M, its configuration taken. */
static bool transmitter(void)
{
    uint32_t conf = TX_MONO_FST_VLD | TX_PCM_BYPASS | TX_LEFT_ALIGN | TX_TDM_EN;
    REG(I2S_TX_CONF) = conf | TX_RESET | TX_FIFO_RESET;
    REG(I2S_TX_CONF) = conf;
    REG(I2S_TX_CONF1) = TX_WS_WIDTH(16u) | TX_BCK_DIV(o.bck_div) | TX_BITS(16u) | TX_HALF_BITS(16u) |
                        TX_CHAN_BITS(16u) | TX_MSB_SHIFT | TX_BCK_NO_DLY;
    REG(I2S_TX_TDM_CTRL) = TX_TDM_CHANS(2u) | TX_TDM_CHAN01;
    REG(I2S_TX_CONF) = conf | TX_UPDATE;
    for (uint32_t i = 0; i < UPDATE_POLLS; i++) {
        if (!(REG(I2S_TX_CONF) & TX_UPDATE)) {
            return true;
        }
    }
    return false;
}

static void stop(void)
{
    REG(I2S_TX_CONF) &= ~TX_START;
    rv_invoke(OP_DMA_STOP, o.dma, 0, 0, 0);
}

/*
 * The ring silent, the channel started over its first frames, once or round and round, and I2S after it;
 * the run's frame 0 is now.
 */
static uint32_t start(uint32_t frames, uint32_t loop)
{
    memset(ring, 0, sizeof(ring));
    uint32_t offset = (uint32_t)((uintptr_t)ring - (uintptr_t)drv_ram_start);
    if (rv_invoke(OP_DMA_START, o.dma, offset, 4u * frames, loop) != KERR_OK) {
        return 1;
    }
    REG(I2S_TX_CONF) |= TX_START;
    o.start = osi_now_us();
    o.cleared = 0;
    o.written = o.lead;
    return 0;
}

uint32_t i2s_up(uint32_t dma, uint32_t rate)
{
    if (o.on) {
        i2s_off();
    }
    o.dma = dma;
    o.rate = rate;
    o.lead = rate / 1000u * I2S_LEAD_MS;
    o.wrote = o.dropped = o.underruns = 0;
    if (!clock(rate)) {
        drv_say("i2s: no exact clock for %u Hz\n", rate);
        return 1;
    }
    if (!transmitter()) {
        drv_say("i2s: the transmitter did not take its configuration\n");
        return 1;
    }
    if (start(RING, DMA_LOOP) != 0) {
        drv_say("i2s: the channel did not start\n");
        return 1;
    }
    o.on = 1;
    drv_say("i2s: %u Hz, BCK from MCLK by %u\n", rate, o.bck_div);
    return 0;
}

void i2s_off(void)
{
    if (o.on) {
        stop();
        o.on = 0;
    }
}

/* The frame of the run playing now. */
static uint64_t playing(void)
{
    return (osi_now_us() - o.start) * o.rate / 1000000u;
}

/* Silence up to GUARD frames behind the frame playing, a ring's worth at most; that frame. */
static uint64_t clean(void)
{
    uint64_t now = playing();
    uint64_t to = now > GUARD ? now - GUARD : 0;
    if (to - o.cleared > RING) {
        o.cleared = to - RING;
    }
    for (; o.cleared < to; o.cleared++) { /* bounded by RING, above */
        uint32_t at = (uint32_t)(o.cleared % RING);
        ring[2u * at] = 0;
        ring[2u * at + 1u] = 0;
    }
    return now;
}

void i2s_service(void)
{
    if (o.on) {
        clean();
    }
}

void i2s_write(const int16_t *pcm, uint32_t frames)
{
    if (!o.on) {
        return;
    }
    uint64_t now = clean();
    if (o.written < now + GUARD) {
        o.underruns++;
        o.written = now + o.lead;
    }
    uint64_t room = o.cleared + RING - o.written;
    if (frames > room) {
        o.dropped += frames - (uint32_t)room;
        frames = (uint32_t)room;
    }
    o.wrote += frames;
    for (uint32_t i = 0; i < frames;) { /* bounded by frames, at most RING */
        uint32_t at = (uint32_t)(o.written % RING), n = RING - at < frames - i ? RING - at : frames - i;
        memcpy(&ring[2u * at], &pcm[2u * i], 4u * n);
        i += n;
        o.written += n;
    }
}

void i2s_stats(struct i2s_stats *st)
{
    st->rate = o.rate;
    st->written = o.wrote;
    st->dropped = o.dropped;
    st->underruns = o.underruns;
    uint64_t now = o.on ? playing() : 0;
    st->ahead = o.on && o.written > now ? (uint32_t)(o.written - now) : 0;
}

uint32_t i2s_ring_frames(void)
{
    return RING;
}

uint64_t i2s_time_pass(uint32_t frames)
{
    if (!o.on || frames == 0 || frames > RING) {
        return 0;
    }
    stop();
    if (!transmitter() || start(frames, 0) != 0) {
        o.on = 0;
        return 0;
    }
    uint64_t began = o.start, limit = began + 4u * (uint64_t)frames * 1000000u / o.rate, now = began;
    uint32_t w[3] = { 0, 0, 1 };
    while (w[2] != 0 && now < limit) { /* bounded by limit, four times the pass */
        rv_cap_info_of(o.dma, CAP_DMA, w);
        now = osi_now_us();
    }
    stop();
    uint64_t took = w[2] == 0 ? now - began : 0;
    if (!transmitter() || start(RING, DMA_LOOP) != 0) {
        o.on = 0;
    }
    return took;
}
