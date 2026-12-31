# The ESP32-C3's firmware

The program for the ESP32-C3 in the Terminal (`U2` on the Main Board) and for the one in the PLC Adapter: one source, two
programs. It joins what is in [`../src`](../src/) with Espressif's ESP-IDF v5.4.2.

**It has never run on real hardware, and its Wi-Fi driver has not run at all.** Everything else runs, as it goes into the
chip, on Espressif's QEMU. That has no radio, so there [`air_emulated.c`](main/air_emulated.c) takes the place of
[`air_wifi.c`](main/air_wifi.c).

| | Terminal | Adapter |
|---|---|---|
| Flash | 632 KB of 1536 | 617 KB of 1536 |
| RAM before Wi-Fi starts | 174 KB of 314 | 168 KB of 314 |

How much RAM Wi-Fi takes when it runs has to be measured on a board. It is usually some 50 KB.

| File | |
|---|---|
| [`../src/unit/unit.c`](../src/unit/unit.h) | What happens when: joins node, keys, storage, pairing, console and link. No hardware in it, so it is tested on a PC |
| [`../src/unit/link.c`](../src/unit/link.h) | Which Adapter the Terminal joins, and when the link counts as up or down |
| [`../src/unit/air.c`](../src/unit/air.h) | Packets that wait for the radio |
| [`../src/plc/plc.c`](../src/plc/plc.h) | The powerline modem of the Adapter |
| [`main/main.c`](main/main.c) | Flash, UART, the modem's pins, light, watchdog, and the one task that does everything |
| [`main/air_wifi.c`](main/air_wifi.c) | ESP-NOW and Wi-Fi |
| [`main/bench.c`](main/bench.c) | The bench program, instead of all the above but the driver of the modem |
| [`partitions.csv`](partitions.csv) | The flash: two places for the program, 256 KB for the node's storage |

Bluetooth is missing.

## Building

```bash
firmware/radio/build.sh /tmp/gridnet-radio
```

This needs git, `cmake`, `ninja-build` and Python 3 with `venv`, and downloads ESP-IDF and its compiler (some 3 GB). It makes
`terminal.bin` and `adapter.bin`, each for the whole flash of a new board, to be written to address 0: through the USB-C
connector in the Terminal, through the header for UART0 in the Adapter. A third one, `bench.bin`, is for the
[first start of an Adapter's board](../../docs/bring-up.md): it reports how the modem is, and sends when it is told to.

**That erases the node's private key and what it has stored.** To replace only the program, write
`build_terminal/gridnet_radio.bin` or `build_adapter/gridnet_radio.bin` to 0x20000.

## Trying it without a board

```bash
firmware/radio/emulator/run.sh /tmp/gridnet-radio
```

Two homes, each with a Terminal and an Adapter: four emulated chips. [`emulator/street.c`](emulator/street.c) is the air between them, the powerline with its modems, the main
processors, and the people, who read the code from the Adapter's light. They pair, write to each other through
the Adapters, lose mains and write without, plug them in again, write with the homes out of each other's radio reach, and then somebody takes the power from anyone at random.
Every letter must be there afterwards, once, and its sender must know. It takes four minutes, because the clocks of
the chips are real ones.

What it measured, with an air that loses nothing:

| | |
|---|---|
| Ten letters over the mesh, whose radios sleep most of the time | 1 to 2.3 s |
| From pairing to a working link | 4 s |
| Ten letters through Adapters that have just been paired, until their routes are known | 31 s |
| Mains fail: until the Terminal turns to the mesh | 0.1 s after the Adapter knows, and on a board that takes 0.3 to 1.3 s |
| The same if the Adapter is gone without a word | 8 s, and before that Wi-Fi has to notice, some 3 s |
| Mains are back: until it uses the Adapter again | 5 to 14 s |
| Six letters over the powerline alone, right after the homes got out of each other's radio reach | 5 to 62 s |
| Stack of the one task that was used | 2.5 KB of 10 |

It cannot tell whether we use Wi-Fi rightly, how far it reaches, or whether the radio wakes up in time. In the emulation a radio that should be asleep hears nothing.
It cannot sleep either: [`sdkconfig.battery`](sdkconfig.battery), with which the chip in the Terminal does, is left out there. So whether it
sleeps, wakes up at a byte and finds its Adapter again shows only on a board ([`docs/bring-up.md`](../../docs/bring-up.md)).
