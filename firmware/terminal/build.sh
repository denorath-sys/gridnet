#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# Builds the Terminal's firmware and its bootloader. Needs riscv64-unknown-elf-gcc, cmake,
# ninja, dtc and python3.
#     firmware/terminal/build.sh <directory for Zephyr, some 600 MB, and for the result>
# KEY: the file with the private key that signs it; without one, <directory>/key is made and
# used. VERSION: instead of that in release.txt.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
version=${VERSION:-$(cat "$here/release.txt")}
key=${KEY:+$(realpath "$KEY")}
. "$here/zephyr.sh" "$1"
key=${key:-$w/key}
python3 "$here/../bootloader/pack.py" key "$key"

out=$w/build_terminal
[ -f "$out/build.ninja" ] || cmake -GNinja -S "$here" -B "$out" -DBOARD=longan_nano "-DZEPHYR_MODULES=$modules" \
	"-DDTC_OVERLAY_FILE=$here/terminal.overlay" "-DEXTRA_CFLAGS=-msave-restore -fno-jump-tables" > "$out.log" 2>&1 ||
	{ cat "$out.log" >&2; exit 1; }
ninja -C "$out" > "$out.log" 2>&1 || { grep -A5 'error:\|overflowed' "$out.log" >&2; exit 1; }
grep -A3 'warning:' "$out.log" || true
grep -E 'RAM:' "$out.log" || true

# The bootloader. How the clocks are set up is the maker's program, as in Zephyr.
boot=$w/build_bootloader
hal=$w/hal/gd32vf103
src=$here/../src
mkdir -p "$boot"
python3 "$here/../bootloader/pack.py" header "$key" > "$boot/key.h"
riscv64-unknown-elf-gcc -march=rv32imac_zicsr -mabi=ilp32 -Os -msave-restore -ffunction-sections -fdata-sections \
	-Wall -Wextra -Wno-comment -specs=picolibc.specs -nostartfiles -Wl,--gc-sections,--no-warn-rwx-segments \
	-T "$here/../bootloader/bootloader.ld" -DGD32VF103C_START -I"$boot" -isystem "$hal/riscv/include" \
	-isystem "$hal/riscv/drivers" -isystem "$hal/standard_peripheral/include" -I"$here/../lib/monocypher" \
	-I"$src/ui" -I"$src/display" "$here"/../bootloader/{start.S,main.c} "$src"/boot/*.c "$src/display/display.c" \
	"$src/ui/ui.c" "$here"/../lib/monocypher/*.c "$hal/riscv/source/system_gd32vf103.c" -o "$boot/bootloader.elf"
riscv64-unknown-elf-objcopy -O binary "$boot/bootloader.elf" "$boot/bootloader.bin"

# For the card, and for a new board all of its flash.
room=$((20 * 1024))
python3 "$here/../bootloader/pack.py" sign "$key" "$version" "$out/zephyr/zephyr.elf" "$out/zephyr/zephyr.bin" \
	"$w/gridnet.bin"
{ cat "$boot/bootloader.bin"; head -c $((room - $(stat -c %s "$boot/bootloader.bin"))) /dev/zero | tr '\0' '\377'
	cat "$w/gridnet.bin"; } > "$w/terminal.bin"
printf '%s\n' "bootloader: $(stat -c %s "$boot/bootloader.bin") bytes of $room" \
	"$w/gridnet.bin: version $version, $(stat -c %s "$w/gridnet.bin") bytes of $((128 * 1024 - room))" \
	"$w/terminal.bin: both, for a new board"
