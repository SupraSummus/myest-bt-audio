#!/bin/sh
# Fetches Espressif's closed BLE controller for the ESP32-C6, libble_app.a, the one ESP-IDF v5.5 pins,
# into DIR (build/blelib by default), and unpacks its objects there, to be read, never linked:
# radio/esp32c6/hw/btsched.md says what was learned from it, and tools/symexec.py reads a function's register accesses.
set -e
DIR="${1:-build/blelib}"
COMMIT=250e75199e8772a9ce44c53e7747063107d36155
SHA256=fa816b02b51ae563003da5debad67ec9b80e90db9cd736bb2e0fb64224c7093b
mkdir -p "$DIR/obj"
curl -sfL -o "$DIR/libble_app.a" "https://raw.githubusercontent.com/espressif/esp32c6-bt-lib/$COMMIT/esp32c6/libble_app.a"
echo "$SHA256  $DIR/libble_app.a" | sha256sum -c -
cd "$DIR/obj" && llvm-ar x ../libble_app.a
