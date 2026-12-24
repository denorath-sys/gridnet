# SPDX-License-Identifier: GPL-3.0-only
# The program for the keyboard's CH32V203K8T6. Needs gcc-riscv64-unknown-elf.
#     make            build/keyboard.bin, to be written to 0x08000000
#     make test       runs it on a stand-in for the chip; needs Python 3 with unicorn
CROSS ?= riscv64-unknown-elf-
PYTHON ?= python3
CFLAGS = -march=rv32imac_zicsr -mabi=ilp32 -std=gnu99 -Os -ffreestanding -ffunction-sections -Wall -Wextra -Wpedantic -Wconversion \
	-Wshadow -Werror

.PHONY: all test clean
all: build/keyboard.bin

build/keyboard.elf: main.c scan.c start.S scan.h link.ld
	@mkdir -p build
	$(CROSS)gcc $(CFLAGS) main.c scan.c start.S -nostdlib -Wl,-T,link.ld,--gc-sections,--no-warn-rwx-segments -lgcc -o $@
	$(CROSS)size $@

build/keyboard.bin: build/keyboard.elf
	$(CROSS)objcopy -O binary $< $@

test: build/keyboard.bin
	$(MAKE) -C ../tests build/libgridnet.so
	$(PYTHON) test_chip.py

clean:
	rm -rf build
