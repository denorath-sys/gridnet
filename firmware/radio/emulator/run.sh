#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# Runs the real programs of the ESP32-C3 against each other: see street.c. About three minutes.
#     firmware/radio/emulator/run.sh <the directory of ../build.sh>
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
"$here/../build.sh" "$1" emulated
w=$(cd "$1" && pwd)
# Newer than what ESP-IDF v5.4 comes with: that one loses interrupts of the timer and the UART.
version=esp_develop_9.2.2_20260417
[ -d "$w/$version" ] || {
	curl -sSfL -o "$w/qemu.tar.xz" "https://github.com/espressif/qemu/releases/download/esp-develop-9.2.2-20260417/qemu-riscv32-softmmu-$version-x86_64-linux-gnu.tar.xz"
	echo "547f03e04701a92cbb699f7f7d015adc1f5b5ef93cbb94c0dd9b7107e2d84e77  $w/qemu.tar.xz" | sha256sum -c --quiet
	mkdir "$w/$version"
	tar -xJf "$w/qemu.tar.xz" -C "$w/$version"
}
src=$here/../../src
includes=$(for d in "$src"/*/; do echo "-I$d"; done)
# shellcheck disable=SC2086
cc -std=c11 -O1 -g -Wall -Wextra -fsanitize=address,undefined $includes -I"$src/../lib/monocypher" \
	"$here/street.c" "$src/console/screen.c" "$src/console/wire.c" "$src/protocol/crc16.c" -o "$w/street"
mkdir -p "$w/street.d"
cp "$w/terminal_emulated.bin" "$w/adapter_emulated.bin" "$w/street.d"
"$w/street" "$w/$version/qemu/bin/qemu-system-riscv32" "$w/street.d"
