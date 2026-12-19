/*
 * Audio out: PCM through I2S to the DAC, from a ring in the program's RAM that a channel of the GDMA reads round and round,
 * so that the DAC never waits for its samples; see i2s.c, and DESIGN.md, "The DAC".
 * A program that plays needs DRV_NEED_I2S, which gives it I2S, its transmit clock and the channel, d->i2s_dma.
 */
#pragma once

#include <stdint.h>

/* What the ring saw since i2s_up: frames written, frames dropped as the ring was full, and the reader catching the writer up. */
struct i2s_stats {
    uint32_t rate;
    uint32_t written, dropped, underruns;
    uint32_t ahead; /* frames written and not yet played, now */
};

/*
 * I2S sends rate frames a second, from the ring, silent, through the channel dma;
 * 0, or the step that failed, as ESP_FAIL's drv_must takes it, if the rate is none the clock makes exactly.
 * Again with another rate, it starts over.
 */
uint32_t i2s_up(uint32_t dma, uint32_t rate);

/* The channel and I2S stopped; the DAC hears nothing more. */
void i2s_off(void);

/*
 * frames frames of 16-bit stereo, interleaved left first, played I2S_LEAD_MS after the last ones,
 * or that long from now if the reader has caught up; what does not fit in the ring is dropped.
 */
void i2s_write(const int16_t *pcm, uint32_t frames);

/* Silence behind the reader, so that a reader that catches up plays nothing old; called as often as the loop comes round. */
void i2s_service(void);

void i2s_stats(struct i2s_stats *st);

/*
 * The test of the clock: the ring's first frames frames, at most i2s_ring_frames, played once, silent,
 * and how many microseconds the channel took over them, 0 if it did not end; the ring then plays round again, from silence.
 * The channel ends as its last word enters I2S's FIFO, so two passes' difference is free of what the FIFO holds.
 */
uint64_t i2s_time_pass(uint32_t frames);
uint32_t i2s_ring_frames(void);
