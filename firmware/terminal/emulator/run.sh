#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# Builds the Terminal's firmware and bootloader, and runs both on the emulated Main Board, in about a minute.
#     firmware/terminal/emulator/run.sh <directory, as for ../build.sh>
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
"$here/../build.sh" "$1"
w=$(cd "$1" && pwd)

# Updates for the bootloader: the same program under other versions, and with another key.
key=${KEY:+$(realpath "$KEY")}
key=${key:-$w/key}
pack=$here/../../bootloader/pack.py
z=$w/build_terminal/zephyr/zephyr
python3 "$pack" key "$w/strange.key" > /dev/null
python3 "$pack" sign "$key" 4095.255.255 "$z.elf" "$z.bin" "$w/newer.bin"
python3 "$pack" sign "$key" 0.0.1 "$z.elf" "$z.bin" "$w/older.bin"
python3 "$pack" sign "$w/strange.key" 4095.255.255 "$z.elf" "$z.bin" "$w/strange.bin"
cd "$here"
src=../../src
gcc -std=c99 -O2 -Wall -Wextra -Werror -D_DEFAULT_SOURCE $(printf -- '-I%s ' $src/*/) -I../../tests run.c \
	$src/{ui,archive,forth,display}/*.c $src/console/{wire,screen}.c $src/protocol/{crc16,packet}.c -o "$w/emulator"
mkdir -p "$w/shots"

jobs=()
start() { # <name> <arguments>
	local name=$1
	shift
	timeout 300 "$w/emulator" "$w" "$@" > "$w/$name.txt" 2>&1 & jobs+=("$name:$!")
}
start use use "$w/shots"
start full full 3
start update update 1 12 "$w/shots"
start protect protect 1 30
for seed in 1 2 3 4; do start "cuts$seed" cuts "$seed" 20; done
failed=0
for job in "${jobs[@]}"; do
	wait "${job#*:}" || { echo "FAILED: ${job%:*}"; failed=1; }
	echo "== ${job%:*}"
	cat "$w/${job%:*}.txt"
done
exit $failed
