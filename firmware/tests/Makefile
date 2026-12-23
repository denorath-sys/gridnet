# Host tests of the portable firmware code. `make` runs all of them; it needs a
# C compiler and Python 3, no Zephyr and no hardware.

CC ?= cc
PYTHON ?= python3
SOURCES = $(wildcard ../src/*/*.c)
HEADERS = $(wildcard ../src/*/*.h)
CFLAGS = -std=c99 -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror $(addprefix -I,$(wildcard ../src/*))
# Under the sanitizers: hostile input must not make the code read or write
# outside its buffers.
SANITIZE = -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all

TESTS = test_against_simulator test_router test_router_in_simulator test_node test_node_in_simulator

# They do not depend on each other: `make -j` runs them side by side.
.PHONY: test clean stress stress_router stress_node $(TESTS)
test: stress stress_router stress_node $(TESTS)

stress stress_router stress_node: %: build/%
	./build/$@

$(TESTS): build/libgridnet.so
	$(PYTHON) -m unittest $@

build/libgridnet.so: peek.c $(SOURCES) $(HEADERS)
	@mkdir -p build
	$(CC) $(CFLAGS) -O2 -shared -fPIC peek.c $(SOURCES) -o $@

build/%: %.c $(SOURCES) $(HEADERS)
	@mkdir -p build
	$(CC) $(CFLAGS) $(SANITIZE) $< $(SOURCES) -o $@

clean:
	rm -rf build
