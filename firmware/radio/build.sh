#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# Builds the programs of the two ESP32-C3, for the Terminal and for the Adapter, and the bench
# program for the first start of an Adapter (docs/bring-up.md). Needs git,
# cmake, ninja and python3 with venv.
#     firmware/radio/build.sh <directory for ESP-IDF, some 3 GB, and for the results> [emulated|bluetooth]
# "emulated" are those for emulator/run.sh, and "bluetooth" the one for emulator/bluetooth.sh.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
w=$(cd "$1" && pwd)
version=v5.4.2
[ -f "$w/idf/export.sh" ] || git clone -q --depth 1 -b $version https://github.com/espressif/esp-idf "$w/idf"
[ -f "$w/idf/.complete" ] || {
	git -C "$w/idf" submodule update -q --init --depth 1 --jobs 6
	touch "$w/idf/.complete"
}
export IDF_PATH=$w/idf IDF_TOOLS_PATH=$w/tools IDF_PYTHON_ENV_PATH=$w/tools/venv IDF_PYTHON_CHECK_CONSTRAINTS=no
export IDF_COMPONENT_MANAGER=0 ESP_ROM_ELF_DIR=$w/tools # only for gdb, but it insists
[ -d "$w/tools/tools/riscv32-esp-elf" ] || python3 "$IDF_PATH/tools/idf_tools.py" --non-interactive install riscv32-esp-elf
[ -f "$w/tools/venv/.complete" ] || {
	python3 -m venv "$w/tools/venv"
	"$w/tools/venv/bin/pip" install -q -r "$IDF_PATH/tools/requirements/requirements.core.txt"
	touch "$w/tools/venv/.complete"
}
PATH=$w/tools/venv/bin:$(echo "$w"/tools/tools/riscv32-esp-elf/*/riscv32-esp-elf/bin):$PATH

build() { # <role> [emulated|bluetooth]
	local out=$w/build_$1${2:+_$2} role=${1^^}
	mkdir -p "$out"
	cp "$here/sdkconfig.defaults" "$out/defaults"
	echo "CONFIG_GRIDNET_$role=y" >> "$out/defaults"
	# It runs on a battery, and QEMU cannot sleep.
	[ "$1${2:-}" != terminal ] || cat "$here/sdkconfig.bluetooth" "$here/sdkconfig.battery" >> "$out/defaults"
	[ -z "${2:-}" ] || echo "CONFIG_GRIDNET_EMULATED=y" >> "$out/defaults"
	# The real NimBLE, but its controller is at the other end of UART1.
	[ "${2:-}" != bluetooth ] || {
		cat "$here/sdkconfig.bluetooth"
		echo "CONFIG_BT_CONTROLLER_DISABLED=y"
	} >> "$out/defaults"
	[ -f "$out/build.ninja" ] && cmp -s "$out/defaults" "$out/defaults.used" || {
		rm -f "$out/sdkconfig"
		cmake -GNinja -S "$here" -B "$out" -DIDF_TARGET=esp32c3 "-DSDKCONFIG=$out/sdkconfig" \
			"-DSDKCONFIG_DEFAULTS=$out/defaults" -DPYTHON_DEPS_CHECKED=1 -DESP_PLATFORM=1 > "$out.log" 2>&1 ||
			{ tail -30 "$out.log" >&2; return 1; }
		cp "$out/defaults" "$out/defaults.used"
	}
	ninja -C "$out" > "$out.log" 2>&1 || { grep -A8 'error:\|undefined\|overflowed\|Error' "$out.log" | head -60 >&2; return 1; }
	grep -A4 "$here.*warning:" "$out.log" || true
	(cd "$out" && python3 -m esptool --chip esp32c3 merge_bin -o "$w/$1${2:+_$2}.bin" --fill-flash-size 4MB \
		@flash_args) > "$out.merge.log" 2>&1 || { cat "$out.merge.log" >&2; return 1; }
	printf '%s: %s bytes of 1572864\n' "$w/$1${2:+_$2}.bin" "$(stat -c %s "$out/gridnet_radio.bin")"
}
[ "${2:-}" != bluetooth ] || { build terminal bluetooth; exit; }
build terminal "${2:-}" & a=$!
build adapter "${2:-}" & b=$!
[ -n "${2:-}" ] || build bench & c=$!
wait $a && wait $b && wait $c
