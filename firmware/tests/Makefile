# Host tests of the portable firmware code. `make` runs all of them; it needs a
# C compiler and Python 3, no Zephyr and no hardware.

CC ?= cc
PYTHON ?= python3
SOURCES = $(wildcard ../src/*/*.c)
HEADERS = $(wildcard ../src/*/*.h)
LIB = ../lib/monocypher
# Other people's code, so not held to our warnings.
LIB_OBJECTS = monocypher.o monocypher-ed25519.o
CFLAGS = -std=c99 -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror $(addprefix -I,$(wildcard ../src/*)) -isystem $(LIB)
# Under the sanitizers: hostile input must not make the code read or write
# outside its buffers.
SANITIZE = -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all

TESTS = test_against_simulator test_router test_router_in_simulator test_node test_node_in_simulator test_auth test_inbox test_pairing test_console test_forth test_apps

# They do not depend on each other: `make -j` runs them side by side.
.PHONY: test clean littlefs stress stress_router stress_node stress_auth stress_storage stress_pairing stress_console stress_forth stress_archive stress_apps stress_display stress_keyboard stress_hid stress_scan stress_boot stress_card stress_plc stress_unit stress_rhythm stress_ui stress_machine $(TESTS)
test: stress stress_router stress_node stress_auth stress_storage stress_pairing stress_console stress_forth stress_archive stress_apps stress_display stress_keyboard stress_hid stress_scan stress_boot stress_card stress_plc stress_unit stress_rhythm stress_ui stress_machine $(TESTS)

stress stress_router stress_node stress_auth stress_storage stress_pairing stress_console stress_forth stress_archive stress_apps stress_display stress_keyboard stress_hid stress_scan stress_boot stress_card stress_plc stress_unit stress_rhythm stress_ui stress_machine: %: build/%
	./build/$@

$(TESTS): build/libgridnet.so
	$(PYTHON) -m unittest $@

build/pic/%.o: $(LIB)/%.c
	@mkdir -p build/pic
	$(CC) -std=c99 -O2 -fPIC -c $< -o $@

build/san/%.o: $(LIB)/%.c
	@mkdir -p build/san
	$(CC) -std=c99 $(SANITIZE) -c $< -o $@

build/libgridnet.so: peek.c $(SOURCES) $(HEADERS) $(addprefix build/pic/,$(LIB_OBJECTS))
	$(CC) $(CFLAGS) -O2 -shared -fPIC $(filter %.c %.o,$^) -o $@

build/stress_scan: ../keyboard-controller/scan.c ../keyboard-controller/scan.h
build/%: %.c $(wildcard *.h) $(SOURCES) $(HEADERS) $(addprefix build/san/,$(LIB_OBJECTS))
	$(CC) $(CFLAGS) $(SANITIZE) $(filter-out ../keyboard-controller/%,$(filter %.c %.o,$^)) -o $@

# Optional: pictures of the screens, for docs/screens.md.
.PHONY: screens
screens: build/stress_ui
	rm -rf build/screens && mkdir -p build/screens
	./build/stress_ui shots build/screens
	python3 show_screens.py build/screens ../../docs/screens

# Optional: the picture for docs/keyboard.md.
.PHONY: keyboard
keyboard:
	python3 show_keyboard.py ../../docs/keyboard.png

# Optional: what is stored on the flash chip on the real LittleFS, with power cuts.
LITTLEFS_CC = $(CC) -std=c99 $(SANITIZE) -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR -D__ASSERT_ON=1 -DON_LITTLEFS \
	$(addprefix -I,$(wildcard ../src/*)) -I$(LITTLEFS) -Ilittlefs ../src/forth/app.c $(LITTLEFS)/lfs.c $(LITTLEFS)/lfs_util.c
.PHONY: littlefs littlefs_files littlefs_archive littlefs_apps
littlefs: littlefs_files littlefs_archive littlefs_apps
littlefs_files:
	@mkdir -p build
	$(LITTLEFS_CC) littlefs/power.c ../src/forth/files.c -o build/$@
	./build/$@
littlefs_archive:
	@mkdir -p build
	$(LITTLEFS_CC) stress_archive.c ../src/archive/archive.c -o build/$@
	./build/$@
littlefs_apps:
	@mkdir -p build
	$(LITTLEFS_CC) -Wl,--gc-sections -ffunction-sections stress_apps.c ../src/ui/apps.c ../src/ui/text.c \
		../src/archive/*.c ../src/forth/forth.c ../src/forth/files.c ../src/console/screen.c ../src/console/wire.c \
		../src/protocol/crc16.c ../src/protocol/packet.c -o build/$@
	./build/$@

# Optional: the same on a bare 32-bit RISC-V under QEMU, built as for the chips.
# Needs clang, lld and qemu-system-riscv32. The sums the stress programs print
# must be those of a build for this computer.
RV32_CC = clang --target=riscv32-unknown-elf -march=rv32imac -mabi=ilp32 -std=c99 -ffreestanding -Os \
	-ffunction-sections -Irv32/include
RV32_RUN = timeout 100 qemu-system-riscv32 -M virt -m 1G -bios none -display none -serial stdio -monitor none
RV32_PROGRAMS = stress_router stress_node stress_auth stress_pairing stress_forth stress_archive
.PHONY: rv32 rv32_cost $(RV32_PROGRAMS:%=rv32_%)
rv32: rv32_cost $(RV32_PROGRAMS:%=rv32_%)

rv32_cost: build/rv32/cost.elf
	$(RV32_RUN) -icount shift=0 -kernel $<

$(RV32_PROGRAMS:%=rv32_%): rv32_%: build/rv32/%.elf build/here/%
	./build/here/$* > build/rv32/$*.expected
	$(RV32_RUN) -kernel $< | tee build/rv32/$*.txt
	cmp build/rv32/$*.txt build/rv32/$*.expected

RV32_SOURCES = $(SOURCES) $(addprefix $(LIB)/,$(LIB_OBJECTS:.o=.c)) rv32/start.S rv32/libc.c
build/rv32/%.elf: %.c $(RV32_SOURCES) $(HEADERS) rv32/link.ld
	@mkdir -p build/rv32
	$(RV32_CC) $(addprefix -I,$(wildcard ../src/*) $(LIB)) $(HERE_FLAGS) $< $(RV32_SOURCES) -nostdlib -fuse-ld=lld \
		-Wl,-T,rv32/link.ld,--gc-sections -o $@

build/rv32/cost.elf: rv32/cost.c $(RV32_SOURCES) $(HEADERS) rv32/link.ld
	@mkdir -p build/rv32
	$(RV32_CC) $(addprefix -I,$(wildcard ../src/*) $(LIB)) $< $(RV32_SOURCES) -nostdlib -fuse-ld=lld \
		-Wl,-T,rv32/link.ld,--gc-sections -o $@

build/here/stress_archive: HERE_FLAGS = -DROUNDS=2000
build/rv32/stress_archive.elf: HERE_FLAGS = -DROUNDS=2000
build/here/%: %.c $(SOURCES) $(HEADERS)
	@mkdir -p build/here
	clang -std=c99 -O2 $(HERE_FLAGS) $(addprefix -I,$(wildcard ../src/*) $(LIB)) $< $(SOURCES) \
		$(addprefix $(LIB)/,$(LIB_OBJECTS:.o=.c)) -o $@

.SECONDARY:

clean:
	rm -rf build
