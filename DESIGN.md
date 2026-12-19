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
   - A different radio or chip, with BR/EDR.
2. **Where the speaker's programs live.**
   A board port belongs in rvuos itself.
   The speaker's programs could live here,
   if rvuos's build learns to take programs from outside its tree,
   or in rvuos's `user/`, as its other applications do.
3. **The amplifier and the speaker.**
