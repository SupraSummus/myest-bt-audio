# myest-bt-audio

A Bluetooth speaker built from an ESP32-C3 and a UDA1334A I2S DAC,
running on [rvuos](https://github.com/SupraSummus/rvuos),
a capability-based microkernel for RISC-V microcontrollers.

The speaker is built against rvuos at commit `470679edb7f7ea72746eda405f1c3db1c77f2192`.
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

Audio is received, not yet played.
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
The decoder keeps up with the stream, in fixed point; nothing reaches a DAC yet.

## Conventions

Prose in this repository uses semantic line breaks,
see [sembr.org](https://sembr.org/) and `CLAUDE.md`.
