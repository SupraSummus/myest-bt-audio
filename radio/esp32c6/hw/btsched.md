# The BLE scheduler: how Espressif's controller drives btmac

Espressif's BLE controller for the ESP32-C6 does not write btmac's packet words, 0x600a1500 to 0x600a1560,
which the RF test firmware writes, see `btbb.md`.
It builds items in RAM and hands them to a scheduler in hardware, which runs each at its time.
This file says what is known of that, and from where.

## Sources

- **The controller**, `libble_app.a` of `esp32c6-bt-lib` commit 250e75199e87, the one ESP-IDF v5.5 pins,
  SHA-256 fa816b02b51ae563003da5debad67ec9b80e90db9cd736bb2e0fb64224c7093b,
  which `tools/fetch-blelib.sh` fetches and unpacks.
  Its objects keep their function names but no debug information.
  `tools/symexec.py` reads a function's register accesses with the values they write, straight-line,
  branches not followed.
  The ESP32-C6's ROM holds no BLE code: its `_text_start_btdm_rom` and `_text_end_btdm_rom` are one address,
  so the whole controller is the library's.
- **esp32-p4-c6-le-audio**, MIT, `c6_firmware/main/br_c6_radio.c`,
  which builds raw items for the stock controller's scheduler and says it checked their layout against the same library;
  its item and link-state words below are from it, and unconfirmed here.

## The scheduler's words

From the library's functions, as named; roles are hypotheses where marked.

| word | who touches it | what |
|---|---|---|
| 0x600a1028 | `r_ble_lll_sched_run` writes 1, last | hypothesis: the scheduler's start |
| 0x600a1304 | `r_ble_lll_sched_run` sets bits 3, 15, 21, 27, 28; `r_ble_phy_init_registers` keeps bit 17 alone | enables, unnamed |
| 0x600a1314 | `r_ble_lll_sched_run` sets bits 3, 7, 8 | enables, unnamed |
| 0x600a1308 | `r_ble_phy_init_registers` writes 0xffffffff | hypothesis: interrupt status cleared |
| 0x600a1844 | `r_ble_phy_init_registers` writes 0x40800000 | the base the items' 20-bit offsets add to |
| 0x600a18fc | `r_ble_lll_sched_insertion_end`, `rfmgmt_enable`, `restart_link` write an item's offset | the first item the hardware runs (br_c6_radio.c: "schedule item handed to the baseband") |
| 0x600a1900 | read by the scheduler's walks | the item running: bit 31 while one is, low 20 bits its offset (br_c6_radio.c) |
| 0x600a1904 | read beside 0x600a1900 | hypothesis: the next item |
| 0x600a190c | `r_ble_lll_sched_execution_lock` writes bit 31 and an item's offset, the unlock clears | holds the hardware off an item while software changes it |
| 0x600a1924 | `r_ble_lll_rfmgmt_timer_tick_get` reads it | the link layer's clock, which items' start and end times count in |
| 0x600a1928, 0x600a192c | `rfmgmt_enable` writes 0x600a192c and sets 0x600a1928's bit 31 | hypothesis: the link layer's clock loaded from the RTC timer on waking |
| 0x600ae000 to 0x600ae058 | `r_hal_timer_init`, `_start_at`, the RF management | the RTC timer of the controller's sleep |

`r_ble_phy_init_registers` also writes 0x600a1538 0x65b, 0x600a18a4 and 0x600a18a8 0x02020202,
0x600a18ac 0xff0002, 0x600a185c 8, 0x600a1800 0x80000000, 0x600a1940 0x3e8,
the fields of 0x600a1650, 0x600a1654, 0x600a1908, 0x600a191c, 0x600a194c to 0x600a195c, 0x600a1a08, 0x600a1a0c and 0x600a1b20,
and words of 0x600a88xx and 0x600a9400, in that order.

## An item

br_c6_radio.c's, by its words; offsets are of 0x40800000.

- The **schedule item**, 72 bytes: word 0's low 20 bits the next item's offset, bit 20 set;
  byte 2 bits 4 and 6, a single TX (0x10) or RX (0x40);
  word 1's low 20 bits the link state's offset;
  words 2 and 11 the start, word 12 the end, in the link layer's clock;
  word 4 0x00100000 for the 1M PHY, the rate in bits 28 to 31;
  word 5 the RF channel, MHz above 2402, in bits 8 to 14, and 0x7f in the low 7 bits;
  word 6 a timing word of the controller's module, ORed with 0x18000000;
  word 7 0x000f0001 for TX, and for RX the search for the access address in us in its low half;
  bytes 52 to 55 the controller's own: byte 53 the item's type.
- The **link state**, 120 bytes: word 0 bit 31 active, bits 20 to 27 0xff, bit 28 BLE whitening, low 20 bits the TX descriptor's offset plus 4;
  word 1 bits 20 to 27 the TX power's index;
  word 2 bits 20 to 27 the longest packet received, low 20 bits the RX descriptor's offset plus 4;
  word 5 bit 27 set, bit 26 for TX;
  word 9 the CRC's initial value, word 10's low byte the coexistence priority, word 12 the access address.
- A **descriptor**, 16 bytes: its first half-word the length times 8, word 2 the buffer's offset.
  The TX buffer holds the PDU's header at byte 16, its length at 17 and the payload from 18;
  the RX buffer a status word at 12, RSSI at 15, a time stamp at 16, and the header after the access address at 28.

## Runs on the board

`prog/blesched.c` on the ESP32-C6FH4 v0.2, 2026-12-19, with the PC's Intel adapter scanning through BlueZ 5.88:

- **The link layer's clock runs once 0x600a1030 is written 1**, as `r_ble_phy_init` does after `r_ble_phy_init_registers`.
  Before that it stays at 0, whatever clocks are forced on; after it, it counts about one a microsecond.
  The RTC timer at 0x600ae058 and the BLE timer at 0x600a8524 stayed still throughout, and the scheduler needs neither.
- **The scheduler runs an item handed to it as the controller's DTM hands one**:
  0x600a102c written 1, the item's offset into 0x600a18fc, then `r_ble_lll_sched_run`'s writes ending with 0x600a1028 1.
  Every item ended, 0x600a130c's bit 3 set, 0x600a1900 reading 0xe0000000 with the item's offset;
  from the hand-over, with the item's start 1000 ticks ahead, an ended item took 1296 to 2742 ticks.
- **An advertisement was heard.**
  With the link state's bit 28 set, the hardware's whitening on, and the BLE channel's index in item word 5's low 7 bits,
  the PC's scan found "rvuos-sched" from E6:C5:16:38:38:5A, the program's address (`swwhite=0`, `lpdiv=4`).
  So word 5's low bits are the whitening's channel index, which br_c6_radio.c's 0x7f leaves at a raw channel's.
  Of these runs a third of the items did not end within 5 ms; which channel's is not yet told.
- With the whitening done in software and the hardware's off (`swwhite=1`), every item ended and nothing was heard;
  the hardware still appends its own CRC after the payload, so the cause is open.
- **Advertisements were received** (`receive=1`, `lpdiv=4`): an RX item on channel 37,
  byte 2 0x40, the link state's word 5 0x08000000 and word 11 0, item word 7 0x000f0001 as the DTM's,
  ended in about 180 us each, 5431 windows a second, and in 16 of 27154 windows over 5 s the buffer held a whole PDU:
  the header at byte 28, the length at 29, the payload from 30, the advertisers' own (one a Swift Pair beacon,
  `1e ff 06 00 01 09`), RSSI from -59 to -68 dBm at byte 15, a time stamp at 16 in the link layer's clock,
  and a status word at 12 whose high byte moved with the RSSI and whose low byte read 0.
  Item word 7's low half bounds the search for the access address, as br_c6_radio.c says,
  so with 1 us the window catches only a packet starting as it opens.
- **A Basic Rate inquiry was answered** (`prog/brinq.c`, `run=16`, `inq=8`, `lead=150`):
  br_ll's engine on these items, one handed over as the one before ended, sent 4097 ID and RX pairs in 10.24 s,
  none late, and one FHS came back whole, its header's HEC right, from a Classic device nearby, cc:15:31:09:73:4b.
  The link layer's clock moved 10011 in 10006 us of the system's: it counts microseconds.
  The PC, discoverable, was not heard in that run.
- **A Basic Rate connection to the PC was made** (`prog/brinq.c`, `page=68:54:5a:ef:b7:07`):
  the engine pages the PC's Intel adapter, the PC answers with its ID, takes the FHS,
  and the link comes up: HCI Connection Complete with status 0, the engine connected for the rest of the run,
  the PC's packets received on our access code with their headers' HEC right, 1142 of 1142 in one run.
  It took a page or four, each 5.5 s; the pages that failed got ID answers and lost the FHS's handshake.
  What made it: a TX and the RX after it chained in hardware through item word 0's low 20 bits,
  as the scheduler runs the next item by itself;
  an RX read as soon as the bytes after the access address appear, 50 us later for an ID, 380 us for any other;
  and items starting 150 us before their air time, where 60 and 0 hear nothing.
  The PC sent no packet with a CRC over 23 s of link: no LMP came, and none went, as this program runs no LMP.
- **The link manager ran to its end with the PC** (`prog/brinq.c` with `radio/lmp/`, `page=68:54:5a:ef:b7:07`, `run=50`):
  features, extended features, version, the PC's name ("plamisty"), host connection,
  Secure Simple Pairing on P-192 with the public keys encapsulated, confirm, nonces and DHKey checks,
  a link key, mutual authentication, the key size, and E0 encryption on, the engine's report status 0;
  then the PC let us 3-slot packets. 27 PDUs in and 26 out; 33 packets with a CRC, none wrong.
  The PC's DHKey check came 28 s after ours, as if it waited on its user;
  BlueZ kept no record of the device after the run.
- **A2DP's audio reached the C6** (`prog/brinq.c` with `radio/a2dp/`, `earlysetup=1`, `rxlen=200`, `slots=3`,
  `connwait=1700`, and `tools/bt-agent.py` answering BlueZ's authorization):
  the PC's host saw the link only once our LMP_setup_complete went before pairing, `earlysetup=1`;
  then it read our SDP record, paired, set SBC at 48 kHz, joint stereo, 16 blocks, 8 subbands, bitpool 2 to 53,
  opened and started the stream when a 20 s tone was played to its sink `bluez_output.<address>.1`,
  and 713 media packets came, 7995 SBC frames, none malformed: 21.3 s of audio.
  The PC sends the media in DM3, 3-slot packets, whatever LMP_max_slot says;
  with the 46 bytes the address gave, `rxlen=46`, not one DM3 came whole (2963 with a wrong CRC, DM1 and DH1 all right),
  so the address is derived with 200 in its sync word's fifth byte, and the RX read 1700 us after its first bytes.
- **The audio decodes to the tone played** (`prog/brinq.c`, as above, with `radio/a2dp/sbc.c`):
  runs of 8 consecutive SBC frames, every 2 s, decoded to 1024 samples of the left channel:
  RMS 357 to 362 while the PC played a 440 Hz tone, 437 Hz by its zero crossings (to 31 Hz),
  its power at 440 Hz 1218 to 123231 times that at 1 kHz, and RMS 0 once the tone had ended.
  The decoder, floating point in the ROM's soft float, takes 86 to 99 ms for 8 frames, 11 to 12 ms a frame,
  where 48 kHz needs 375 frames a second: four times too slow for the stream.
- **In fixed point the decoder keeps up**: subband samples in Q10, the cosines in Q14, the window in Q15, sums in 64 bits;
  the same tone decodes the same, RMS 360 to 363, 437 Hz by its zero crossings, its power at 440 Hz 10835 to 82493
  times that at 1 kHz, and 8 frames take 6.1 to 7.0 ms, 0.8 ms a frame: some 30 % of the core at 48 kHz.
- **The same, rebuilt in layers** (`prog/speaker.c`, as `prog/brinq.c` became, on `radio/br_c6/`, `page=68:54:5a:ef:b7:07`):
  the keys above became constants, a caught RX is read when its capture ends instead of after a wait in place,
  and the capture's time follows from the address, 200 bytes at 8 us and 100 us more.
  Two runs: each connected at the first page, paired, streamed and decoded the tone,
  RMS 360 to 363, 437 Hz, its power at 440 Hz 5116 to 120214 times that at 1 kHz, 8 frames in 5.8 to 6.8 ms;
  8033 and 8146 SBC frames, none malformed, and a wrong CRC on 2.2 % and 2.1 % of the PC's packets,
  where `brinq` of the commit before had 1.6 % and 2.6 % in two runs the same day;
  4 and 5 items late, during pairing, as `brinq` had 5 and 5.
