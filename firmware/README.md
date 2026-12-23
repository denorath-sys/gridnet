# GRIDNET — Firmware

**Status: begun, with the parts that need no hardware.** Drivers and board
support wait for the prototype — see the top-level README's Project Status
table.

| Part | State |
|---|---|
| [`src/protocol/packet.c`](src/protocol/packet.h) | Encoding, decoding, relaying, and the bytes a signature covers |
| [`src/protocol/stream.c`](src/protocol/stream.h) | Finding packets on a UART, past lost and damaged bytes |
| [`src/router/router.c`](src/router/router.h) | Neighbours, beacons, routes: who can be reached and by which way ([`docs/routing.md`](../docs/routing.md) R1–R7) |
| [`src/node/node.c`](src/node/node.h) | What to do with a packet: forward, flood, acknowledge, retry for seven days, learn keys |
| [`src/node/quota.c`](src/node/quota.h) | How much airtime others may cost us ([`docs/threat-model.md`](../docs/threat-model.md) D9) |
| Everything else below | Not started. In particular, the node asks others to sign, encrypt, store and transmit, and nobody does yet |

It is plain C99 without RTOS, allocation or globals. Compiled for RV32IMAC:

| | Flash | RAM |
|---|---|---|
| Packets and stream | 1.4 KB | 260 bytes for each UART receiver |
| Router | 6.7 KB | 7.6 KB |
| Node | 12.5 KB | 9.3 KB, and the router |

Together they need roughly 800 bytes of stack, plus what the callbacks take.
The text of waiting messages is not in RAM: the node hands it to a callback, to
be kept in flash, and asks for it at each attempt. Whether 16.9 KB fit the
GD32VF103 is an open question, see
[`docs/firmware-arch.md`](../docs/firmware-arch.md). Nothing has run on the
target.

## Tests

```bash
make -j4 -C firmware/tests
```

This needs a C compiler and Python 3. It builds the code for the PC and holds it
to [`tools/protocol-sim`](../tools/protocol-sim/): both must produce the same
bytes and reach the same verdict on damaged packets. A second program feeds it
damaged and random input under the address and undefined-behaviour sanitizers.

The router is tested in three ways. It runs in lockstep with the simulator's: the
same events, and after each the same packets sent, the same next deadline and the
same routes. It replaces the simulator's in every node of whole networks, which
have to pass the simulator's own tests. And it gets random packets under the
sanitizers.

So is the node. In the lockstep test, the two nodes must send the same packets
byte for byte, show the same messages and still be waiting for the same ones.
The whole networks have to pass the simulator's tests of attacks and quotas as
well. The cryptography in these tests is the simulator's.

Two Python prototypes inform the rest:
[`tools/protocol-sim/`](../tools/protocol-sim/) validates the protocol/routing stack that `src/router/`
and `src/channel/` will implement, and [`tools/forth-vm/`](../tools/forth-vm/) validates the Forth
VM that `src/forth/` will implement. Neither is a substitute for real
firmware — see their own READMEs for what's actually been tested.

## Planned Structure

```
firmware/
├── README.md              ← this file
├── CMakeLists.txt         ← Zephyr build system
├── prj.conf               ← Kconfig project configuration
├── boards/
│   └── gridnet/           ← Custom Zephyr BSP
│       ├── gridnet.dts    ← Device Tree
│       ├── gridnet_defconfig
│       └── board.cmake
├── src/
│   ├── main.c             ← Entry point, task init
│   ├── protocol/          ← Packet format (exists)
│   ├── plc/               ← ST7580 driver
│   ├── mesh/              ← Wi-Fi mesh (ESP32-C3 interface)
│   ├── router/            ← Routing tables (exist)
│   ├── node/              ← Forwarding, retries, store-and-forward (exist)
│   ├── ui/                ← LCD driver, screen rendering
│   ├── keyboard/          ← Key matrix, TrackPoint
│   ├── forth/             ← Forth VM + sandbox
│   ├── storage/           ← LittleFS + microSD
│   └── channel/           ← Automatic channel switching
├── tests/                 ← Host tests (exist)
└── bootloader/
    ├── main.c             ← Bootloader (microSD + DFU update)
    └── crypto/            ← Ed25519 signature verification
```

Note that `bootloader/crypto/` is the only cryptography in this tree. The
protocol layer that `src/router/` and `src/plc/` will implement is
authenticated in [`docs/threat-model.md`](../docs/threat-model.md) and in the
simulator, not here: Ed25519 node identity bound by trust-on-first-use, with
the signing done on the ESP32-C3 because Ed25519's working set does not fit
the `ROUTER` task's 2KB stack. The wire format is in
[`docs/protocol.md`](../docs/protocol.md).
Read both before building on it.

## Build Requirements

- Zephyr RTOS v3.x
- West (Zephyr build tool)
- RISC-V GCC toolchain
- Optional: OpenOCD (JTAG debug)

## Contributing

If you have experience with Zephyr RTOS, RISC-V, or ST7580 PLC and want to contribute, please open an Issue or see [`CONTRIBUTING.md`](../CONTRIBUTING.md).

See [`docs/firmware-arch.md`](../docs/firmware-arch.md) for full architecture documentation.
