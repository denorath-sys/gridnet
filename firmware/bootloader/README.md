# The Terminal's bootloader

The first 20 KB of the GD32VF103CBT6's flash. It installs newer firmware from the microSD card and starts it.

**It has never run on real hardware**, only on the PC and on the [emulated Main Board](../terminal/#trying-it-without-a-board).

| File | |
|---|---|
| [`../src/boot/boot.c`](../src/boot/boot.h) | What it decides, and the format of the file |
| [`../src/boot/card.c`](../src/boot/card.h) | Reading the card: SD over SPI, FAT16 and FAT32 |
| [`main.c`](main.c), [`start.S`](start.S), [`bootloader.ld`](bootloader.ld) | Clocks, SPI, flash; no RTOS and no interrupts |
| [`pack.py`](pack.py) | Makes keys, and `gridnet.bin` from the firmware |

[`../terminal/build.sh`](../terminal/build.sh) builds it together with the firmware. It takes 19.1 KB, of which most is
Monocypher's Ed25519. It writes with the display's own font, because there is no room for ours.

## Installing

Copy `gridnet.bin` to the card's first directory, put the card in, and switch on. That takes 8 s. The file may
stay on the card.

- **Only a higher version is installed.** So nothing happens at the next start, and nobody can bring back an old version with known holes. If the installed firmware is not complete, any genuine version is taken.
- **The signature is checked before anything is erased**, and again over what was written, because the card could give something else the second time.
- **The power may fail at any moment.** There is no room for a second copy, so the old firmware is overwritten. Its first page goes first and the new one's comes last. Until that is there, nothing is started and the next start begins again from the card. Without the card, the display asks for it.
- **At each start** the firmware's CRC-32 is checked. That takes a small part of a second. The signature is not checked then: whoever can write to the flash can replace the bootloader as well.
- **Cards** with FAT16 or FAT32, with a partition table (MBR) or without. Cards of 64 GB and more usually come with exFAT, which it cannot read.

## Keys

The bootloader contains one public key, and takes only firmware signed with the private key belonging to it.

**There is no private key in this repository.** Without one, `build.sh` makes a pair in its directory (`key`,
readable only by you). Keep that file: without it, a board with this bootloader can only get other firmware by
JTAG. Give another one with `KEY=<file>`.

## Write protection

At its first start the bootloader sets the chip's option bytes so that its own 20 KB can no longer be erased or
written. It counts from the second start on. A mistake in the firmware can then no longer make the
Terminal unable to start. Updates from the card work as before.

- **It does not stop an attacker.** A program that wants to can take the protection away as well, and so can anybody with JTAG.
- **If the power fails during that first start** (for some 50 ms, at most 300), the chip can end up locked against JTAG. The Terminal works and takes updates all the same, and protects itself at the next start. Taking the lock away makes the chip erase its whole flash, so the bootloader never does that.
- **To put another bootloader on the board**, take the protection away first. With OpenOCD:

```
halt
flash protect 0 0 last off
reset halt
flash write_image erase terminal.bin 0x08000000
reset
```

`reset halt` matters: if the old bootloader runs in between, it protects itself again. On a chip that is locked,
`stm32f1x unlock 0` has to come before, and erases everything. These commands are from OpenOCD's manual and source and have not been tried on a board.

## Open

- **Who keeps the key for releases**, and where. Whoever has it can put any program on every device.
- **Somebody who has the device in their hands** can cut the power while it installs, and then put in an older genuine version. They could as well open the case and use JTAG.
- **An update by USB.** The USB connector goes to the ESP32-C3.
