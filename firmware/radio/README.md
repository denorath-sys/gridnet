# The ESP32-C3's firmware

The program for the ESP32-C3 in the Terminal (`U2` on the Main Board) and for the one in the PLC Adapter: one source, two
programs. It joins what is in [`../src`](../src/) with Espressif's ESP-IDF v5.4.2.

**It has never run on real hardware, its Wi-Fi driver has not run at all, and no real Bluetooth keyboard has been near it.** Everything else runs, as it goes into the
chip, on Espressif's QEMU. That has no radio, so there [`air_emulated.c`](main/air_emulated.c) takes the place of
[`air_wifi.c`](main/air_wifi.c).

| | Terminal | Adapter |
|---|---|---|
| Flash | 820 KB of 1536 | 618 KB of 1536 |
| RAM before Wi-Fi starts | 198 KB of 314 | 168 KB of 314 |

How much RAM Wi-Fi takes when it runs has to be measured on a board. It is usually some 50 KB. Bluetooth takes
more once it is on, and that has to be measured too.

| File | |
|---|---|
| [`../src/unit/unit.c`](../src/unit/unit.h) | What happens when: joins node, keys, storage, pairing, console and link. No hardware in it, so it is tested on a PC |
| [`../src/unit/link.c`](../src/unit/link.h) | Which Adapter the Terminal joins, and when the link counts as up or down |
| [`../src/unit/air.c`](../src/unit/air.h) | Packets that wait for the radio |
| [`../src/plc/plc.c`](../src/plc/plc.h) | The powerline modem of the Adapter |
| [`main/main.c`](main/main.c) | Flash, UART, the modem's pins, light, watchdog, and the one task that does everything |
| [`main/air_wifi.c`](main/air_wifi.c) | ESP-NOW and Wi-Fi |
| [`main/keys_ble.c`](main/keys_ble.c) | The Bluetooth keyboard of the Terminal, with NimBLE |
| [`main/bench.c`](main/bench.c) | The bench program, instead of all the above but the driver of the modem |
| [`partitions.csv`](partitions.csv) | The flash: two places for the program, 256 KB for the node's storage |

### Bluetooth

[`docs/keyboard.md`](../../docs/keyboard.md) says what the user sees of it.

- **It is off, controller and all, unless a keyboard is paired** or the user is looking for one.
- **While the keyboard is away** the chip listens for it for 30 ms in every second. Connected, they meet every 30 to 50 ms; the chip refuses to do so more often.
- **Each connection has to get somewhere in time**: 10 s until it is encrypted or the code is on the screen, 60 s to type it, 20 s to tell what keys there are. NimBLE v5.4.2 refuses the older pairing without telling the program, which would otherwise have waited for ever.
- **A try that failed is repeated** after 2 s, then 4, up to two minutes.

**Not known without a board:** how Wi-Fi, ESP-NOW and Bluetooth get along with one antenna. Espressif calls it supported while the chip is
linked to an access point, as it is to the Adapter. Without an Adapter the radio sleeps and wakes up in the
mesh's common rhythm, and for that Espressif advises against anything but the default settings next to Bluetooth, unless it has been measured.
So a keyboard may cost messages there, or the other way round. What it takes from the battery is not known either.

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

### Bluetooth keyboards

```bash
firmware/radio/emulator/bluetooth.sh /tmp/gridnet-radio
```

The Terminal's program with the real NimBLE, and [`bluetooth.py`](emulator/bluetooth.py), which plays the controller, the keyboards and the
main processor, with [Bumble](https://github.com/google/bumble). It takes a minute. Run `run.sh` once before, which fetches QEMU. What it tries:

- Pairing with the six digits, typing, going away with a key down and coming back, and a power cut in between.
- Refusing wrong digits, a keyboard that takes none, one that only knows the older pairing, and somebody with the address of ours but not its keys.
- Not listing mice and keyboards that call for somebody else; finding out a mouse that says it is a keyboard.
- Another keyboard in place of the first, forgetting, a controller that stops answering, and switching Bluetooth on and off 30 times in a row.

It knows nothing of radio waves, timing, power, or Wi-Fi on the same antenna.

## What the four chips measured

With an air that loses nothing:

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
