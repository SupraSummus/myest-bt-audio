# myest-bt-audio

A Bluetooth speaker built from an ESP32-C3 and a UDA1334A I2S DAC,
running on [rvuos](https://github.com/SupraSummus/rvuos),
a capability-based microkernel for RISC-V microcontrollers.

The speaker is built against rvuos at commit `470679edb7f7ea72746eda405f1c3db1c77f2192`,
with the patches of `rvuos-patches/` applied on top, in order, `git am`,
which give the tree `ba57be857494aead86ef59739547248ba94849c7`;
`make rvuos` clones it so, and the build warns of a checkout whose tree differs.
The patches are what the speaker needs of the operating system and rvuos does not have yet,
each in rvuos's own conventions: I2S lent on the ESP32-C6, a DMA transfer that loops, and a child with more regions.
rvuos is not a submodule:
this repository uses SHA-256 object names and rvuos uses SHA-1,
and git cannot record a commit of one format in a tree of the other.

## Hardware

- An ESP32-C3 module with a 0.42" OLED display,
  Kamami 5902186332720.
- Adafruit's I2S stereo decoder breakout with NXP's UDA1334ATS.

`DESIGN.md` says what is known of each part,
how they connect,
and which decisions are still open.

## Status

Audio is received and decoded; the DAC plays what the C6 makes of its own, the A2DP stream is yet to be heard.
rvuos has no ESP32-C3 board,
and the ESP32-C3 has Bluetooth Low Energy only,
so the usual Bluetooth speaker profile, A2DP, is out of reach;
`DESIGN.md`, "Open decisions", lists the ways forward.

Meanwhile the work runs on an ESP32-C6 under rvuos,
with the radio's driver in `radio/`:
`make radio PROG=name RADIO_CONFIG=file` writes a program of `radio/esp32c6/prog/` into the board and runs it,
see `Makefile` and `DESIGN.md`, "Where the code lives".
`speaker` pages a PC over Basic Rate, pairs with it, and receives its A2DP stream:
the PC plays to it as to a speaker, and the SBC it sends decodes to the tone played.
The decoder keeps up with the stream, in fixed point, and its samples go out through I2S to the UDA1334A.
`tone` plays a sine through the DAC alone, left, right and both, and times I2S's clock.

## Conventions

Prose in this repository uses semantic line breaks,
see [sembr.org](https://sembr.org/) and `CLAUDE.md`.
