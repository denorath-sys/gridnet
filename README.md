<p align="center">
  <img src="media/logo-cyan.svg" width="480" alt="GRIDNET">
</p>

# GRIDNET — Powerline Mesh Terminal

> *Messages between neighbours, over the power line and a Wi-Fi mesh. No internet. No GSM. No servers.*

[![Hardware: CERN-OHL-W-2.0](https://img.shields.io/badge/Hardware-CERN--OHL--W--2.0-blue)](LICENSE)
[![Firmware: GPL-3.0](https://img.shields.io/badge/Firmware-GPL--3.0-blue)](firmware/LICENSE)
[![Tests](https://github.com/denorath-sys/gridnet/actions/workflows/tests.yml/badge.svg)](https://github.com/denorath-sys/gridnet/actions/workflows/tests.yml)
[![Status: design stage](https://img.shields.io/badge/Status-Design_stage-yellow)](#project-status)
[![CPU: RISC-V](https://img.shields.io/badge/CPU-RISC--V_GD32VF103-orange)](docs/firmware-arch.md)
[![Powerline: ST7580](https://img.shields.io/badge/Powerline-ST7580-red)](docs/plc-coupling.md)

<p align="center">
  <a href="media/gridnet.mp4"><img src="media/video.png" width="720" alt="Watch the video: GRIDNET in 69 seconds"></a><br>
  <em>69 seconds, with sound and captions. The voice is synthetic (ElevenLabs); the screens and boards are the project's own.<br>
  Two things in it are too good: the wires in the walls only help <a href="#in-a-power-cut">while there is electricity</a>, and in full sun the screen is hard to read. The Adapter's board has changed since.</em>
</p>

> [!WARNING]
> **One of the boards is connected to 230 V mains, which can kill.** No board has been built, and no qualified person has
> reviewed the design. We know of [faults](#project-status) in the Adapter's board. **Do not order or build it yet.**

**Help wanted most:** somebody who has designed mains-powered electronics, to [look at the Adapter's board](https://github.com/denorath-sys/gridnet/issues/52).

---

## What Is GRIDNET?

An open-hardware terminal for writing to the people in your building and next door. It comes in two parts:

- **The Terminal** — screen, keyboard, battery and radio, in the shape of a small laptop.
- **The Adapter** — a box with a cord to the wall socket. It sends messages over the wiring that is already there.

No internet, no cell towers, no central servers, no accounts.

![How it works with mains, and in a power cut](media/how-it-works.png)

**The power line and the radio are not each other's fallback.** They reach different people. The power line carries to
*electrical* neighbours, on the same segment and in practice the same phase. The Wi-Fi mesh carries to *physical* ones, through
walls into the next flat. While there is mains, both run all the time, and the router picks for each destination ([`docs/channels.md`](docs/channels.md)).

### In a power cut

**The power line carries nothing then, and the Adapters are off.** What is left is the radio between Terminals that are switched on:
each joins the mesh by itself and runs from its battery. Wi-Fi is made for short distances, so a message gets further only
if enough neighbours have a Terminal, too. How far it really gets [nobody has measured](#known-limits).

So the full network is for when **the internet or the phones are down and the electricity is not**, and for every ordinary day.

## Why?

| | |
|---|---|
| 🏘 **Neighbourhoods** | Local messages without a subscription or an account |
| 📵 **Outages** | Reach the neighbours when internet and phones are down. Without electricity as well, only as far as the radio carries |
| 🛒 **Local shops** | An order system in some 15 lines of Forth, without a cloud or a monthly fee |
| 👾 **Tinkerers** | Amber screen, mechanical keys, Forth, RISC-V |

### Why not Meshtastic?

If you want something for a disaster, and today, **take a LoRa radio with [Meshtastic](https://meshtastic.org/docs/introduction)**. It exists, costs less
and reaches further.

| | GRIDNET | Meshtastic |
|---|---|---|
| **Can be bought** | No, nothing has been built | Yes |
| **Cost for one person** | Hundreds of dollars, see [Hardware](#hardware) | Around €100 with [its own keyboard](https://openelab.io/products/lilygo-t-deck-plus); less for a radio that is used with a phone |
| **Reach of its radio** | The next flat, by estimate | [Typically 2 to 5 km](https://en.wikipedia.org/wiki/Meshtastic) |
| **Without electricity** | Terminals only | Yes, from batteries |
| **Over the power line** | Yes, while there is mains | No |
| **What you write on** | 64 mechanical keys and a 5" screen | Usually a phone |

What GRIDNET wants to add is a path through the wiring, where radio has a hard time, and a device that stays on the desk
and is pleasant to write on. Whether that is worth it has to be tried in a real building. LoRa in place of Wi-Fi between the
houses is an open question.

---

## What It Looks Like

Every screen below is drawn by the firmware itself, running on a PC. More of them, with the keys: [`docs/screens.md`](docs/screens.md).

| | |
|---|---|
| ![List of conversations](docs/screens/2-messages.png) **Messages.** One line for each conversation | ![A conversation](docs/screens/3-conversation.png) **A conversation.** Each message says how far it has got |
| ![The same in day mode](docs/screens/11-day-conversation.png) **Day mode,** for bright places. In full sun it is still [hard to read](docs/screens.md) | ![Applications](docs/screens/12-applications.png) **Applications,** copied from a microSD card |

![The keyboard](docs/keyboard.png)

The keyboard is a Turkish Q with arrows, a block of digits, and four keys for the light ([`docs/keyboard.md`](docs/keyboard.md)).

![The boards of the Terminal and the Adapter, rendered](media/boards.jpg)

![The keyboard board, rendered](media/keyboard-board.jpg)

All three boards are drawn and routed in KiCad: the [Main Board](hardware/pcb/main-board/), the [Adapter's board](hardware/pcb/plc-board/) and the [keyboard board](hardware/pcb/keyboard-board/).
These are renderings, not photographs. A few parts have no 3D model and show as bare pads.

---

## Project Status

**Nothing has been built yet.** The design and much of the firmware exist, and the firmware has only run on PCs and emulators.

**Made with AI.** One person directs this project. An AI assistant (Claude) has written nearly all of the firmware, the tests and these
documents, and has drawn the boards and the cases by program. Where it says "checked", programs and the assistant did that
against data sheets, not an engineer. Nobody with a qualification in electronics has reviewed any of it.

| Part | Status |
|---|---|
| Main Board | 🔄 Drawn and routed, **not reviewed**. KiCad's design rules pass. Waits for a human look at the autorouted copper |
| Adapter's board | ⚠️ Drawn and routed, **not reviewed, with known faults**: the chosen capacitor `C17` is not allowed in series with the mains by its maker, and the filter that the supply module's data sheet shows is missing ([details](hardware/pcb/plc-board/README.md)). After that it waits for a human look at the analogue copper, the transformer's insulation, and the mains clearances |
| Keyboard board | 🔄 Drawn and routed, **not reviewed**. KiCad's design rules pass |
| Protocol | 🔄 Routing, encryption, signing and pairing run in a [simulator](tools/protocol-sim/), also against an attacker |
| Firmware: network | 🔄 Packets, routing, forwarding, signing, encryption, storage, inbox, pairing: written in C, held to the simulator. The [ESP32-C3's program](firmware/radio/) joins them with Wi-Fi, Bluetooth keyboards and the [powerline modem](firmware/src/plc/plc.h): Terminals and Adapters pair and exchange messages on emulated chips |
| Firmware: Terminal | 🔄 Screens, display driver, keyboard and its [controller](firmware/keyboard-controller/), message archive, Forth applications, the [main program](firmware/terminal/) that joins them, and a [bootloader](firmware/bootloader/) that installs signed updates from a microSD card: written in C. All of it runs on an emulated board and fits the chip |
| Cases | 🔄 Drawn for a 3D printer and checked by a program: the [Terminal's](hardware/case/terminal/) and the [Adapter's](hardware/case/adapter/). None printed yet |
| Prototype | 📋 **The next step.** The [production files](hardware/pcb/production/) and parts lists are there, and [the plan](docs/bring-up.md) for what to try and measure in which order. First the known faults have to go and somebody has to review the boards |
| Transmit level | 🔄 Set to about 0.76 Vrms by calculation. To be measured on a prototype, and the limit to be confirmed in the text of EN 50065-1 ([why](docs/electrical-safety.md)) |
| Survey of real buildings | 📋 How far the power line and the mesh carry is still an estimate. For the radio, a few development boards in a real building could tell before anything is ordered |

The details are in [`firmware/README.md`](firmware/README.md), [`docs/firmware-arch.md`](docs/firmware-arch.md) and the README of each board.

---

## Hardware

### Terminal

| | |
|---|---|
| **Processor** | GD32VF103CBT6 — RISC-V, 108 MHz, 32 KB RAM, 128 KB flash |
| **Wireless** | ESP32-C3-MINI-1U — Wi-Fi 2.4 GHz mesh, Bluetooth 5.0 LE for a keyboard. It also holds the private key and does the routing |
| **Display** | 5.0" IPS, 800×480, 450 cd/m², RA8875 controller. Amber on black by night, black on white by day |
| **Keyboard** | 64 mechanical keys (Kailh low profile), amber light, read by a CH32V203K8T6 |
| **Sound** | 28 mm speaker, PAM8302A |
| **Storage** | 8 MB of flash, microSD |
| **Battery** | A pack of 6600 mAh with its own protection. Estimated: 12 hours with the screen on, 12 days on standby at an Adapter, 11 days when it also has to keep the mesh alive |
| **Charging** | USB-C, some 8 hours, also while it is in use, with a charger that gives 1.5 A or more |
| **Antenna** | External, up to 2.33 dBi |
| **Size** | 300 × 178 × 86 mm with the display fixed at 45°, some 1.1 kg by estimate ([the case](hardware/case/terminal/)) |

### Adapter

| | |
|---|---|
| **Powerline modem** | ST7580 at 110 kHz (CENELEC band B), 4800 bit/s |
| **Wireless** | ESP32-C3. The Terminal reaches it by Wi-Fi, once [paired](docs/pairing.md) by a code that its light flashes |
| **Supply** | HLK-5M05, 230 V AC to 5 V, isolated. No connector but the mains plug: it talks to the Terminal by Wi-Fi only |
| **Protection** | Fuse, varistor with a thermal cutoff inside (TMOV20RP275E), and clamps behind the coupling capacitor |

**What it costs.** [`hardware/bom.md`](hardware/bom.md) adds up to about $234 for the parts of one Terminal and one Adapter, and that is too low:
some prices there are old, and soldering, shipping, tax and minimum quantities are missing. For the first two Terminals and two
Adapters together we estimate **about $1,200 before tax** (January 2027), without instruments.

---

## How It Works

### Packet Format

```
[AA AA AA][55][LEN 2B][SRC 4B][DST 4B][NEXT 4B][SEQ 4B][TYPE 1B][PAYLOAD][SIG 64B?][CRC16 2B]
 preamble  sync  len    source   dest    next hop  seq     type     data   if signed checksum

TYPE byte:  [7] SIGNED   [6] RELAYED   [5:0] type code
```

### Addressing

Hierarchical 4-byte address — no central registry required:

```
[CITY 1B][DISTRICT 1B][BUILDING 1B][UNIT 1B]
  01         03           07          12       →  01.03.07.12
```

The full protocol is in [`docs/protocol.md`](docs/protocol.md), and what the network does with a packet in [`docs/routing.md`](docs/routing.md).
Messages wait up to seven days for a recipient who is away.

### Security

Every node has an Ed25519 key. Messages are encrypted for their recipient, broadcasts and routing are signed, and
replays are refused. [`docs/threat-model.md`](docs/threat-model.md) has the reasoning and the limits; the main ones are [below](#known-limits).

### Applications in Forth

People write and share applications in a sandboxed Forth. An application has 128 KB of memory, its own files, and a limit
of five messages a second. It cannot pretend to be another sender. Applications come from a microSD card; passing them on
over the network is planned.

A customer's side of a small shop (run by
the firmware's own tests, and by the reference VM in [`tools/forth-vm`](tools/forth-vm) — see that directory's
README for why `S"` and `KEY? IF KEY ...` are used instead of the shorter
but non-functional `"` / `KEY? SEND-MSG` you might expect):
```forth
: HEADER
  0 0 S" ╔═══════════════╗" WRITE
  0 1 S" ║  CORNER SHOP  ║" WRITE
  0 2 S" ╚═══════════════╝" WRITE ;

: ORDER
  HEADER
  0 4 S" 1. Bread  2. Milk" WRITE
  KEY? IF KEY S" 01.03.07.99" SEND-MSG THEN ;

: MAIN BEGIN ORDER 1000 WAIT AGAIN ;
MAIN
```

And at the shop, which stores each order, shows it and only then confirms it. The
orders are still there after a power cut:
```forth
: ORDERS S" ORDERS" ;
: ADD ( text file -- ) DUP LINES SWAP PUT-LINE ;
: SHOW ORDERS LINES 0 DO 0 I I ORDERS GET-LINE WRITE LOOP ;
: TAKE
  GET-MSG DUP S"  wants " JOIN ROT JOIN ORDERS ADD
  SHOW S" Thank you" SWAP SEND-MSG ;

: MAIN SHOW BEGIN MSG? IF TAKE THEN 200 WAIT AGAIN ;
MAIN
```

### Outside the Terminal

The firmware is plain C99 and builds on a PC:

```bash
make -C firmware/tests
```

It needs a C compiler and Python 3; see [`firmware/README.md`](firmware/README.md).

---

## Electrical Safety

GRIDNET puts a low-voltage signal on the mains through a transformer. It does not energise the wire.

- **The signal is small.** For the band in use, EN 50065-1 appears to allow general equipment 1.26 Vrms. The ST7580 could deliver 4.95 Vrms, so the firmware turns it down to about 0.76. That is calculated, not measured yet.
- **It sits at 110 kHz**, 2200 times the grid frequency, where household power supplies filter it out. Smart meters and HomePlug work in the same way.
- **The closed case is what protects the user.** Nothing that conducts leaves the Adapter except the pins of its plug; the Terminal reaches it by Wi-Fi. Behind the case the coupling transformer and the HLK-5M05 separate the electronics from the mains, but the transformer is not made to protect people.
- **Protection**: a fuse before everything else, a varistor for surges that cuts itself off when it overheats, and clamps around the modem.

⚠️ **Not certified, and not measured.** GRIDNET cannot claim to meet EN 50065-1 before the emissions of a prototype have
been measured. The Adapter is connected to the mains. Do not build it without experience with mains voltage.
See [`docs/electrical-safety.md`](docs/electrical-safety.md).

---

## Known Limits

They are listed here so that nobody has to discover them.

- **Encryption hides the text and nothing else.** Everyone on the segment sees who writes to whom, when and how much. Emergency broadcasts are in the clear.
- **Keys are permanent.** Whoever recorded the wire and later gets hold of a device can read its old messages.
- **First contact is trusted.** Whoever is heard first under an address owns it on that device, until two people compare fingerprints.
- **A signature proves who said it, not that it is true.** A node can announce a route that does not exist, and only be identified for it.
- **Strangers are limited, the patient are not.** Unknown keys share a small allowance of airtime, but a key that has been around for some three days gets its own. Every Terminal makes itself known every three hours for that.
- **Duplicate addresses are found but not resolved.** One of the two owners has to choose another.
- **No power line in a power cut.** The Adapter has no battery and, for safety, no socket to feed it through. Who is out of reach by radio is out of reach until the mains is back.
- **The range is unmeasured.** Every figure for routing and channels comes from data sheets and arithmetic.
- **It takes many neighbours.** If the radio only reaches the flats beside, above and below, and half of 36 flats have a Terminal, fewer than half of the pairs among them can reach each other in a power cut. If 9 in 10 have one, nearly all can. That is a count of random cases, not a measurement.
- **Encrypted radio may need a permit** in some countries. We have not clarified that for any.
- **Stolen devices, traffic analysis and jamming** are out of scope.

---

## Repository

| Path | Contents |
|---|---|
| [`docs/`](docs/) | [Protocol](docs/protocol.md) · [routing](docs/routing.md) · [channels](docs/channels.md) · [threat model](docs/threat-model.md) · [pairing](docs/pairing.md) · [between the two processors](docs/console.md) · [firmware](docs/firmware-arch.md) · [screens](docs/screens.md) · [keyboard](docs/keyboard.md) · [electrical safety](docs/electrical-safety.md) · [Adapter's power](docs/plc-adapter-power.md) · [line coupling](docs/plc-coupling.md) · [building a prototype](docs/bring-up.md) |
| [`hardware/`](hardware/) | KiCad projects of the three boards, the cases of the [Terminal](hardware/case/terminal/) and the [Adapter](hardware/case/adapter/), and the [bill of materials](hardware/bom.md) |
| [`firmware/`](firmware/) | The firmware in C, its tests, and the keyboard controller's program |
| [`tools/`](tools/) | [Protocol simulator](tools/protocol-sim/) and [Forth prototype](tools/forth-vm/), in Python |
| [`media/`](media/) | Logo, video and pictures |

---

## Looking For

- Someone to **review the boards** before they are made, above all the Adapter's mains side and the analogue part around the ST7580 ([what to look at](docs/bring-up.md#0-the-review))
- Anyone with **field experience in powerline communication**
- **Firmware developers**: Zephyr on RISC-V, ESP32-C3
- People who would **run a node in their building**

Open an [issue](../../issues), or see [`CONTRIBUTING.md`](CONTRIBUTING.md).

---

## Inspiration

**Minitel** — France's pre-web national terminal network. A whole country connected, locally, before the internet existed.

**FidoNet** — A global decentralized BBS network built by hobbyists. Store-and-forward over phone lines. No servers. No company.

**ThinkPad** — A design philosophy: every detail intentional, built to last, keyboard first.

---

## License

Hardware and documentation: [CERN Open Hardware Licence v2 — Weakly Reciprocal](LICENSE).
Firmware and tools: [GPL-3.0](firmware/LICENSE), except [`firmware/lib/monocypher`](firmware/lib/monocypher/) (2-clause BSD or CC0).
Some KiCad footprints come from others under their own licences, named in the README beside them
([Adapter](hardware/pcb/plc-board/gridnet_footprints.pretty/README.md), [Main Board](hardware/pcb/main-board/gridnet_footprints.pretty/README.md)).

© 2026 Yasar — Open Hardware Project
