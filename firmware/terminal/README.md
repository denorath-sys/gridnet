# The Terminal's firmware

The program for the GD32VF103CBT6 on the Main Board. It joins what is in [`../src`](../src/) with Zephyr 4.1.

**It has never run on real hardware.** It runs, as the very file that goes into the chip, on an emulator that we wrote from the data sheets. What we have misread there is wrong in both.

| | |
|---|---|
| Flash | 94.5 KB of 128. 20 KB are reserved for the [bootloader](../bootloader/), so 13.5 KB are left |
| RAM | 18.3 KB of 32, with all stacks |

| File | |
|---|---|
| [`../src/machine/machine.c`](../src/machine/machine.h) | What happens when: starting, restarting a silent ESP32-C3, a display or a flash chip that is lost, the time. No hardware in it, so it is tested on a PC |
| [`../src/machine/clock.c`](../src/machine/clock.h) | The DS3231M, on two pins that it moves itself |
| [`src/main.c`](src/main.c) | Pins, UARTs, display, watchdog, sleeping |
| [`src/files.c`](src/files.c) | LittleFS, the SD card, the RAM chip |
| [`src/divide.c`](src/divide.c) | Dividing 64 bits, smaller than libgcc does |
| [`src/nap.c`](src/nap.c) | Waiting with a slow clock |
| [`src/sound.c`](src/sound.c) | The loudspeaker |
| [`src/spi.c`](src/spi.c) | The two SPI buses |
| [`terminal.overlay`](terminal.overlay), [`prj.conf`](prj.conf) | What is on which pin, and which parts of Zephyr are in |

## Building

```bash
firmware/terminal/build.sh /tmp/gridnet
```

This needs `gcc-riscv64-unknown-elf`, `picolibc-riscv64-unknown-elf`, `cmake`, `ninja-build`,
`device-tree-compiler`, `gperf` and Python 3, and downloads Zephyr (600 MB). It fails if the result does not
fit beside the bootloader, which it builds as well. The results:

- **`gridnet.bin`**, signed, for the microSD card of a Terminal that has this bootloader.
- **`terminal.bin`**, bootloader and firmware, for a new board: by JTAG to 0x08000000. A board that has started once is [write protected](../bootloader/#write-protection).

The version is in [`release.txt`](release.txt). It has to grow, or the bootloader does not install it. About the key
that signs it, see [`../bootloader`](../bootloader/#keys).

## Trying it without a board

```bash
firmware/terminal/emulator/run.sh /tmp/gridnet
```

This builds the firmware, the bootloader and an emulator, and takes about a minute. [`emulator/chip.h`](emulator/chip.h) is the
processor with its interrupts, timer, watchdog, pins, SPI, UARTs and its own flash. [`emulator/parts.h`](emulator/parts.h) is the flash
chip and the RAM chip. The SD card, the display, the clock, the ESP32-C3 and the keyboard are the stand-ins of [`../tests`](../tests/).

- **`use`** listens to the loudspeaker as well (`shots/message.wav`). It pairs, writes, copies an application from the card and runs it, takes the power from the display, lets it go dark and wakes it, empties the battery, switches off with the button, loses contact to the flash chip, and lets the program hang.
- **`full`** gets letters from 80 people, as many as there are boxes for, and starts again with them.
- **`update`** gives the bootloader newer, older, damaged and strange firmware, cuts the power 12 times while it installs, pulls out the card, and starts with an empty chip.
- **`protect`** lets the bootloader protect itself on new chips and cuts the power 29 times in the middle of it. The chip must start every time, be protected after the next start, and never be told to erase itself.
- **`cuts`** cuts the power 20 times at any moment, also while flash is being written. Every message must be there afterwards, and only once. Four of these run.

What it measured. The times hold as far as the emulator's idea of the chips does:

| | |
|---|---|
| The first start, with an empty flash chip | 0.8 s |
| A start with little stored | 0.6 s, of which the bootloader takes 0.1 |
| A start with letters from 80 people | 2.9 s. It hardly depends on how many there are from each |
| Installing newer firmware from the card | 8 s |
| A message, from the radio to the display | 0.7 to 1.4 s |
| Opening a conversation | 80 ms |
| The display is back after its power was lost | 0.24 s |
| A key, until the dark display is back | 0.2 s |
| A key, from Bluetooth to the display | 10 ms |
| Nothing to do, display on or dark | asleep 99.8 % of the time |
| The sound for a message | 0.5 s, 988 and 1319 Hz, without a click |
| Display dark | asleep at 8 MHz 98.6 % of the time; the ESP32-C3 is kept awake 0.7 % of it |
| Keys and letters at 26 moments of such a sleep | none lost, no byte damaged |
| The longest turn of the loop | 1.1 s |
| The most stack in use | 1.9 of 5 KB |
| Bytes lost from the two UARTs | none |
| An endless loop, until the watchdog restarts the processor | 10 s |

## How it works

- **One task does everything.** It handles what the two UARTs have collected, does what is due, and sleeps until the next thing is or a byte arrives.
- **The battery, the cable and the button** are in [`../src/machine/power.c`](../src/machine/power.h). The hardware switches on and holds itself on; the program only switches off, by pulling PA12 low. Before that it writes on the display why, and touches no file any more.
- **The display goes dark** when nobody is there, and a key, the button or a message brings it back ([`docs/screens.md`](../../docs/screens.md#going-dark)).
- **While the display is dark it waits at 8 MHz** instead of 108 ([`src/nap.c`](src/nap.c)), and it always wakes the ESP32-C3 before it asks it something ([`docs/console.md`](../../docs/console.md#waking-the-esp32-c3)).
- **The loudspeaker** gets a sine from the digital-to-analogue converter. A timer and DMA bring the samples; the processor only makes them smaller, once in each wave. The amplifier is on only during the sound, and not before its capacitor has charged, as that would click.
- **The watchdog** bites after 6 to 13 s without a turn of the loop or an access to a file.
- **The ESP32-C3** is asked for its state every 30 s when there is nothing else to ask, or nobody would notice that it hangs. If it is silent it is restarted, then again after 10 s, 20 s, 40 s, up to 11 minutes.
- **If the flash chip cannot be read** the display says so. Enter tries again; typing `erase` deletes everything on it. A chip is formatted without asking only if it is empty.
- **The SD card** is read by the [bootloader's code](../src/boot/card.c). Zephyr's FAT library and its SD driver did the same in some 10 KB more. It knows only short names (8 characters and 3), and an application's name is never longer.
- **Our own SPI driver** replaces Zephyr's. That one took much longer for each short access, and where a chip wants a clock too slow for it, it silently kept that of the chip before. An SD card must not start faster than 400 kHz.

## Open

- **The first start on real hardware**, above all the display, the SD card and the timing of the ESP32-C3's restart.
- **If power fails during the very first formatting**, the chip is neither empty nor readable. Then the user has to type `erase`, which loses nothing.
- **How loud the sound is** in the case, and whether the amplifier itself clicks.
- **How much current standby takes** has to be measured ([`docs/firmware-arch.md`](../../docs/firmware-arch.md)).
- **`PB9`**, which would let the ESP32-C3 start its loader, is not used yet.
