#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# Builds the Terminal's firmware. Needs riscv64-unknown-elf-gcc, cmake, ninja, dtc and python3.
#     firmware/terminal/build.sh <directory for Zephyr, some 600 MB, and for the result>
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/zephyr.sh" "$1"
out=$w/build_terminal
[ -f "$out/build.ninja" ] || cmake -GNinja -S "$here" -B "$out" -DBOARD=longan_nano "-DZEPHYR_MODULES=$modules" \
	"-DDTC_OVERLAY_FILE=$here/terminal.overlay" -DEXTRA_CFLAGS=-msave-restore > "$out.log" 2>&1 ||
	{ cat "$out.log" >&2; exit 1; }
ninja -C "$out" > "$out.log" 2>&1 || { grep -A5 'error:' "$out.log" >&2; exit 1; }
grep -A3 'warning:' "$out.log" || true
grep -E 'FLASH:|RAM:' "$out.log" || true

# The bootloader has to fit in front of it: firmware/size/README.md.
flash=$(stat -c %s "$out/zephyr/zephyr.bin")
room=$((128 * 1024 - 22 * 1024))
echo "$out/zephyr/zephyr.bin: $flash bytes, $((room - flash)) left beside the bootloader"
[ "$flash" -le "$room" ]
