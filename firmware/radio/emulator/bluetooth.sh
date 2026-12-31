#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# Runs the real program of the Terminal's ESP32-C3 against keyboards made of software: see bluetooth.py.
# Run run.sh first, which fetches QEMU. About a minute.
#     firmware/radio/emulator/bluetooth.sh <the directory of ../build.sh>
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
"$here/../build.sh" "$1" bluetooth
w=$(cd "$1" && pwd)
qemu=$(ls "$w"/esp_develop_*/qemu/bin/qemu-system-riscv32)
[ -x "$w/bumble/bin/python" ] || {
	python3 -m venv "$w/bumble"
	"$w/bumble/bin/pip" install -q bumble==0.0.236
}
jobs=()
for part in way refused another onoff; do
	mkdir -p "$w/bluetooth.d/$part"
	"$w/bumble/bin/python" "$here/bluetooth.py" "$qemu" "$w/terminal_bluetooth.bin" "$w/bluetooth.d/$part" "$part" \
		> "$w/bluetooth.d/$part.log" 2>&1 &
	jobs+=($!)
done
failed=0
for job in "${jobs[@]}"; do
	wait "$job" || failed=1
done
cat "$w"/bluetooth.d/*.log
exit $failed
