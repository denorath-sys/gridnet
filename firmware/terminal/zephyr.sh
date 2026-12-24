# SPDX-License-Identifier: GPL-3.0-only
# For build.sh and ../size/measure.sh: fetches Zephyr into the directory $1 and goes there.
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
modules="$w/hal;$w/littlefs;$w/fatfs"
