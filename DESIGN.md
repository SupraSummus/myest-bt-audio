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
     so this rests on whether a link layer of our own can keep their timing on the C3's radio;
     unconfirmed.
   - LE Audio unicast:
     the phone connects and streams over a connected isochronous stream.
     It needs the whole LE Audio host stack beside LC3,
     and the same unconfirmed isochronous support.
   - A protocol of our own over BLE,
     with a sender of our own on a computer or a phone.
     PCM at 44.1 kHz, 16 bits, stereo is 1411 kbit/s,
     which BLE's 2M PHY does not carry in practice,
     so the stream is compressed.
   - Basic Rate on a BLE radio, see "Bluetooth Classic on a BLE radio" below.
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
     (rvuos's `user/radio/esp32c6/`), while the C3's radio is unknown;
   - its core is RV32IMAC, which rvuos builds for;
   - its 512 KiB of SRAM lie at one address;
   - Espressif lists it as Bluetooth LE 5.3 certified, against the C3's 5.0.
     Whether a link layer of our own keeps isochronous timing on its radio is unconfirmed all the same.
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
3. **Where the speaker's programs live.**
   A board port belongs in rvuos itself.
   The speaker's programs could live here,
   if rvuos's build learns to take programs from outside its tree,
   or in rvuos's `user/`, as its other applications do.
4. **The amplifier and the speaker.**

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

On the ESP32-C6, rvuos already has the tools to test the radio's questions:
it drives the transmitter a sample at a time (rvuos's `user/radio/esp32c6/prog/txdc.c` and `prog/player.c`)
and captures what the receiver hears (`prog/sampler.c`).
The C3 has none of them yet.
