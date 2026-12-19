# The speaker's radio driver

`br_ll/` is the portable Basic Rate engine of esp32-p4-c6-le-audio,
https://github.com/ernimen7/esp32-p4-c6-le-audio, commit `0fafdd428ea26f8bb700d67d72e2dcf12241f4c5`,
under its MIT license, which `br_ll/LICENSE` keeps; `br_ll/shim/` is this repository's.
`lmp/` is that project's link manager, `p4_bt_classic/src/btc_lmp.cpp` and `btc_lmp.h` of the same commit,
under the same license, `lmp/LICENSE`, turned from C++ into C: its anonymous namespaces made static,
its structs given typedefs;
since then it offers the peer as many slots as `btc_lmp_init`'s `rx_slots` says,
and sends LMP_setup_complete as soon as the peer accepts the host connection.
`a2dp/sbc.c` and `sbc.h` are that project's `p4_bt_classic/src/sbc_enc.c` and `.h`, the same license,
with the encoder left out, its synthesis turned to fixed point, as the C6 has no FPU and its ROM no `cos`,
and its two copies of the bit allocation made one;
what BlueZ's `sbcenc` makes with 8 subbands, in every mode and allocation, 4 to 16 blocks and bitpools 2 to 250,
decodes to the same samples as before that change,
and a joint stereo stream of 16 blocks at bitpool 53 to 77 dB of SNR against BlueZ's `sbcdec`.
`br_ll/`'s address is derived with 200 bytes of capture, `BR_RX_LEN_TARGET` in `br_engine.h`, where it had 46.
`a2dp/sink.c` and `sink.h`, and `br_c6/`, the engine's radio on the C6's scheduler, are this repository's.

`esp32c6/` is the ESP32-C6's radio driver of rvuos,
copied from rvuos's `user/radio/esp32c6/` at commit `470679edb7f7ea72746eda405f1c3db1c77f2192`,
under rvuos's MIT license, which `LICENSE` here repeats.
It lives here so that it can change with the speaker,
while rvuos stays the operating system the driver runs on;
`DESIGN.md`, "Where the code lives", says why.

The files keep rvuos's paths in their prose:
`user/radio/esp32c6/` there is `radio/esp32c6/` here,
and `make BOARD=esp32c6 radio PROG=name` is `make radio PROG=name` from this repository's root.
`esp32c6/CLAUDE.md` still names the checks rvuos runs on a change to the driver,
some of them with an nRF52840 this repository does not use.

What this repository added:

- `esp32c6/prog/bleadv.c`, a BLE advertisement sent through the BT MAC's packet engine, `btmac`,
  and the probes around it;
- `esp32c6/prog/blesched.c`, BLE through the scheduler in hardware, and `esp32c6/hw/btsched.md`;
- `esp32c6/prog/speaker.c`, the speaker, on `br_c6/` and the layers above it;
- `esp32c6/hw/btbb.md`, "Runs on the board", what those runs measured;
- `esp32c6/i2s.c`, the sound out through I2S to the DAC, from a ring the GDMA reads round and round,
  `esp32c6/prog/tone.c`, its test, and `esp32c6/hw/i2s.md`, what the test measured of I2S's clock;
- in `esp32c6/root.c` and `drv.h`, `DRV_NEED_I2S`: the DAC's pins routed to I2S,
  and I2S, its clock and a channel of the GDMA given to the program,
  in a process of more regions than a child has by default, which rvuos has with `rvuos-patches/`.
