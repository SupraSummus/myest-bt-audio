# The speaker's radio programs, built and run against a checkout of rvuos,
# see DESIGN.md, "Where the code lives".
#
#   make rvuos                                  clone rvuos at the commit README.md names into RVUOS
#   make build PROG=name                        build radio/esp32c6/prog/name.c and the root task that runs it
#   make radio PROG=name RADIO_CONFIG=file      write them into the ESP32-C6 on PORT, run, and print the log
#
# RVUOS is the checkout, ../rvuos by default; the build's files stay in its build/.
# The log of the last run is $(RVUOS)/build/esp32c6/radio-run.log.

RVUOS ?= ../rvuos
RVUOS_COMMIT := $(shell sed -n 's/.*at commit `\([0-9a-f]*\)`.*/\1/p' README.md)
RVUOS_URL := https://github.com/SupraSummus/rvuos.git
HERE := $(CURDIR)
RVUOS_MAKE = $(MAKE) -C $(RVUOS) -f $(HERE)/rvuos.mk BOARD=esp32c6 RADIO_ESP=$(HERE)/radio/esp32c6

.PHONY: build radio rvuos check-rvuos

build: check-rvuos
	$(if $(PROG),,$(error name a program of radio/esp32c6/prog/: PROG=name))
	$(RVUOS_MAKE) build/esp32c6/radio-$(PROG).bin build/esp32c6/kernel-wifi-esp32c6.bin

radio: check-rvuos
	$(RVUOS_MAKE) radio PROG=$(PROG) $(if $(RADIO_CONFIG),RADIO_CONFIG=$(abspath $(RADIO_CONFIG)))

check-rvuos:
	@test -d $(RVUOS) || { echo "no rvuos at $(RVUOS): make rvuos, or name it with RVUOS=" >&2; exit 1; }
	@test "$$(git -C $(RVUOS) rev-parse HEAD)" = "$(RVUOS_COMMIT)" || \
		echo "warning: rvuos at $(RVUOS) is not at $(RVUOS_COMMIT), which README.md names" >&2

rvuos:
	git clone $(RVUOS_URL) $(RVUOS)
	git -C $(RVUOS) checkout $(RVUOS_COMMIT)
