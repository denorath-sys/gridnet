# Does it fit the GD32VF103CBT6?

**Yes. The finished firmware takes 101.1 KB of flash and 18.0 KB of RAM, and leaves 4.9 KB of flash
beside the bootloader: [`../terminal`](../terminal/).** What follows was measured before it existed, and
still tells how much each part takes. It is larger because it reckons with Zephyr's own SPI driver and with four
tasks instead of one.

The Terminal's main processor has 128 KB of flash and 32 KB of RAM. What its firmware is made of: Zephyr, its
drivers, the two filesystems, [`src/console`](../src/console/), [`src/forth`](../src/forth/), [`src/archive`](../src/archive/), [`src/ui`](../src/ui/), [`src/display`](../src/display/) and [`src/keyboard`](../src/keyboard/). `measure.sh`
builds these for the chip and adds them up. The program is not the firmware and
is not meant to run.

```bash
firmware/size/measure.sh /tmp/gridnet-size
```

This needs `gcc-riscv64-unknown-elf`, `picolibc-riscv64-unknown-elf`, `cmake`,
`ninja-build`, `device-tree-compiler`, `gperf` and Python 3, and downloads Zephyr 4.1.

| | Flash | RAM |
|---|---|---|
| Zephyr, all drivers, 4 tasks with their stacks | 18.9 KB | 10.8 KB |
| LittleFS on the flash chip | 24.0 KB | 2.4 KB |
| FAT on the SD card, with long file names, only for reading | 13.3 KB | 1.0 KB |
| Console link to the ESP32-C3 | 2.6 KB | 0.5 KB |
| Forth, with access to its RAM chip and to files | 13.5 KB | 2.4 KB |
| Message archive | 6.2 KB | 2.3 KB |
| Screens, address book and running applications | 21.5 KB | 1.6 KB |
| Display, with its font of 2.2 KB | 3.8 KB | 0.1 KB |
| Keyboard | 1.0 KB | 0.1 KB |
| **Firmware so far** | **104.8 KB** | **21.3 KB** |
| Bootloader: signature check and reading FAT | 18.3 KB | not at the same time |
| **Left** | **5 KB of 128** | **11 KB of 32** |

What was left had to hold what nobody had written yet. These were guesses:

| | Flash | RAM |
|---|---|---|
| The bootloader's own SD driver and start-up | 3 KB | |
| Leaves for what joins all parts | 2 KB | 11 KB |

So it would fit, but without room for waste.

- **No second copy of the firmware fits.** An update overwrites the old one, so the file must stay on the SD card until all of it is written. After a power cut the bootloader starts over.
- **The screens did not fit at first:** 3 KB would have been left. `-msave-restore` lets all functions share the code that saves registers. That saves 7.4 KB in the firmware and 0.7 KB in the bootloader, and costs a few cycles in each call.
- **It is tight.** The firmware only reads the SD card, which saves 4.4 KB; nothing writes to it. Without FAT it would be another 13 KB, and more in the bootloader; but a PC could not read a card with LittleFS.
- **The bootloader measured here cannot delete the update file** either, as `docs/firmware-arch.md` wants. It would have to be larger, or to see by the version that the file is already installed. This is not decided.
- **Zephyr's clock driver** wants the DS3231M's interrupt line, which the board does not connect. So there is a small one of our own.
- **How much of the stacks is used** was measured with the finished firmware: 1.9 KB of 5.
