# Does it fit the GD32VF103CBT6?

**Yes. The finished firmware takes 94.5 KB of flash and 18.3 KB of RAM, and leaves 13.5 KB of flash
beside the [bootloader](../bootloader/): [`../terminal`](../terminal/).** What follows was measured before it existed, and
still tells how much each part takes. It is larger because it reckons with four tasks instead of one, with Zephyr's own
SPI driver and with its FAT library, which the firmware no longer uses.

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
| Zephyr, all drivers, 4 tasks with their stacks | 19.0 KB | 10.8 KB |
| LittleFS on the flash chip | 24.0 KB | 2.4 KB |
| FAT on the SD card, with long file names, only for reading | 13.3 KB | 1.0 KB |
| Console link to the ESP32-C3 | 2.8 KB | 0.5 KB |
| Forth, with access to its RAM chip and to files | 13.5 KB | 2.4 KB |
| Message archive | 6.3 KB | 2.3 KB |
| Screens, address book and running applications | 24.2 KB | 1.6 KB |
| Display, with its font of 2.2 KB | 3.8 KB | 0.1 KB |
| Keyboard | 1.0 KB | 0.1 KB |
| **Firmware so far** | **107.7 KB** | **21.4 KB** |
| [Bootloader](../bootloader/) | 18.6 KB, 20 KB are reserved | not at the same time |
| **Left** | **0.3 KB of 128** | **11 KB of 32** |

What is left had to hold what joins all parts. So the sketch would hardly fit any more; the firmware does, because of what is below.

- **No second copy of the firmware fits.** An update overwrites the old one, so the file must stay on the SD card until all of it is written. After a power cut the bootloader starts over.
- **The bootloader has its own card reader** of 1.8 KB. A sketch with the usual FAT library took 18.3 KB even without the driver for the card.
- **The screens did not fit at first:** 3 KB would have been left. `-msave-restore` lets all functions share the code that saves registers. That saves 7.4 KB, and costs a few cycles in each call.
- **It was tight:** the finished firmware left 2.2 KB. Three things made it 15.3, of which the screen for Bluetooth keyboards has taken 1.8 since:

| Saves | |
|---|---|
| 10.6 KB | The bootloader's card reader instead of Zephyr's FAT library and SD driver, and no traces of the stack or driver for the chip's own flash |
| 2.3 KB | One small [division of 64 bits](../terminal/src/divide.c) instead of libgcc's three |
| 0.3 KB | No jump tables |

- **Optimising while linking** (`-flto`) for our own code would save another 0.7 KB. Zephyr links twice and does not support it for this chip, so it is not worth the risk yet.
- **Zephyr's clock driver** wants the DS3231M's interrupt line, which the board does not connect. So there is a small one of our own.
- **How much of the stacks is used** was measured with the finished firmware: 1.9 KB of 5.
