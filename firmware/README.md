# GRIDNET — Firmware

**Status: the Terminal's main processor ([`terminal/`](terminal/)) and the ESP32-C3 in Terminal and
Adapter ([`radio/`](radio/)) have complete programs, which have only run on emulators.** The driver for Wi-Fi has not
run at all, and the one for the powerline modem only against a stand-in made from its manual. See the top-level README's Project Status table.

| Part | State |
|---|---|
| [`src/protocol/packet.c`](src/protocol/packet.h) | Encoding, decoding, relaying, and the bytes a signature covers |
| [`src/protocol/stream.c`](src/protocol/stream.h) | Finding packets on a UART, past lost and damaged bytes |
| [`src/router/router.c`](src/router/router.h) | Neighbours, beacons, routes: who can be reached and by which way ([`docs/routing.md`](../docs/routing.md) R1–R7) |
| [`src/node/node.c`](src/node/node.h) | What to do with a packet: forward, flood, acknowledge, retry for seven days, learn keys |
| [`src/node/quota.c`](src/node/quota.h) | How much airtime others may cost us ([`docs/threat-model.md`](../docs/threat-model.md) D9) |
| [`src/auth/auth.c`](src/auth/auth.h) | Signing, encryption, whose key is whose, and what is a replay ([`docs/threat-model.md`](../docs/threat-model.md) D1–D10) |
| [`src/storage/storage.c`](src/storage/storage.h) | Keeping all of that in flash through power cuts ([`docs/firmware-arch.md`](../docs/firmware-arch.md), "Node Storage") |
| [`src/pairing/pairing.c`](src/pairing/pairing.h) | How a Terminal and its Adapter get to know each other ([`docs/pairing.md`](../docs/pairing.md)) |
| [`src/console`](src/console/wire.h) | What the two processors of a Terminal say to each other, both sides ([`docs/console.md`](../docs/console.md)) |
| [`lib/monocypher`](lib/monocypher/) | The cryptography itself, unmodified |
| [`src/inbox/inbox.c`](src/inbox/inbox.h) | Received messages, until the Terminal has fetched them |
| [`src/forth/forth.c`](src/forth/forth.h) | The Forth in which users write applications, and its sandbox ([`docs/firmware-arch.md`](../docs/firmware-arch.md), "Forth VM") |
| [`src/forth/app.c`](src/forth/app.h) | Which application a message is for ([`docs/protocol.md`](../docs/protocol.md), "Forth Application Protocol") |
| [`src/forth/files.c`](src/forth/files.h) | The files of applications, on LittleFS |
| [`src/archive/archive.c`](src/archive/archive.h) | The user's messages, for good, on LittleFS ([`docs/firmware-arch.md`](../docs/firmware-arch.md), "Message Archive") |
| [`src/archive/post.c`](src/archive/post.h) | Carrying them between there and the ESP32-C3 |
| [`src/ui/ui.c`](src/ui/ui.h) | The screens: messages, people, pairing, applications ([`docs/screens.md`](../docs/screens.md)) |
| [`src/ui/apps.c`](src/ui/apps.h) | Applications: copying from the card, deleting, running |
| [`src/ui/contacts.c`](src/ui/contacts.h), [`text.c`](src/ui/text.h) | The address book; UTF-8, addresses and dates |
| [`src/display/display.c`](src/display/display.h) | The Terminal's display, an RA8875 on SPI. The four functions that move the pins are for the main program |
| [`src/keyboard/keyboard.c`](src/keyboard/keyboard.h) | The Terminal's keyboard: what stands on which key, and repeating ([`docs/keyboard.md`](../docs/keyboard.md)). |
| [`src/keyboard/hid.c`](src/keyboard/hid.h), [`src/console/wireless.c`](src/console/wireless.h) | A Bluetooth keyboard: what its reports mean, and how far pairing is. On the ESP32-C3 |
| [`keyboard-controller`](keyboard-controller/main.c) | The program of the CH32V203K8T6 that reads the keys |
| [`src/machine`](src/machine/machine.h) | What joins all of the Terminal's main processor, and its clock chip, battery and power button |
| [`terminal`](terminal/) | That program on Zephyr, with its drivers, and an emulated Main Board to try it on |
| [`src/files`](src/files/card_apps.h) | Applications on the microSD card, read with the bootloader's card reader |
| [`src/boot`](src/boot/boot.h), [`bootloader`](bootloader/) | Installs signed newer firmware from the microSD card, through power cuts, and starts it |
| [`src/unit`](src/unit/unit.h) | What joins all of the ESP32-C3's program, and the link between Terminal and Adapter |
| [`radio`](radio/) | That program on ESP-IDF, for the Terminal and for the Adapter, with the radio's driver, and four emulated chips to try it on |
| [`src/plc/plc.c`](src/plc/plc.h) | The driver of the powerline modem, an ST7580 |

It is plain C99 without RTOS, allocation or globals. Compiled for RV32IMAC:

| | Flash | RAM |
|---|---|---|
| Packets and stream | 1.4 KB | 260 bytes for each UART receiver |
| Router | 7.3 KB | 10.0 KB |
| Node | 12.2 KB | 9.7 KB, and the router |
| Keys and replay protection | 4.9 KB, and 24 KB of Monocypher | 30.9 KB |
| Storage | 6.5 KB | 4.9 KB |
| Received messages | 0.8 KB | 0.2 KB |
| Pairing | 5.4 KB | 0.4 KB |
| Console, ESP32-C3 | 5.8 KB | 1.3 KB |
| Console, GD32VF103 | 3.0 KB | 0.5 KB |
| Powerline modem, in the Adapter | 2.8 KB | 0.5 KB |
| Forth, GD32VF103 | 12.2 KB | 2.4 KB, and 128 KB in the SPI RAM |
| Message archive, GD32VF103 | 6.8 KB | 2.3 KB |
| Screens, address book and running applications, GD32VF103 | 21.5 KB | 1.6 KB |
| Display, GD32VF103 | 1.6 KB, and 2.2 KB of font | 0.1 KB |
| Keyboard, GD32VF103 | 0.8 KB | 0.1 KB |

Packets, router and node together need roughly 800 bytes of stack, plus what the
callbacks take. Verifying a signature needs 2.5 KB. The text of waiting messages
is not in RAM: the node has it stored, and asks for it at each attempt. All of it
runs on the ESP32-C3, once in the Terminal and once in the Adapter: the 19.6 KB of
node and router do not fit the GD32VF103, see
[`docs/firmware-arch.md`](../docs/firmware-arch.md). Nothing has run on the
target.

The whole program of the GD32VF103 takes 94.5 KB of flash and 18.3 KB of RAM. That leaves
13.5 KB of flash beside the [bootloader](bootloader/) ([`terminal/`](terminal/)). How much each part takes is in [`size/`](size/).

**What wears out the flash is limited.** A peer's record is written at most once
an hour, except for its first message and when the user accepts a key. At most 32
new peers an hour are written at once and the rest at the next full hour, because
anybody can invent keys, and over the mesh thousands an hour. How many messages are
taken is limited too ([`docs/threat-model.md`](../docs/threat-model.md) D9).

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
well.

`src/auth` also has to agree with the simulator, whose cryptography is other
code (OpenSSL, or plain Python): the same signatures and ciphertexts, the same
verdict on every damaged byte, and the same memory after thousands of random
packets, hours and reboots. In the whole networks, the nodes use it.

`src/pairing` has to pass the simulator's tests of it with the C code on both
sides and on either, send the same frames in lockstep, and arrive at the test
vectors of the CPace draft.

`src/console` is tested with three whole Terminals that write to each other over a
bad UART and a bad radio, while both processors reboot at random, also in the
middle of writing to flash. On one side is the real archive, and its flash chip also
refuses to write for a while. Every message must arrive exactly once, and its
sender must learn of it. Its frames are held to a second implementation in Python.

`src/storage` runs on a simulated flash whose power fails in the middle of
writing or erasing, more than 27,000 times, and leaves half-written sectors
behind. After each cut, everything stored must be as it was before the operation
or after it. In the whole networks, the nodes keep everything in it, received
messages too, and are rebooted from it. `src/inbox` is also held to the
simulator's inbox directly, with random messages, fetches and reboots.

`src/forth` has to pass the prototype's own tests, and 1500 sets of random programs
and 4000 of random words must print, draw, send and fail the same in both. In the
stress test the memory chip also returns wrong data, and still nothing outside of
the VM may be touched. In `test_apps.py` two customers order from a shop, all in C from the
applications to the packets. Power fails at any moment there and in
`make littlefs LITTLEFS=<its source>`, which runs `src/forth/files.c`, `src/archive` and `src/ui/apps.c`
on the real LittleFS.

`src/archive` is held to a simple model of it, with power cuts during any change,
damaged files, and more people than there is room for.

`src/ui` is used on a display in memory, first with a purpose and then by 25,000 random
steps, while messages arrive, the ESP32-C3 hangs or restarts, and the flash chip
refuses to write. After every key the display must show what it would if drawn anew.
`src/ui/apps.c` copies, replaces and deletes while the power fails some 3000 times: there is
always one complete version or none. It runs the shop from the README, and applications on
a RAM chip that returns wrong data.

`src/display` draws at random on a stand-in for the RA8875 ([`tests/ra8875.h`](tests/ra8875.h)), which is written from the data
sheet and stops the test if it is written to while busy or before its clock is steady. All its
dots are compared. It also restarts, hangs or disappears. In the test of `src/ui`, the driver
draws the first part of the screens as well. The stand-in shows what we have understood of the data sheet, no more.

`src/keyboard` is held to a table of all keys, with and without Shift and Fn. Then somebody types
100,000 letters over a wire that damages one of 1000 bytes: fewer than one letter in 100 may be wrong,
and after a pause no key may seem to be held.

`keyboard-controller` is tested twice: `stress_scan` lets up to 64 contacts bounce at once, and
`make -C firmware/keyboard-controller test` runs the finished program on a stand-in for its chip. That
needs `gcc-riscv64-unknown-elf` and Python 3 with `unicorn`.

`src/machine` is run with stand-ins for everything around it, at random for hours of its time: the
ESP32-C3 hangs, the display loses power, the flash chip cannot be read, the clock does not answer.

`src/boot` gets cards of all kinds, byte by byte as on the wires, with firmware that is genuine, old, damaged,
made by somebody else or exchanged while it is being installed, and with file systems full of nonsense. The power
fails and the flash refuses to be written. Only a complete genuine firmware may ever be started.

`src/unit` is a street of four homes with a Terminal and an Adapter each, with stand-ins for Wi-Fi, the powerline and its modems. They are paired by
reading the light, lose the mains and get it back, share an Adapter and take it from each other. Then power
fails anywhere, also while flash is being written, Terminals are carried around, and the Wi-Fi driver forgets to answer.
Every message must arrive once. `stress_rhythm` is a mesh of 36 Terminals whose radios sleep and whose clocks are wrong: they must
listen together and rarely, find each other again, and not be kept awake by somebody who lies.

`src/plc` talks to an ST7580 that follows ST's manual UM0932 ([`tests/modem.h`](tests/modem.h)): it loses its settings, restarts,
hangs, gets hot, dies and comes back, and bytes on the wires get lost. Up to eight share a line. Whatever happens, nothing may go out louder
or on another frequency than it should.

[`radio/emulator/run.sh`](radio/emulator/run.sh) runs the finished programs of the ESP32-C3 on four emulated chips, and
[`terminal/emulator/run.sh`](terminal/emulator/run.sh) runs the bootloader and the finished program on an emulated Main Board.

[`tools/make_font.py`](tools/make_font.py) makes the font. `make screens` makes the pictures in [`docs/screens.md`](../docs/screens.md).

```bash
make -j4 -C firmware/tests rv32
```

This is optional and needs clang, lld and `qemu-system-riscv32`. It runs the
stress programs on an emulated 32-bit RISC-V, where they must arrive at the same
result as on the PC, and counts what the cryptography and Forth cost
([`docs/threat-model.md`](../docs/threat-model.md) D5).

Two Python prototypes inform the rest:
[`tools/protocol-sim/`](../tools/protocol-sim/) validates the protocol/routing stack that `src/router/`
and `src/node/` implement, and [`tools/forth-vm/`](../tools/forth-vm/) validates the Forth
VM that `src/forth/` implements. Neither is a substitute for real
firmware — see their own READMEs for what's actually been tested.

## Planned Structure

```
firmware/
├── README.md              ← this file
├── terminal/              ← The Terminal's main program on Zephyr, and an emulator (exist)
├── radio/                 ← The ESP32-C3's main program on ESP-IDF, and an emulator (exist)
├── size/                  ← How much flash each part takes (exists)
├── src/
│   ├── machine/           ← What joins the parts of the Terminal (exists)
│   ├── unit/              ← What joins the parts of the ESP32-C3, link to the Adapter (exists)
│   ├── boot/              ← What the bootloader decides, and reading its card (exists)
│   ├── protocol/          ← Packet format (exists)
│   ├── plc/               ← ST7580 driver (exists)
│   ├── router/            ← Routing tables (exist)
│   ├── node/              ← Forwarding, retries, store-and-forward (exist)
│   ├── auth/              ← Signing, encryption, known keys, replay protection (exist)
│   ├── pairing/           ← Terminal and Adapter get to know each other (exists)
│   ├── console/           ← Between the two processors (exists)
│   ├── ui/                ← Screens and address book (exist)
│   ├── display/           ← LCD driver and font (exist)
│   ├── keyboard/          ← What stands on each key (exists)
│   ├── forth/             ← Forth VM + sandbox (exists)
│   ├── archive/           ← The user's messages (exists)
│   ├── inbox/             ← Received messages, until fetched (exists)
│   └── storage/           ← The node's own log (exists)
├── lib/
│   └── monocypher/        ← Cryptography (exists)
├── tests/                 ← Host tests (exist)
├── keyboard-controller/   ← For the chip that reads the keys (exists)
├── tools/                 ← Makes the font (exists)
└── bootloader/            ← The Terminal's bootloader, and signing firmware for it (exists)
```

`src/auth/` runs on the ESP32-C3: the private key stays there, and verifying a
signature takes RAM the Terminal's main processor does not have to spare. The reasoning is in
[`docs/threat-model.md`](../docs/threat-model.md), the wire format in
[`docs/protocol.md`](../docs/protocol.md). Read both before building on it.

## Build Requirements

- For the tests: a C compiler and Python 3
- For the Terminal: a RISC-V GCC toolchain. [`terminal/build.sh`](terminal/build.sh) fetches Zephyr 4.1
- For the ESP32-C3: [`radio/build.sh`](radio/build.sh) fetches ESP-IDF v5.4.2 and its compiler
- For a new board: OpenOCD and a JTAG adapter

## Contributing

If you have experience with Zephyr RTOS or RISC-V and want to contribute, please open an Issue or see [`CONTRIBUTING.md`](../CONTRIBUTING.md).

See [`docs/firmware-arch.md`](../docs/firmware-arch.md) for full architecture documentation.
