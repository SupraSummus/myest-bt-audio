# myest-bt-audio design

## Signal path

Audio arrives over the radio of the ESP32-C3,
a program under rvuos decodes it to PCM,
and the C3's I2S controller sends it to the UDA1334A,
which turns it into an analog line-level signal.

The UDA1334A gives about 900 mV RMS at full scale
(UDA1334ATS datasheet, "Quick reference data"),
which is line level and does not drive a speaker.
A power amplifier between the breakout and the speaker is still to be chosen.

## The DAC: UDA1334ATS on Adafruit's breakout

From NXP's UDA1334ATS datasheet, product specification of 2000 Jul 31,
and Adafruit's guide "Adafruit I2S Stereo Decoder - UDA1334A":

- The chip takes I2S and LSB-justified data,
  I2S with words of up to 24 bits
  (datasheet, "General description").
- The chip needs no master clock in audio mode:
  its PLL regenerates the system clock from WS
  (datasheet, 8.1).
  Audio mode is selected by PLL0 low,
  and the breakout pulls PLL low by default (guide, pinouts).
- In audio mode SYSCLK/PLL1 selects the range of the sampling frequency:
  low for 16 to 50 kHz, high for 50 to 100 kHz
  (datasheet, Table 1).
  The breakout's SCLK pin is that input.
  Unconfirmed: that the breakout pulls it low by default,
  as the guide says audio mode is the default.
  44.1 kHz and 48 kHz both lie in the low range.
- WS must change on the falling edge of BCK
  (datasheet, 8.1, remark 1).
- SF0 and SF1 select the format,
  and the breakout pulls both low, which is I2S (guide, pinouts).
- MUTE high mutes the output.
- The breakout takes 3 to 5 V on VIN and regulates it to 3.3 V,
  and its logic inputs take 3 to 5 V,
  but PLL and SF0 take 3.3 V logic only (guide, pinouts).
- The output is a 3.5 mm stereo jack and pads for left, right and ground.

So the C3 drives three lines, BCLK, WSEL and DIN,
as an I2S master with no MCLK.

## The board: ESP32-C3 module with a 0.42" OLED

Kamami sells it as modESP32C3withOLED.
From Kamami's description and the vendor's pinout picture:

- 4 MB of flash, a ceramic antenna, 24.8 by 20.45 mm.
- Power on USB-C or on the 5V pin, 3.3 to 6 V,
  and a 3.3V pin out.
- Wireless: Wi-Fi 802.11 b/g/n and Bluetooth LE 5.0.
- A blue LED on GPIO8,
  a BOOT button, BO0, held while USB is plugged in to enter download mode,
  and a RESET button.
- The left header, top to bottom:
  5V, GND, 3.3V, GPIO20 (RX), GPIO21 (TX), GPIO2, GPIO1, GPIO0.
- The right header, top to bottom:
  GPIO10, GPIO9, GPIO8, GPIO7, GPIO6, GPIO5, GPIO4, GPIO3.
- The picture marks GPIO8 and GPIO9 as I2C SDA and SCL,
  GPIO7, GPIO6 and GPIO5 as SPI SS, MOSI and MISO,
  GPIO0 to GPIO5 as ADC inputs A0 to A5,
  though the description counts 4 ADC channels,
  and GPIO20 and GPIO21 as a UART.
  These are names a framework gives the pins,
  not wiring on the board.

Unconfirmed:

- Which controller drives the display, and on which pins.
  The picture names no display pins.
  Boards of this kind are reported to carry an SSD1306-type controller, 72 by 40 pixels,
  on I2C at GPIO5 and GPIO6,
  but neither the picture nor the description says so;
  an I2C scan on the board will tell.
- Whether the USB port is the C3's own USB Serial/JTAG.
  The picture shows no bridge chip, and GPIO18 and GPIO19, the C3's USB pins, reach no header,
  which suggests it is.

### Pins for the DAC

The C3 routes I2S's signals to any GPIO through its GPIO matrix.
The DAC's three lines avoid:

- the strapping pins, GPIO2, GPIO8 and GPIO9,
  which the ROM reads at reset, and GPIO8 also drives the LED;
- GPIO5 and GPIO6, until the display's bus is known;
- GPIO20 and GPIO21, where the ROM prints its boot messages.

That leaves GPIO0, GPIO1, GPIO3, GPIO4, GPIO7 and GPIO10.
The proposed wiring keeps the DAC on the right header:

| Breakout | Board |
|---|---|
| BCLK | GPIO3 |
| WSEL | GPIO4 |
| DIN | GPIO7 |
| MUTE | GPIO10, or left open, which the breakout's default leaves unmuted (unconfirmed) |
| VIN | 5V or 3.3V |
| GND | GND |

VIN on 5V lets the breakout's own regulator make its 3.3 V,
which Adafruit's guide prefers for a quiet supply.

### The chip

Of the ESP32-C3 itself, from Espressif's datasheet, to be checked against it section by section:

- One RV32IMC core, up to 160 MHz.
  It has no atomic extension, A, while rvuos builds for RV32IMAC.
- 400 KiB of SRAM, of which 16 KiB serve as cache,
  seen at one address on the data bus and at another on the instruction bus.
- Physical memory protection with 16 entries, machine and user mode.
- Wi-Fi, 802.11 b/g/n on 2.4 GHz.
- Bluetooth 5 Low Energy only: no Basic Rate or EDR.
- One I2S controller, with a general DMA controller to feed it.

## rvuos on the ESP32-C3

rvuos boots on the ESP32-C6 and the ESP32-C5, but not on the C3.
A port is a board of its own, `kernel/board/esp32c3/` and `user/board/esp32c3/`,
beside the family's shared `esp32/` (rvuos's `design/boards.md`, "Boards").
What differs from the C6, as far as known now:

- the missing A extension,
  so nothing in the kernel or the programs the speaker needs may use atomic instructions;
- the memory map, with SRAM seen at a data and at an instruction address,
  so a region a process runs from needs a PMP entry at each;
- the interrupt controller;
- the radio, whose registers rvuos learned on the C6
  (rvuos's `user/radio/esp32c6/`) and which on the C3 are yet to be learned.

rvuos has no BLE link layer and no host stack:
it has the C6's BLE baseband brought up (rvuos's `user/radio/esp32c6/btbb.c`)
and an observer that counts BLE packets on the nRF52840 (rvuos's `user/observer/`).

## Open decisions

1. **How audio reaches the speaker.**
   A phone streams to a Bluetooth speaker over A2DP,
   which runs on Bluetooth Classic, BR/EDR.
   The ESP32-C3's radio has BLE only,
   so no phone can stream to it the usual way.
   The ways left:
   - LE Audio broadcast, Auracast:
     the speaker only listens to a broadcast isochronous stream,
     with no connection and no pairing,
     and decodes LC3.
     It needs a source that broadcasts,
     and a BLE 5.2 isochronous receive.
     The C3 is sold as BLE 5.0, which has no isochronous channels,
     yet esp32c3-iso receives Auracast on a C3 and plays it through I2S,
     see "Prior work" below,
     so the C3's radio can do it.
   - LE Audio unicast:
     the phone connects and streams over a connected isochronous stream.
     It needs the whole LE Audio host stack beside LC3,
     and connected isochronous streams,
     which esp32-p4-c6-le-audio runs on the C6 as a central, see "Prior work" below;
     a speaker is their peripheral, which no project found runs on silicon.
   - A protocol of our own over BLE,
     with a sender of our own on a computer or a phone.
     PCM at 44.1 kHz, 16 bits, stereo is 1411 kbit/s,
     which BLE's 2M PHY does not carry in practice,
     so the stream is compressed.
   - Basic Rate on a BLE radio, see "Bluetooth Classic on a BLE radio" below,
     which another project has made play to a speaker from an ESP32-C6.
   - A chip with a BR/EDR controller.
     rvuos runs on the Pico 2 W, an RP2350 with a CYW43439,
     whose Bluetooth is dual mode, BR/EDR and LE,
     and whose vendor firmware, which rvuos loads, answers HCI
     (rvuos's `user/wifi/BT.md`).
     A2DP there needs a host and an SBC decoder of our own,
     and no controller.
     The price is the radio's closed firmware.
2. **Which chip.**
   The ESP32-C6 has BLE only, as the C3 has, so it does not bring A2DP either.
   For a speaker on rvuos it is still ahead of the C3:
   - rvuos runs on it already (`make BOARD=esp32c6`), while the C3 needs a port;
   - rvuos drives its PHY and BLE baseband with code of its own
     (rvuos's `user/radio/esp32c6/`), while on the C3 that is for esp-open-radio's work to teach, see "Prior work" below;
   - its core is RV32IMAC, which rvuos builds for;
   - its 512 KiB of SRAM lie at one address;
   - Espressif lists it as Bluetooth LE 5.3 certified, against the C3's 5.0.
     esp32-p4-c6-le-audio runs connected isochronous streams on it, see "Prior work" below.
   Boards with a C6 and a built-in 0.42" OLED are rarer;
   a display can be wired over I2C instead.

   The ESP32-C5 has BLE only too, Bluetooth 5 (LE) in Espressif's words,
   its certified version unchecked here.
   Its BLE baseband is of the C6's family:
   the same `bt_v3_2` block, grown by 0xA8 bytes (rvuos's `user/radio/esp32c5/hw/README.md`).
   Against the C6 it has:
   - a faster core, 240 MHz against 160 MHz;
   - 384 KiB of SRAM against 512 KiB,
     and in some packages, as the C5HR8 of Seeed's XIAO ESP32-C5, 8 MiB of PSRAM,
     which rvuos grants with `PSRAM=1`;
   - a radio rvuos has come less far with:
     its PHY still starts through Espressif's `libphy.a`, and rvuos has not brought its BLE baseband up.
3. **The amplifier and the speaker.**

## Where the code lives

rvuos is the operating system and nothing more:
its kernel, its libraries and its build, at the commit `README.md` names, with the patches of `rvuos-patches/`.
Everything of the speaker lives in this repository,
the radio's driver included, since the radio is part of the speaker.

- `radio/esp32c6/` is rvuos's ESP32-C6 radio driver, copied from rvuos's `user/radio/esp32c6/`,
  so that it changes with the speaker; `radio/README.md` says from which commit.
- The build is rvuos's own, run from its checkout, `../rvuos` by default, by this repository's `Makefile`.
  `rvuos.mk` includes rvuos's `Makefile` and gives the driver here the include paths rvuos gives its own `user/`,
  and `RADIO_ESP` points rvuos's radio rules at the copy.
- What the speaker needs of the operating system and rvuos lacks is changed in rvuos, in its own conventions and checks,
  as commits on a branch of its checkout, kept here as `git format-patch` makes them, `rvuos-patches/`,
  since this repository cannot name a commit of rvuos's that rvuos's own repository does not hold;
  `make rvuos` applies them, and the build warns of a checkout whose tree is not theirs.
  They are the operating system's, never the speaker's: I2S lent as a device, a DMA transfer that loops,
  and a child made with more regions.
  Open: whether rvuos takes them, after which `README.md` names its commit alone again.
- A board port, as the C3's would be, still belongs in rvuos.

No ESP-IDF: the speaker takes no SDK, and needs clang, lld, the LLVM tools, Python and esptool, as rvuos does.
rvuos still links part of Espressif's `libphy.a`, which its `tools/esp-fetch.py` fetches, about 225 KB, outside the tree.
So the way of esp32-p4-c6-le-audio, see "Prior work", is closed here:
its Basic Rate hands packets to Espressif's controller, which only runs under ESP-IDF.
Its portable `br_ll/` still applies; what sends and receives on the radio is to be written on the BT MAC's packet engine, btmac,
which rvuos knows only from Espressif's RF test firmware, see `radio/esp32c6/hw/btbb.md`.

## Basic Rate on the ESP32-C6's scheduler

This driver sends and receives BLE packets through the BLE scheduler in hardware, with no controller,
see `radio/esp32c6/hw/btsched.md`:
the PC hears its advertisement, and it receives the advertisers around it.
Basic Rate goes the same way, as esp32-p4-c6-le-audio's does through Espressif's controller:
raw items on the 1 MHz grid, the hardware's whitening off,
the correlator on the 32 low bits of a sync word, the rest of each packet in software.
Its portable `br_ll/` is the engine above the radio.

The layers are modules of their own, each with one job, and `radio/esp32c6/prog/speaker.c` only joins them:
`radio/br_c6/` turns the engine's requests into the scheduler's items and gives back what they caught;
`radio/br_ll/` is the baseband; `radio/lmp/` the link manager;
`radio/a2dp/sink.c` L2CAP, SDP and AVDTP, which hands up whole SBC frames; `radio/a2dp/sbc.c` decodes them.
What the bench measured is fixed in the code, not left to configuration:
the items' times are constants of `br_c6.c`,
the receiver's capture is 200 bytes, `BR_RX_LEN_TARGET`, enough for the PC's 3-slot packets,
and the link manager offers the peer the slots the receiver takes and says LMP_setup_complete before pairing.
Each was a key of the program while it was being found, and each had one value that worked;
`radio/esp32c6/hw/btsched.md` keeps the runs that found them.

**The speaker is the baseband's master: it pages the phone.**
A slave receives on the master's access code, and the correlator takes the length of what follows
from that sync word's fifth byte, so a slave's reception is bounded by a byte of the phone's address.
As master the speaker receives on its own access code, and picks an address whose byte lets a DH3 packet in whole.
A2DP's roles do not follow the baseband's: the speaker is the sink and the acceptor of the stream either way,
as a speaker that reconnects to its phone already pages it.
Open: how a phone that has never met the speaker is first paired,
whether the user makes the phone discoverable and the speaker inquires and pages it,
or the speaker takes the slave's role for that once, with whatever the phone's address allows,
and asks for a role switch.

Where it stands, `radio/esp32c6/hw/btsched.md` says run by run:
the C6 pages the PC, pairs with Secure Simple Pairing, encrypts with E0,
answers SDP as an A2DP sink, takes the PC's AVDTP configuration and start,
and receives SBC that decodes to what the PC played.
The decoder is fixed point, as the core has no FPU, and takes some 30 % of it at 48 kHz.
Open: the link key kept in flash, so that a bonded PC is not paired again.

## The sound out on the ESP32-C6

**I2S, its clock and a channel of the GDMA are the program's; the pins are the root task's.**
rvuos lends I2S as it lends SPI2, and with it the two words of PCR that make its transmit clock, eight bytes,
since neither 44.1 nor 48 kHz comes from the crystal or PLL_F160M by a whole divider,
and the stream, not the board, says the rate.
I2S has no register the CPU writes samples into, so the GDMA feeds it, through a channel the kernel lends.
The root task routes the DAC's pins, as "The DAC on the development board" wires them, to I2S's signals,
as it sets the RF switch: the wiring is the board's, and the program only plays.
The program's process takes ten regions, I2S and its clock beside the eight a radio program has.

**The channel loops over a ring, and the clock says where it is.**
A transfer may start only once the last has ended, so passes one after another would leave the DAC a gap at each:
rvuos's `DMA_LOOP` has the channel read a ring of 32736 bytes, the longest transfer, round and round, 170 ms at 48 kHz.
The program cannot read where the channel is, and needs not:
I2S's clock is exact against the crystal the core's counter comes from, `radio/esp32c6/hw/i2s.md` measured to some 15 ppm,
so the frame playing is the time since the start times the rate.
The writer keeps 100 ms ahead of it, and never within some 5 ms of it, what the GDMA and I2S read ahead;
behind the reader the ring is made silent, so a reader that catches up plays silence, not what played a lap before.
I2S is the master, in Philips' format, 16-bit samples in 16-bit slots, BCK 32 times the rate,
which is what the UDA1334A takes with its pins left open, as "The DAC" says.

**The speaker decodes a frame each turn of its loop.**
The sink hands up SBC frames, which a queue holds, and the loop decodes one each turn and writes it to the ring,
so the radio's items keep their turns between frames of some 0.8 ms;
the first frame of a rate starts I2S at it.

Open:
- The source's clock and the DAC's differ by their crystals, some tens of ppm, which nothing makes up for:
  the ring's lead drifts until it drops a write that does not fit or the reader catches up,
  each a jump in the sound, minutes apart at such a difference.
  Matching the rates, by a sample left out or doubled now and then, or by resampling, is to be decided.
- The speaker playing the PC's stream has not been heard yet: `tone`'s sine has been played, and the stream's path built, untried.

## Testing

Development runs on an ESP32-C6FH4, revision v0.2, with 4 MB of embedded flash,
on its own USB Serial/JTAG (esptool's `chip-id`, 2026-12-19).
rvuos's demo passes on it (`make BOARD=esp32c6 test`, 2026-12-19).

The other side of the air is the development PC's adapter,
an Intel 8087:0026, dual mode, under BlueZ 5.88.
`bluetoothctl` scans for BLE as an ordinary user,
and BlueZ offers A2DP's sink and source,
so the PC can be the speaker's phone and, later, the source's speaker.
`tools/bt-agent.py` is BlueZ's agent while a test runs, so that pairing and authorizing the speaker need nobody at the PC;
it answers for the speaker's address alone.

### The DAC on the development board

The ESP32-C6 sits on Seeed's XIAO ESP32-C6.
Its header pins map to GPIOs as Seeed's wiki gives them
("Getting Started with Seeed Studio XIAO ESP32C6", Pin Map):
D0 to D2 are GPIO0 to GPIO2, the header's only ADC inputs,
D3 is GPIO21, D4 GPIO22, D5 GPIO23, D6 GPIO16, D7 GPIO17,
D8 GPIO19, D9 GPIO20 and D10 GPIO18.
GPIO3 and GPIO14 drive the board's RF switch,
GPIO9 its BOOT button and GPIO15 its user LED;
none of them reaches a header pin.

The DAC is wired as built on the board, 2026-12-19:

| Breakout | XIAO | GPIO |
|---|---|---|
| WSEL | D10 | GPIO18 |
| DIN | D9 | GPIO20 |
| BCLK | D8 | GPIO19 |
| VIN | 5V | |
| GND | GND | |

The C6 routes I2S's signals to any GPIO through its GPIO matrix
(ESP32-C6 Technical Reference Manual, "IO MUX and GPIO Matrix"),
so which of D8 to D10 carries which line is for the program to follow.
The three lines avoid:

- the strapping pins, GPIO4, GPIO5, GPIO8, GPIO9 and GPIO15
  (ESP32-C6 datasheet, "Strapping Pins"),
  none of which is on D8 to D10;
- D6 and D7, UART0's TXD and RXD,
  where the ROM prints its boot messages;
- D0 to D2, left free for the ADC.

MUTE, PLL, SF0, SF1, SCLK and DEEM are left open, at the breakout's defaults,
see "The DAC: UDA1334ATS on Adafruit's breakout".
The 5V pin carries USB's VBUS.
Unconfirmed: that it carries nothing when the board runs on a battery,
in which case VIN moves to 3V3.

## Bluetooth Classic on a BLE radio

A2DP needs no EDR.
Basic Rate carries about 723 kbit/s in its longest packets, DH5,
and SBC at high quality takes about 330 kbit/s.
Basic Rate and BLE's 1M PHY share GFSK at 1 Msymbol/s in the same band,
and the same whitening polynomial, x^7 + x^4 + 1.
Ubertooth receives Basic Rate on a radio not made for Bluetooth,
so a generic GFSK radio can hear it.

What differs at the radio, each a question for the silicon:

- the modulation index, about 0.32 against BLE's 0.5:
  the transmitter's deviation has to be settable,
  and the receiver likely demodulates the smaller deviation with less sensitivity;
- the channels, 79 at 1 MHz spacing against BLE's 40 at 2 MHz;
- the hopping, a channel per 625 us slot, up to 1600 hops a second,
  which leaves about 250 us to retune,
  with transmissions on the slot boundaries;
- the sync word, 64 bits against BLE's 32-bit access address:
  a hardware correlator could match part of it and software check the rest;
- forward error correction at rate 1/3 and 2/3, and another CRC,
  which software computes at 160 MHz with room to spare.

What differs above the radio, and where most of the work is:
a Basic Rate controller written from nothing,

- page scan, so that a phone can connect,
- LMP, the link manager protocol,
- Secure Simple Pairing, ECDH on P-256,
  for which rvuos has elliptic-curve code in the ESP32-C6's WPA3 station,
- encryption, E0 or AES-CCM,

and a host: L2CAP, SDP, AVDTP, A2DP and an SBC decoder.
The host is well described by the specification;
the controller is the harder part, as it has to work with phones that are strict about timing.

## Prior work

What others have done on these radios, as of 2026-12-19, from each project's own README and documents.
None of the claims is checked here.
No project found makes a BLE-only chip an A2DP sink.

### esp32c3-iso

[jankawulok/esp32c3-iso](https://github.com/jankawulok/esp32c3-iso), Apache-2.0, last change 2026-12-10,
receives Auracast on an ESP32-C3 and plays it through I2S:

- It extends Espressif's controller, hooked under ESP-IDF v6.1,
  to receive unencrypted broadcast isochronous streams on the 2M PHY,
  one or two at a 10 ms interval, LC3 at 16 to 48 kHz.
- Its `auracast_speaker` example takes a phone's choice of broadcast over LE Audio's GATT services (BASS, PACS, VCS)
  and drops the phone's connection while it plays.
- It reports playback on silicon for one stream and for two in stereo,
  and the phone's side tried in an emulator only;
  its last commit calls its dropouts reduced, not fixed.
- Its default wiring to a DAC is WS GPIO1, BCLK GPIO2, DATA GPIO3.

### esp-open-radio

[simantic-dev/esp-open-radio](https://github.com/simantic-dev/esp-open-radio), MIT, last change 2026-12-17,
is an open BLE controller for the ESP32-C3 that drives the radio's registers itself:

- It works as a peripheral, with connections, pairing and encryption, against a Mac and an iPhone,
  and as a central for one link.
- It has no 2M PHY, no extended or periodic advertising and no isochronous channels.
- It still calibrates the radio through Espressif's `libphy`.
- It writes down what it measured of the C3's BLE registers,
  which is what a port of rvuos to the C3 would need of the radio.

### tab5-a2dp

[ProgrammingAce/tab5-a2dp](https://github.com/ProgrammingAce/tab5-a2dp), last change 2026-11-13,
is the first project to send A2DP over Basic Rate from an ESP32-C6,
from the Direct Test Mode's framing,
with Wi-Fi and BLE off while it does.
It carries no license, so its code is not ours to use.

### Others

- [sskoog/ble_audio](https://github.com/sskoog/ble_audio) tried Auracast on the C6 and the S3 with Espressif's controller,
  and moved to LC3 over Wi-Fi broadcast, ESP-NOW, to speakers of its own.
- [ermacv/open-esp-radio](https://github.com/ermacv/open-esp-radio) runs Wi-Fi on the ESP32-S31 without Espressif's binaries;
  of BLE it has register facts only.
- [ESPwn32](https://www.s3.eurecom.fr/docs/woot23_cayre.pdf), Cayre, WOOT 2023,
  takes apart the BLE hardware and software of ESP32 chips.

### esp32-p4-c6-le-audio

[ernimen7/esp32-p4-c6-le-audio](https://github.com/ernimen7/esp32-p4-c6-le-audio), MIT, release 0.2.1 of 2026-11-16,
sends audio from an ESP32-P4 through the ESP32-C6 of an M5Stack Tab5
to LE Audio earbuds and, experimentally, to Bluetooth Classic speakers and headphones.
Its README, CHANGELOG and `docs/bt-classic-soft-br.md` (in Polish) say:

- LE Audio unicast works:
  a CIS link layer of its own, hooked into Espressif's closed controller,
  streams LC3 stereo to Galaxy Buds3 Pro, with 0.016 % and 0.07 % of SDUs lost over 15 minutes.
  The C6's radio carries isochronous traffic; the stock controller only lacks the scheduling.
- Basic Rate works on the C6's BLE radio, "Soft-BR":
  inquiry, page, Secure Simple Pairing or a PIN, E0 encryption, SDP, AVDTP and A2DP with SBC at 44.1 kHz,
  in DH1 and DH3 packets, bitpool 20 to 34,
  0 of 21 554 media packets lost in 6 minutes,
  with one speaker and one pair of headphones.
- How, on the radio:
  - the synthesizer is calibrated on a 1 MHz grid, and a 1 MHz channel index tunes `2402 + n` MHz;
  - a raw mode of the scheduler sends and receives with whitening off;
  - sent packets are built whole in software, the 64-bit sync word inside a BLE payload;
  - received packets are caught by the 32-bit correlator on the sync word's low half,
    and the modem takes the length from the sync word's fifth byte, `(LAP >> 6) & 0xFF`,
    so the project picks its own address to make that byte 46.
- Unsolved:
  the modulation index stays BLE's 0.5,
  as scaling the Gaussian filter's coefficients at 0x600A20E0 by 0.64 broke the links;
  longer payloads are refused more often;
  about 30 % of exchanges get no answer.

What it means for this speaker:

- The project is a source and a central, where a speaker is a sink and a peripheral.
  Inquiry scan, page scan and the peripheral's side of a link are not done there.
- A peripheral receives on the sync word of the central's address, the phone's,
  so the length the modem reads from it is not ours to choose,
  and the phone's DH3 or DH5 packets may be cut short.
  Ways around it, all unconfirmed:
  a role switch that makes the speaker the central,
  or a fixed receive length, which rvuos, driving the baseband itself, may find.
- It runs on ESP-IDF, with Espressif's controller hooked at link time;
  its C6 adapter does not carry over to rvuos, which has no such controller.
  Its `br_ll/` does: a portable C11 engine,
  with the hopping, the access code, E0, SAFER+ and SSP's functions,
  tested against the Core specification's sample data, and a simulator.

On the ESP32-C6, rvuos already has the tools to test the radio's questions:
it drives the transmitter a sample at a time (rvuos's `user/radio/esp32c6/prog/txdc.c` and `prog/player.c`)
and captures what the receiver hears (`prog/sampler.c`).
The C3 has none of them yet.
