# Does it fit the GD32VF103CBT6?

The Terminal's main processor has 128 KB of flash and 32 KB of RAM. Most of its
firmware does not exist yet, but most of what it will be made of does: Zephyr, its
drivers, the two filesystems, [`src/console`](../src/console/), [`src/forth`](../src/forth/) and [`src/archive`](../src/archive/). `measure.sh`
builds these for the chip and adds them up. The program is not the firmware and
is not meant to run.

```bash
firmware/size/measure.sh /tmp/gridnet-size
```

This needs `gcc-riscv64-unknown-elf`, `picolibc-riscv64-unknown-elf`, `cmake`,
`ninja-build`, `device-tree-compiler`, `gperf` and Python 3, and downloads Zephyr 4.1.

| | Flash | RAM |
|---|---|---|
| Zephyr, all drivers, 4 tasks with their stacks | 19.8 KB | 10.8 KB |
| LittleFS on the flash chip | 26.4 KB | 2.4 KB |
| FAT on the SD card, with long file names | 19.0 KB | 1.1 KB |
| Console link to the ESP32-C3 | 2.9 KB | 0.5 KB |
| Forth, with access to its RAM chip and to files | 14.5 KB | 2.4 KB |
| Message archive | 6.8 KB | 2.3 KB |
| **Firmware so far** | **89.3 KB** | **19.5 KB** |
| Bootloader: signature check and reading FAT | 19.0 KB | not at the same time |
| **Left** | **19 KB of 128** | **12 KB of 32** |

What is left has to hold what nobody has written yet. These are guesses:

| | Flash | RAM |
|---|---|---|
| The bootloader's own SD driver and start-up | 3 KB | |
| A copy of the 80×25 characters on the screen, with colours | | 4 KB |
| Leaves for the user interface, display and keyboard | 16 KB | 8 KB |

So it fits, but there is no room for waste.

- **No second copy of the firmware fits.** An update overwrites the old one, so the file must stay on the SD card until all of it is written. After a power cut the bootloader starts over.
- **It is getting tight.** FAT is the first to look at: 19 KB, and again in the bootloader. An SD card with LittleFS would save it, but a PC could not read the card.
- **Zephyr's clock driver** wants the DS3231M's interrupt line, which the board does not connect. We need a small one of our own.
- **Not measured:** how much of the stacks is used. They are those of `docs/firmware-arch.md`.
