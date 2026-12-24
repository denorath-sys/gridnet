#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# How much of the GD32VF103CBT6 is taken? See README.md.
#     firmware/size/measure.sh <directory for the downloads, some 600 MB>
set -eu
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"; cd "$1"; w=$PWD
fetch() { # <directory> <repository> <revision>
	[ -d "$1" ] && return
	git init -q "$1.part"
	git -C "$1.part" fetch -q --depth 1 "https://github.com/zephyrproject-rtos/$2" "$3"
	git -C "$1.part" checkout -q FETCH_HEAD
	mv "$1.part" "$1"
}
fetch zephyr zephyr v4.1.0 &
fetch hal hal_gigadevice 2994b7dde8b0b0fa9b9c0ccb13474b6a486cddc3 &
fetch littlefs littlefs ed0531d59ee37f5fb2762bcf2fc8ba4efaf82656 &
fetch fatfs fatfs 16245c7c41d2b79e74984f49b5202551786b8a9b &
for job in $(jobs -p); do wait "$job"; done
[ -d venv ] || { python3 -m venv venv; venv/bin/pip -q install pyelftools pyyaml pykwalify packaging anytree west; }

export PATH=$w/venv/bin:$PATH ZEPHYR_BASE=$w/zephyr ZEPHYR_TOOLCHAIN_VARIANT=cross-compile
export CROSS_COMPILE=$(command -v riscv64-unknown-elf-gcc | sed 's/gcc$//')
build() { # <name> <files> [options]
	rm -rf "build_$1"
	{ cmake -GNinja -S "$here" -B "build_$1" -DBOARD=longan_nano "-DZEPHYR_MODULES=$w/hal;$w/littlefs;$w/fatfs" \
		"-DCONF_FILE=$2" "-DDTC_OVERLAY_FILE=$here/app.overlay" \
		-DEXTRA_CFLAGS=-msave-restore ${3:-} && ninja -C "build_$1"; } > "$1.log" 2>&1 ||
		{ echo "failed: $w/$1.log" >&2; return 1; }
}
build system "base.conf" &
build lfs "base.conf;lfs.conf" &
build sd "base.conf;lfs.conf;sd.conf" &
build console "base.conf;lfs.conf;sd.conf" -DCONSOLE=1 &
build forth "base.conf;lfs.conf;sd.conf" "-DCONSOLE=1 -DFORTH=1" &
build archive "base.conf;lfs.conf;sd.conf" "-DCONSOLE=1 -DFORTH=1 -DARCHIVE=1" &
build ui "base.conf;lfs.conf;sd.conf" "-DCONSOLE=1 -DFORTH=1 -DARCHIVE=1 -DUI=1" &
build display "base.conf;lfs.conf;sd.conf" "-DCONSOLE=1 -DFORTH=1 -DARCHIVE=1 -DUI=1 -DDISPLAY=1" &
build keyboard "base.conf;lfs.conf;sd.conf" "-DCONSOLE=1 -DFORTH=1 -DARCHIVE=1 -DUI=1 -DDISPLAY=1 -DKEYBOARD=1" &
for job in $(jobs -p); do wait "$job"; done

mkdir -p boot
sed 's/^\(#define FF_FS_READONLY\).*/\1 1/; s/^\(#define FF_FS_MINIMIZE\).*/\1 3/; s/^\(#define FF_USE_MKFS\).*/\1 0/
	s/^\(#define FF_FS_REENTRANT\).*/\1 0/; s/^\(#define FF_FS_NORTC\).*/\1 1/; s/^\(#define FF_FS_TINY\).*/\1 1/
	s/^\(#define FF_USE_LFN\).*/\1 1/; s/^\(#define FF_MAX_LFN\).*/\1 64/; s/^\(#define FF_CODE_PAGE\).*/\1 437/' \
	fatfs/include/ffconf.h > boot/ffconf.h
cp fatfs/ff.c fatfs/ffunicode.c fatfs/include/ff.h fatfs/include/diskio.h boot/ 2>/dev/null ||
	find fatfs -name ff.c -o -name ffunicode.c -o -name ff.h -o -name diskio.h | xargs cp -t boot
riscv64-unknown-elf-gcc -march=rv32imac_zicsr -mabi=ilp32 -Os -msave-restore -ffunction-sections -fdata-sections \
	-specs=picolibc.specs -nostartfiles -Wl,--gc-sections,--unresolved-symbols=ignore-all,--no-warn-rwx-segments \
	-Iboot "-I$here/../lib/monocypher" boot/ff.c boot/ffunicode.c "$here/bootloader/bootloader.c" \
	"$here"/../lib/monocypher/*.c -o boot/boot.elf

printf '%-10s %7s %7s\n' '' flash ram
for n in system lfs sd console forth archive ui display keyboard; do
	printf '%-10s %7d %7d\n' $n "$(stat -c %s build_$n/zephyr/zephyr.bin)" \
		"$(sed -n 's/^ *RAM: *\([0-9]*\) B.*/\1/p' $n.log | tail -1)"
done
printf '%-10s %7d\n' bootloader "$(riscv64-unknown-elf-size boot/boot.elf | awk 'NR == 2 { print $1 + $2 }')"
