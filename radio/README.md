# The speaker's radio driver

`br_ll/` is the portable Basic Rate engine of esp32-p4-c6-le-audio,
https://github.com/ernimen7/esp32-p4-c6-le-audio, commit `0fafdd428ea26f8bb700d67d72e2dcf12241f4c5`,
under its MIT license, which `br_ll/LICENSE` keeps; `br_ll/shim/` is this repository's.
`lmp/` is that project's link manager, `p4_bt_classic/src/btc_lmp.cpp` and `btc_lmp.h` of the same commit,
under the same license, `lmp/LICENSE`, turned from C++ into C: its anonymous namespaces made static,
its structs given typedefs, and nothing else changed.
`a2dp/sbc.c` and `sbc.h` are that project's `p4_bt_classic/src/sbc_enc.c` and `.h`, the same license,
with the encoder left out, the cosine table computed beforehand and `lrintf` replaced, as the C6's ROM has neither.
`a2dp/sink.c` and `sink.h` are this repository's.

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
- `esp32c6/hw/btbb.md`, "Runs on the board", what those runs measured.
