/*
 * A tone through the DAC: i2s.c's test, with no radio.
 * I2S starts at rate=, 48000 by default, and the clock is timed first: the ring played once whole and once its first quarter,
 * whose difference in time must be the difference in frames at the rate, within the clock's microseconds,
 * what the channel and I2S's FIFO read ahead dropping out of it.
 * Then a sine of hz=, 440 by default, at amp=, 8000 of 32767 by default, plays round the ring:
 * SIDE_S seconds in the left channel alone, as many in the right alone, then in both until the run ends,
 * each told in the log, so that a listener tells the channels apart; the ring's counts are told every second.
 *
 * Run it with make BOARD=esp32c6 radio PROG=tone RADIO_CONFIG=file, see build.mk.
 */

#include <stdint.h>

#include "drv.h"
#include "esp.h"
#include "i2s.h"
#include "osi.h"
#include "rvuos.h"
#include "wifi/conf.h"

DRV_PROGRAM("a tone through the DAC", DRV_NEED_I2S);

#define TABLE  1024u /* a period of the sine */
#define BLOCK  256u  /* frames written at a time */
#define SIDE_S 3u

static int16_t sine[TABLE];

void drv_radio_off(void)
{
    i2s_off();
}

/* A period of the sine at amp, by rotation, as the core has no FPU and no sinf: a few thousand soft multiplications once. */
static void table(uint32_t amp)
{
    const float c = 0.99998117528260111f, s = 0.0061358846491544753f; /* cos and sin of 2 pi / 1024 */
    float x = 1.0f, y = 0.0f;
    for (uint32_t k = 0; k < TABLE; k++) {
        sine[k] = (int16_t)(y * (float)amp);
        float nx = x * c - y * s;
        y = x * s + y * c;
        x = nx;
    }
}

void drv_run(struct drv *d, struct self *own)
{
    (void)own;
    uint32_t rate = config_number(d->conf, d->conf_len, "rate", 48000);
    uint32_t hz = config_number(d->conf, d->conf_len, "hz", 440);
    uint32_t amp = config_number(d->conf, d->conf_len, "amp", 8000);
    drv_must("an amplitude of at most 32767, amp=", amp <= 32767u ? ESP_OK : ESP_FAIL);
    drv_must("a tone below half the rate, hz=", hz != 0 && 2u * hz < rate ? ESP_OK : ESP_FAIL);
    table(amp);
    drv_must("I2S at the rate, rate=", i2s_up(d->i2s_dma, rate) == 0 ? ESP_OK : ESP_FAIL);
    child_report(&d->c, DRV_LISTENING);

    uint32_t whole = i2s_ring_frames(), quarter = whole / 4u;
    uint64_t long_us = i2s_time_pass(whole), short_us = i2s_time_pass(quarter);
    uint64_t span = long_us - short_us, want = (uint64_t)(whole - quarter) * 1000000u / rate;
    drv_say("tone: passes of %u and %u frames took %u and %u us, apart %u us, %u at %u Hz: %d ppm\n", whole, quarter,
            (uint32_t)long_us, (uint32_t)short_us, (uint32_t)span, (uint32_t)want, rate,
            long_us == 0 || short_us == 0 ? 0 : (int32_t)(((int64_t)span - (int64_t)want) * 1000000 / (int64_t)want));
    if (long_us != 0 && short_us != 0) {
        drv_say("tone: the FIFO reads %u us ahead\n", (uint32_t)((uint64_t)whole * 1000000u / rate - long_us));
    }

    /* The phase in 1/65536ths of the table's step, so that hz need not divide the rate. */
    uint64_t step = (uint64_t)hz * TABLE * 65536u / rate, phase = 0;
    uint64_t begin = osi_now_us(), told = begin;
    uint32_t side = 0; /* 0 left, 1 right, 2 both */
    drv_say("tone: %u Hz in the left channel alone\n", hz);
    int16_t pcm[2u * BLOCK];
    for (;;) {
        child_answer(&d->c);
        if (d->leave) {
            break;
        }
        uint64_t now = osi_now_us();
        uint32_t want_side = (uint32_t)((now - begin) / (SIDE_S * 1000000u));
        if (want_side > side && side < 2u) {
            side = want_side > 2u ? 2u : want_side;
            drv_say(side == 1u ? "tone: %u Hz in the right channel alone\n" : "tone: %u Hz in both channels\n", hz);
        }
        struct i2s_stats st;
        i2s_stats(&st);
        if (st.ahead < rate / 10u) {
            for (uint32_t i = 0; i < BLOCK; i++) {
                int16_t v = sine[(phase >> 16) % TABLE];
                pcm[2u * i] = side != 1u ? v : 0;
                pcm[2u * i + 1u] = side != 0u ? v : 0;
                phase += step;
            }
            i2s_write(pcm, BLOCK);
        } else {
            i2s_service();
        }
        if (now - told >= 1000000u) {
            told = now;
            drv_say("tone: %u frames written, %u dropped, %u underruns, %u ahead\n", st.written, st.dropped, st.underruns,
                    st.ahead);
        }
    }
    i2s_off();
    drv_say("tone: the DAC is silent\n");
    child_stop(&d->c, DRV_LEFT);
}
