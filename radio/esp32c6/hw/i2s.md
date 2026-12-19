# I2S's transmitter and its clock

What `i2s.c` drives, and what runs on the board measured of it.
Facts are marked as `README.md` says: **known**, **measured**, **unknown**.

## The blocks

- **Known**, from Espressif's ESP-IDF v5.4, `soc/esp32c6`'s `reg_base.h`, `i2s_reg.h`, `pcr_reg.h`, `gpio_sig_map.h` and `gdma_channel.h`:
  I2S at 0x6000C000;
  its transmit clock in PCR's `I2S_TX_CLKM_CONF`, 0x60096070, and `I2S_TX_CLKM_DIV_CONF`, 0x60096074,
  the source in bits 20 and 21, 2 for PLL_F160M, the integer divider N in bits 12 to 19,
  and the fraction's x, y and z, nine bits each, and yn1;
  the transmitter's BCK, WS and data out on the GPIO matrix's signals 13, 14 and 15;
  the GDMA's request 3.
- **Known**, from `i2s_reg.h`: I2S has no register the CPU writes samples into; the GDMA feeds it.
- **Known**, from ESP-IDF's `hal/esp32c6`'s `i2s_ll.h`: the C6's standard modes run on the TDM transmitter, two slots,
  and the fraction b/a over N gives z = b, or a - b with yn1 when b > a/2, x = a/z - 1, y = a mod z,
  set through a divider of 2 first.

rvuos lends I2S and the two clock words to a program, and the GDMA's channels by `OP_DMA_START`,
`DMA_LOOP` among them, with the patches of `rvuos-patches/`.

## The clock: runs of `prog/tone.c`

`tone` plays a whole pass of the ring, 8184 frames, and a pass of its first quarter, 2046,
each once, through a channel of the GDMA, and times each from the start to the channel's end;
the end comes as the last word leaves the GDMA for I2S, so the two times' difference is free of what I2S's FIFO holds,
and is the 6138 frames' time at the rate the clock makes.
The core's counter, `osi_now_us`, comes from the same crystal; it counts microseconds, so a run resolves some 8 ppm.

**Measured**, 2026-12-20, `make radio PROG=tone` with `run=3` and `rate=` as below,
and an experimental key, since gone, that set M, the divider from MCLK to BCK, with BCK 32 times the rate,
so N + b/a = 5 MHz / (M rate):

| Rate | M | N + b/a | yn1, x, y, z | Apart, us | Expected, us | Error |
|---|---|---|---|---|---|---|
| 48000 | 8 | 13 + 1/48 | 0, 47, 0, 1 | 127670 | 127875 | -1603 ppm |
| 48000 | 4 | 26 + 1/24 | 0, 23, 0, 1 | 127667 | 127875 | -1626 ppm |
| 48000 | 5 | 20 + 5/6 | 1, 5, 0, 1 | 128898 | 127875 | +8000 ppm |
| 48000 | 6 | 17 + 13/36 | 0, 1, 10, 13 | 127876 | 127875 | 7 ppm |
| 48000 | 3 | 34 + 13/18 | 1, 2, 3, 5 | 127877 | 127875 | 15 ppm |
| 44100 | 8 | 14 + 76/441 | 0, 4, 61, 76 | 139185 | 139183 | 14 ppm |
| 32000 | 8 | 19 + 17/32 | 1, 1, 2, 15 | 191809 | 191812 | -15 ppm |
| 16000 | 8 | 39 + 1/16 | 0, 15, 0, 1 | 383014 | 383625 | -1592 ppm |

So, **measured**: a fraction whose z is 1 and y is 0 is ignored,
the clock dividing by N, or by N + 1 with yn1:
-1603 ppm is 48000 against 625000 / 13, and +8000 ppm 48000 against 5 MHz / (5 × 21).
Every other fraction tried is exact to the run's resolution.
**Unknown**: whether z of 1 or y of 0 alone does it, as every such run had both.

`i2s.c` takes the least even M from 4 whose fraction is neither, and so, **measured** the same day with no key but `rate=`:

| Rate | M | Error |
|---|---|---|
| 48000 | 6 | 15 ppm |
| 44100 | 4 | -14 ppm |
| 32000 | 8 | 10 ppm |
| 16000 | 14 | -13 ppm |

The whole pass ends 44 us before its frames' time at 48 kHz and 52 us at 44.1 kHz:
what the GDMA and I2S hold ahead of the frame playing, some two frames.

## The ring

**Measured**, `tone` with `run=15`, `rate=48000`: the ring, played round by `DMA_LOOP`, with the writer some 100 ms ahead,
had no underrun and dropped nothing in 15 s, 672256 frames written,
the frames ahead of the reader between 4903 and 5043 at each second's tell.

Whether the sound is right, the sine in the left channel, then the right, then both, is for a listener;
**unknown** until one listens.
