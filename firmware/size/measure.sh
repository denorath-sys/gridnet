#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# How much of the GD32VF103CBT6 is taken? See README.md.
#     firmware/size/measure.sh <directory for the downloads, some 600 MB>
set -eu
here=$(cd "$(dirname "$0")" && pwd)
. "$here/../terminal/zephyr.sh" "$1"
# The firmware does without it now.
fetch fatfs fatfs 16245c7c41d2b79e74984f49b5202551786b8a9b
modules="$modules;$w/fatfs"
build() { # <name> <files> [options]
	rm -rf "build_$1"
	{ cmake -GNinja -S "$here" -B "build_$1" -DBOARD=longan_nano "-DZEPHYR_MODULES=$modules" \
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

printf '%-10s %7s %7s\n' '' flash ram
for n in system lfs sd console forth archive ui display keyboard; do
	printf '%-10s %7d %7d\n' $n "$(stat -c %s build_$n/zephyr/zephyr.bin)" \
		"$(sed -n 's/^ *RAM: *\([0-9]*\) B.*/\1/p' $n.log | tail -1)"
done
