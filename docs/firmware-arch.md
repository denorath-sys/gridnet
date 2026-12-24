# GRIDNET — Firmware Architecture

## Overview

GRIDNET firmware runs on the GD32VF103 (RISC-V) processor using Zephyr RTOS. The ESP32-C3 handles Wi-Fi mesh and Bluetooth as a co-processor, communicating with the main MCU over UART.

## Operating System

| Parameter | Value |
|---|---|
| RTOS | Zephyr RTOS v3.x |
| Architecture | RISC-V 32-bit (RV32IMAC) |
| Boot time target | < 500ms |
| Board definition | Custom GRIDNET BSP (Device Tree) |
| Filesystem | LittleFS (power-failure safe) |

## Boot Sequence

```
Power on
  → Bootloader (Flash sector 0, never overwritten)
      → Check microSD for gridnet_update.bin
          Found + valid signature → flash new firmware → delete file → continue
          Not found or invalid    → continue normally
  → Zephyr kernel init
  → Device Tree hardware init (GPIO, SPI, I2C, UART)
  → LittleFS mount
  → Channel monitor start
  → UI init → display boot screen
  → READY
```

Boot screen (Commodore 64 homage — `64K RAM SYSTEM` is quoted from the C64,
not this device's memory; the GD32VF103CBT6 has 32KB):

```
**** GRIDNET OS V1.0 ****
64K RAM SYSTEM  8192K FLASH  BLUETOOTH 5.0
PLC CHANNEL: ACTIVE [3 NODES FOUND]
WIFI BRIDGE: STANDBY  MICROSD: 32GB

READY.
█
```

## Task Architecture

Tasks listed in priority order (0 = highest):

| Task | Priority | Stack | Description |
|---|---|---|---|
| CHANNEL_MONITOR | 0 | 512B | V-Sense ISR, automatic channel switching |
| PLC_RX | 1 | 1024B | ST7580 UART interrupt-driven receive |
| MESH_RX | 2 | 1024B | ESP32-C3 UART, Wi-Fi packet receive |
| ROUTER | 3 | 2048B | Routing table, store-and-forward |
| KEYBOARD | 4 | 512B | Reports of the keyboard controller, which reads the keys and the TrackPoint ([`keyboard.md`](keyboard.md)) |
| UI | 5 | 4096B | Forth, LCD draw commands over SPI to the RA8875 (which holds the actual frame buffer in its own onboard SDRAM), screen update |
| BACKGROUND | 6 | 1024B | Battery monitor, LEDs |

**The `ROUTER` task does not run on the GD32VF103.** Routing and forwarding take
19.6 KB of RAM. With 11.3 KB of stacks and 2 KB for the Forth VM that is more than
the 32 KB there are. It runs on the ESP32-C3 in both units:

| | Its node | Main processor |
|---|---|---|
| Terminal | The user's address, key and messages. Alone on the mesh when there is no Adapter | GD32VF103: screen, keyboard, Forth |
| Adapter | An address and key of its own. Forwards, and joins powerline and mesh | none |

- The ESP32-C3 has some 400 KB, and the keys are there already ([`threat-model.md`](threat-model.md) D5) and take another 31 KB.
- The Terminal is a whole node, so it goes on working when the Adapter has no power ([`channels.md`](channels.md) C5).
- The `ROUTER`, `PLC_RX` and `CHANNEL_MONITOR` rows above describe the older plan. `MESH_RX` receives the answers of the ESP32-C3. What the two processors say to each other is in [`console.md`](console.md).

**The rest fits the GD32VF103, with some 2 KB of flash and 11 KB of RAM for
what joins all parts.** Zephyr, drivers, both filesystems, the console link, Forth, the archive, the
screens, the display, the keyboard and the bootloader were built for it and measured: [`firmware/size`](../firmware/size/).

## Node Storage

What the node must not lose in a power cut is not in the filesystem below but in a
partition of its own in the flash of the ESP32-C3:
[`firmware/src/storage`](../firmware/src/storage/). It holds the private key, the
keys of others with what they have sent, our messages until they are
acknowledged, and the numbers already used. It takes at least 28 sectors of
4 KB; 64 (256 KB) are recommended.

It is a log rather than files because nearly everything in it is 12 to 64 bytes,
some of it written before every single acknowledgement.

- **A sector** begins with a 16-byte header: `GNS1`, its number (each use of a sector gets the next one, and sector *n* is in place *n* mod the number of sectors), the oldest sector that still counts, and a CRC32.
- **A record** is a CRC32, a type, a length and up to 248 bytes, padded with `0xFF` to a multiple of 4. All integers are little-endian.
- **Records are only added.** When few sectors are free, what still matters in the oldest is copied to the new one, followed by a `STATE` record. Without that record a sector does not count, so a power cut during the copying leaves the old one valid. All sectors are erased equally often.
- **A peer** is written with a generation number: first its delivered message numbers, then the peer itself, which makes them count.
- **After a write that was cut short** nothing more is written to that sector.
- **A sector that does not hold what was written** is skipped. Three can be broken.

| Record | Contents |
|---|---|
| 1 `STATE` | first unused `SEQ`, hours of the week, introduced yes/no, hours in all, last number of a `KEPT` |
| 2 `IDENTITY` | address, private key |
| 3 `PEER` | slot, generation, address, key, highest `SEQ`, floor, mark, hours, seen yes/no |
| 4 `NUMBERS` | slot, generation, up to 55 delivered numbers |
| 5 `MESSAGE` | destination, `SEQ`, age, type, signed yes/no, text |
| 6 `AGE` | `SEQ`, age |
| 7 `SETTLED` | `SEQ` |
| 8 `KEPT` | number, hour, source, `SEQ`, type, trust and acquainted yes/no, text |
| 9 `DROPPED` | number |
| 10 `LINKS` | for each pairing: address, key, Wi-Fi key. A Terminal's Adapters, or an Adapter's own ([`pairing.md`](pairing.md)) |

**The private key is not encrypted**, as the threat model says. The ESP32-C3's
flash encryption would do that, but it needs writes in multiples of 16 bytes, and
erased flash no longer reads as `0xFF`. This code does not support it yet.

**If the first unused `SEQ` cannot be stored, the node stops sending.** After a
reboot it would use numbers a second time, and that gives away encrypted text.

### Received messages

[`firmware/src/inbox`](../firmware/src/inbox/) keeps them here until the Terminal
has fetched them, so nobody has to be plugged in when a message arrives. The
Terminal asks for the first one, stores it, and only then has it removed ([`console.md`](console.md)). If the
cable is pulled in between, it is offered the same number again and can tell.
Numbers are never used twice.

- **There is room for 96 messages**, at most 24 from one sender and 48 from strangers. One that is in there has been acknowledged, so it is never dropped to make room. Without room a new one is not acknowledged, and its sender keeps it and tries again.
- **And for 32 broadcasts**, at most 4 from one sender and 16 from strangers. They come only once, so here a new one replaces the oldest: the sender's own, or else a stranger's. A stranger's never replaces an acquaintance's. One that cannot be kept is still shown if somebody is there.
- **Game packets do not wait.**
- **Their age is counted in hours of uptime.** There is no clock, and hours without power are missing.

## Filesystem Layout

LittleFS on 8MB SPI Flash:

```
/lfs/
├── mail/             ← the message archive, see below
├── contacts          ← address book, 32 bytes for each of up to 96 names
├── light             ← day or night, and the brightness of each
├── apps/             ← Forth applications: SHOP.FTH, and what it stores in SHOP/
└── config/           ← user settings
```

microSD (if present):

```
/sd/
├── apps/             ← applications to be copied, like shop.fth
├── games/            ← game data
├── media/            ← sounds, assets
└── gridnet_update.bin ← firmware update (checked at boot, deleted after flashing)
```

## Message Archive

[`firmware/src/archive`](../firmware/src/archive/) keeps the user's messages on the
GD32VF103's flash chip. There is a box for each person, with what they wrote and what
was written to them, one for broadcasts, one for those of strangers, and two for each
application. A box keeps the last 128. So whoever sends without end only pushes out
their own messages, and no cleaning up is ever needed.

| | Boxes | When there is no room for a new one |
|---|---|---|
| People | 80, at most 24 of them for strangers | The box goes in which nothing has come for the longest time: rather a stranger's, rather one that has been read |
| Applications | 14: 7 applications, each with one for messages from strangers | The same. So with more than 7 applications that get messages, unread ones can be lost |
| Broadcasts | 2 | |

- **Whoever the user has written to is no stranger**, nor is an acquaintance of the node.
- **What has not been sent yet is never pushed out.** Up to 32 messages can wait for that. A box with one that has no outcome yet is not given up either.
- **An application's messages wait until it takes them**, also while it is not running. If 128 are waiting, new ones are dropped: they were acknowledged, but nobody has read what came before. Those for an application that is not installed are dropped at once, or they would block the ESP32-C3's inbox.
- **What an application sends is not kept.** If power fails before the ESP32-C3 has it, it is lost.
- **Power can fail at any moment.** Each message is written once with all that belongs to it, and only then the index that says where the end is. At boot the archive makes up for an index that is one behind.
- **Space:** 256 bytes for each message, 3 MB if every box is full, of the 8 there are.
- **Time**, by calculation as for files below: 0.15 s to store a message, 7 ms to read one, 0.5 s to start with every box full. Meanwhile the task does nothing else.
- **RAM:** 2.4 KB.

[`post.c`](../firmware/src/archive/post.h) carries messages between the archive and
the ESP32-C3 by the rules in [`console.md`](console.md). If the flash chip refuses
to write, it leaves arriving messages where they are, says so, and tries again every
minute.

All of it belongs in one task, the UI's: LittleFS needs more stack than the 1 KB of
`MESH_RX`. That one only collects bytes. While a message is being stored, no question
is open, so little arrives.

## Forth VM

A sandboxed Forth runs as part of the UI task:
[`firmware/src/forth`](../firmware/src/forth/). The words are listed in
[`tools/forth-vm`](../tools/forth-vm/), whose Python prototype it is held to.

The program an application compiles to, its strings and its variables are in the
128 KB SPI RAM (`U7`) and not in the processor, which only has a cache of 512 bytes
and the stacks. So applications can be much larger than the processor's 32 KB.

| Parameter | Value |
|---|---|
| RAM in the processor | 2.1 KB, and 0.3 KB for files |
| Program, strings and variables | 110 KB together, 2 KB for its screen, and 16 KB for texts that arrive, are read or put together. A program of 2000 short words, 64 KB of source text, fits with an array of 10,000 numbers |
| Flash | 14.5 KB, with access to the RAM chip and to files |
| Numbers | 32 bits, wrap around |
| Stack | 64 values, 64 calls, 16 loops |
| Source text | Read once, a byte at a time, from flash |

An application that loops for ever does not block the UI task: it runs a number of
steps at a time, and can be stopped between any two.

**Speed**, on an emulated RISC-V: 200 to 300 instructions for each word, so at 108 MHz
some 300,000 words a second at best. Each time the cache misses, some 20 to 30 µs for the RAM
chip come on top, by calculation. Plenty for text and turns, too slow for fast
moving pictures. The chip itself has not been measured.

**Messages:** `SEND-MSG` sends to the same application at another address,
`GET-MSG ( -- text address )` takes the oldest one that has arrived. `MSG?` says
whether there is one, `LENGTH` and `CHAR-AT` look into a text. The packet is in
[`protocol.md`](protocol.md), "Forth Application Protocol".

- **The address is proven, the text is not.** `APP_DATA` is encrypted, so the sender is who it says. But anybody can write an application of the same name that sends anything. Bytes that are no characters arrive as question marks.
- **Texts that arrive**, like those from files or put together, go to 16 KB of the 128, in pieces of 32 bytes. That is room for some 70 of the longest or 500 short ones at once. What is neither on the stack nor in a variable makes room when it is needed, so a shop can run for months. Looking for it takes some 0.2 s with a very large array, by calculation, otherwise much less.
- **More than 5 messages a second:** `SEND-MSG` waits. It used to be an error, and then six orders at once would have ended a shop that confirms each.
- **An application does not learn whether its message arrived.** If that matters, let the other side answer.

**Running applications** ([`apps.c`](../firmware/src/ui/apps.c), and [`screens.md`](screens.md) for the user):

- **They come from the microSD card**, are copied to the flash chip and run from there, so the card may be taken out. At most 64 KB of source text, and at most 32 applications. The copy gets its name only when it is complete: after a power cut there is the old one or the new one.
- **One runs at a time**, as there is one RAM chip. It goes on while the user reads messages. What it draws goes to the last 2 KB of that chip, and from there to the display. After a restart of the Terminal the user has to start it again.
- **Esc never reaches it**, so nobody can be locked in.
- **A replaced application** keeps what it has stored, but not the permission to call everybody. Deleting it takes everything, also messages that wait for it.
- The message archive keeps what arrives for each application: `gn_archive_has()` and `gn_archive_take()`. `gn_post_app_send()` sends, puts the name before it, and sends a broadcast as an ordinary `BROADCAST`, without the name.
- A message is gone once the application has taken it. If power fails before it has stored it, it is lost. An application that confirms should store first and confirm then, as the shop in the [README](../README.md) does.

**Files** ([`files.c`](../firmware/src/forth/files.c)) are rows of lines, each a text of
up to 255 bytes. A file needs no opening and no creating.

| Word | |
|---|---|
| `LINES ( file -- n )` | How many it has, 0 if there is no such file |
| `GET-LINE ( n file -- text )` | Line `n`, from 0 |
| `PUT-LINE ( text n file -- )` | Changes line `n`, or adds one if `n` is `LINES` |
| `ERASE ( file -- )` | |

- **A power cut** leaves a line as it was or as it should become, never half, and no other line is touched. The same goes for `ERASE`: all or nothing. Tested on the real LittleFS with some 1500 power cuts in the middle of writing and erasing.
- **Names** are 1 to 8 of `A`–`Z`, `0`–`9` and `-`, so none leads out of the application's own directory.
- **256 KB for each application** at most, in parts of 16 lines (4 KB).
- **The flash chip wears out**, so after 1000 writes at once an application gets one every 5 s, and has to wait for it. At that rate, day and night, it takes more than ten years to wear out 1000 free blocks.
- **Time**, by calculation from what LittleFS does and the flash chip's data sheet: 60 ms to write a line, 3 ms to read one, 0.7 s to erase 800. Writing can take up to 0.4 s, in which the UI task does nothing else.

**Texts:** `JOIN`, `PART`, `POSITION`, `>TEXT`, `>CHAR` and `>NUMBER` put them
together and take them apart ([`tools/forth-vm`](../tools/forth-vm/)).

**Room for more words:** there is none without changing the VM: 64 is as many
as it has a bit for (`replaced` in `forth.h`).

### Security Sandbox

| Rule | Description |
|---|---|
| Address lock | App cannot change source address |
| Rate limit | Max 5 packets/second per app; a faster one has to wait |
| Message size | Max 206 bytes per message, 134 for a broadcast |
| Broadcast | Only if the user has allowed it for this application, with `B` in the list |
| Messages | An app gets only those for an app of its name |
| Filesystem | Each app isolated to `/lfs/apps/<name>/`, 256 KB, in the long run one write every 5 s |
| Screen | Limited to 80×25 character area |

These rules bound what an application can do on the device running it. They
are not a network security model — nothing here authenticates a *remote*
sender. That is the network's job; the design and its simulator are in
[`threat-model.md`](threat-model.md), and no firmware implements it yet.

All of these are enforced. In addition, an application cannot name a memory
address at all. Its variables are numbered, every access is checked, and each value
knows whether it is a number or a string.

## App Distribution

Forth apps (`.fth` files) can be sent peer-to-peer over the network — exactly like BBS-era program sharing. A neighbor shares their market order system, you receive it, it runs locally. **The firmware cannot do that yet:** so far they come only from a microSD card.

In the simulator, encryption proves which peer sent an application
([`threat-model.md`](threat-model.md) D10). It does not prove who wrote it:
unlike firmware updates (below), the application itself carries no signature,
so one that is passed on says nothing about its origin.

## Firmware Update Mechanisms

### 1. microSD Update (Primary — Recommended)

1. Download `gridnet_update.bin` from GitHub releases
2. Copy to microSD root
3. Power off terminal, insert microSD, power on
4. Bootloader detects file, verifies signature, flashes firmware
5. File is deleted, device boots normally

There is no room for a second copy of the firmware, so the new one overwrites the
old. The file is deleted only after all of it is written: if the power fails
before that, step 4 starts over. The signature is checked before anything is erased.

### 2. USB-C DFU Update (Secondary)

**This does not work as described here.** The USB connector goes to the ESP32-C3,
not to the GD32VF103. The ESP32-C3 would have to pass the update on.

1. Hold `FN + F12` while powering on → enters DFU mode
2. Connect USB-C to computer
3. Run: `dfu-util -a 0 -D gridnet_vX.Y.bin`
4. Device reboots automatically

### 3. Over-the-Air (Optional, future)

OTA updates over the mesh network are technically possible but very slow (~hours for 500KB over PLC). Planned as an optional feature for firmware v2.x.

### Signature Verification

All firmware updates are signed. The bootloader verifies the signature before flashing:

```c
if (!verify_ed25519_signature(firmware_buf, firmware_size, PUBLIC_KEY)) {
    bootloader_halt("Invalid signature — update rejected");
}
```

The public key is burned into the bootloader at manufacture. Users who build their own firmware can replace the public key.

This is currently the only authenticated path in the whole system.

## ESP32-C3 Co-processor

The ESP32-C3 handles Wi-Fi and Bluetooth independently, communicating with GD32VF103 over UART at 115200 baud.

| Function | Description |
|---|---|
| Node | Routing, forwarding, keys, messages: the same code in the Terminal and in the Adapter |
| Wi-Fi mesh | ESP-NOW. In the Adapter always; in the Terminal while it has no link to its Adapter ([`channels.md`](channels.md) C5) |
| Wi-Fi link | The Adapter is the access point, the Terminal its client ([`pairing.md`](pairing.md)) |
| Bluetooth 5.0 LE | HID profile — wireless keyboard and mouse support |
| Main processor | Answers its questions over the UART ([`console.md`](console.md)) |

## Hardware Abstraction

All hardware access goes through Zephyr device drivers defined in the GRIDNET BSP:

```
boards/riscv/gridnet/
├── gridnet.dts          ← Device Tree (pin assignments, peripherals)
├── gridnet_defconfig    ← Kconfig defaults
├── board.cmake          ← Build system integration
└── support/
    └── openocd.cfg      ← Debug probe configuration
```

## Power Budget (REV 0.6)

The Channel Layer figures in [`protocol.md`](protocol.md) (~58/260/138mA) describe the
PLC Adapter's mains-powered channel-switching current, not the
battery-powered Terminal's total draw — the Terminal has no PLC SoC at all
(see "ESP32-C3 Co-processor" above) and always talks to its adapter, or to
other terminals in mesh fallback, over WiFi. An earlier revision of this
project used those channel-layer numbers as a stand-in for the Terminal's
whole-device battery life, which left out its two biggest continuous
loads entirely: the TFT backlight and the keyboard backlight.

Recomputed here from typical datasheet-class figures for the actual named
parts (see [`hardware/bom.md`](../hardware/bom.md)) — not measurements, since no hardware
exists yet to measure:

**Active use** (screen on, WiFi connected with mesh traffic, keyboard backlight on)

| Component | Current |
|---|---|
| MCU (GD32VF103CBT6 @108MHz, active) | 45mA |
| ESP32-C3 WiFi mesh, connected + traffic (avg) | 90mA |
| RA8875 controller (driving display) | 30mA |
| TFT backlight (5", mid brightness) | 150mA |
| Keyboard backlight (60× amber LED, multiplexed) | 30mA |
| Misc (RTC, SPI flash/SRAM idle, TrackPoint, µSD idle) | 10mA |
| **TOTAL** | **355mA** |

**Standby** (screen off, connected to the Adapter, which does the network's work)

| Component | Current |
|---|---|
| MCU (Zephyr tickless idle) | 3mA |
| ESP32-C3 WiFi modem/light-sleep (wakes for the access point's beacons) | 8mA |
| Display: OFF | 0mA |
| Keyboard backlight: OFF | 0mA |
| Misc (RTC, idle peripherals) | 3mA |
| **TOTAL** | **14mA** |

Runtime, at 6700mAh ([`hardware/bom.md`](../hardware/bom.md)) and ~88% typical
boost-converter efficiency (IP5306-class):

- Active use: ~16.6 hours (~0.7 days) — not the "~5 days active use" the
  top-level README claimed before this revision.
- Active use at full brightness, by day: ~13 hours. The display then takes up to 280mA in all instead of 180mA ([`hardware/bom.md`](../hardware/bom.md)), which makes 455mA.
- Standby (screen off): ~421 hours (~17.5 days).
- **Standby in an outage: ~65 hours (~2.7 days).** Without an access point nobody
  holds a frame back until the radio wakes, so the ESP32-C3 has to listen all the
  time: about 84 mA instead of 8, 90 mA in all. Terminals that sleep and wake
  together would do better, and need a common clock first.

A multi-day runtime figure is physically real for this battery — just only
in the low-power standby/mesh-listening state, not with the screen on and
in active use. The two states differ by roughly 25×, which is the number
worth remembering here; the absolute mA figures are estimates that will
shift once real firmware power management (backlight PWM level, WiFi sleep
duty-cycling, MCU sleep aggressiveness) exists to measure against — none of
that has been written yet.

## Development Status

| Component | Status |
|---|---|
| Architecture design | ✅ Complete |
| Zephyr BSP / Device Tree | 📋 Planned — starts after PCB prototype |
| ST7580 PLC driver | 📋 Planned |
| LCD driver (RA8875) | 🚧 Written and tried on a stand-in for the chip, not on hardware ([`screens.md`](screens.md), "The driver") — see `hardware/bom.md` REV 0.5 history: ILI9488 (REV 0.4) doesn't support this display's 800×480 resolution |
| Keyboard / TrackPoint driver | 🚧 The GD32VF103's half is written and tested on a PC ([`keyboard.md`](keyboard.md)); the controller's program is not |
| PLC protocol stack | 🔄 Packet format done and tested on a PC ([`firmware/src/protocol`](../firmware/src/protocol/)); signing and encryption below |
| Routing tables | 🔄 Done and tested on a PC ([`firmware/src/router`](../firmware/src/router/)): 10.0 KB of RAM |
| Forwarding, flooding, retries, store-and-forward | 🔄 Done and tested on a PC ([`firmware/src/node`](../firmware/src/node/)): 9.7 KB of RAM on top of the routing tables. Storage: [`firmware/src/storage`](../firmware/src/storage/) and [`inbox`](../firmware/src/inbox/), 5.3 KB of RAM, see "Node Storage" |
| Pairing Terminal and Adapter | 🔄 Done and tested on a PC and an emulated RV32 ([`firmware/src/pairing`](../firmware/src/pairing/)), see [`pairing.md`](pairing.md) |
| Between the two processors | 🔄 Done and tested on a PC ([`firmware/src/console`](../firmware/src/console/)), see [`console.md`](console.md) |
| Message archive | 🔄 Done and tested on a PC, an emulated RV32 and the real LittleFS ([`firmware/src/archive`](../firmware/src/archive/)) |
| Screens | 🔄 Messages, people, pairing, applications: done and tested on a PC ([`firmware/src/ui`](../firmware/src/ui/)), see [`screens.md`](screens.md) |
| Forth VM | 🚧 Written and tested on a PC, with all that is needed to run applications |
| Wi-Fi mesh (ESP32-C3) | 📋 Planned |
| Bluetooth HID | 📋 Planned |
| Firmware update (microSD + DFU) | 📋 Planned |
| Message authentication and encryption | 🔄 Done and tested on a PC and an emulated RV32 ([`firmware/src/auth`](../firmware/src/auth/)), with Monocypher: 31 KB of RAM on the ESP32-C3. See [`threat-model.md`](threat-model.md) |

---

Last updated: 2026 — REV 1.0
