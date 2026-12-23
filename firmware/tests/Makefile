# Host tests of the portable firmware code. `make` runs all of them; it needs a
# C compiler and Python 3, no Zephyr and no hardware.

CC ?= cc
PYTHON ?= python3
PROTOCOL = ../src/protocol
SOURCES = $(wildcard $(PROTOCOL)/*.c)
HEADERS = $(wildcard $(PROTOCOL)/*.h)
CFLAGS = -std=c99 -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror -I$(PROTOCOL)

.PHONY: test clean
test: build/libprotocol.so build/stress
	./build/stress
	$(PYTHON) -m unittest -v test_against_simulator

build/libprotocol.so: $(SOURCES) $(HEADERS)
	@mkdir -p build
	$(CC) $(CFLAGS) -O2 -shared -fPIC $(SOURCES) -o $@

# Under the sanitizers: hostile input must not make the decoder read or write
# outside its buffers.
build/stress: stress.c $(SOURCES) $(HEADERS)
	@mkdir -p build
	$(CC) $(CFLAGS) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all stress.c $(SOURCES) -o $@

clean:
	rm -rf build
