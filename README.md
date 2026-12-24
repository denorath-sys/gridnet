<p align="center">
  <img src="media/logo-cyan.svg" width="480">
</p>

# GRIDNET — Powerline Mesh Terminal

> *Communicate over the power grid. No internet. No GSM. No servers.*

[![License: CERN-OHL-W-2.0](https://img.shields.io/badge/Hardware_License-CERN--OHL--W--2.0-blue)](https://ohwr.org/cern_ohl_w_v2.txt)
[![Status: Concept / Design Stage](https://img.shields.io/badge/Status-Design_Stage-yellow)]()
[![Platform: RISC-V](https://img.shields.io/badge/CPU-RISC--V%20GD32VF103-orange)]()
[![OS: Zephyr RTOS](https://img.shields.io/badge/OS-Zephyr_RTOS-green)]()
[![PLC: ST7580](https://img.shields.io/badge/PLC-ST7580_CENELEC-red)]()

---

## What Is GRIDNET?

GRIDNET is an open hardware mesh communication terminal that uses **existing power line infrastructure** as its transmission medium. Plug the adapter into any wall outlet — the terminal connects to your neighborhood network instantly.

No internet required. No cell towers. No central servers. No accounts.

When grid power fails, the Terminal carries on alone: it runs from its battery and joins the mesh itself, from flat to flat. To use the powerline as well, power the adapter from the Terminal over a cable — the wire is still a conductor whether or not it's energised.

The Wi-Fi mesh is not a fallback for the powerline. The two carry to different places: PLC reaches **electrical** neighbours (the same distribution segment, and in practice the same phase), the mesh reaches **physical** ones (adjacent flats, through walls). A neighbour on another phase in the same building is often unreachable over the wire and one mesh hop away. Both run all the time and the router picks per destination — see [`docs/channels.md`](docs/channels.md).

```
Tether:      [Terminal] ←WiFi→ [its own PLC Adapter]      private link to your own modem
PLC:         [Adapter] ←powerline→ [Adapter]              same segment, same phase
Mesh:        [Adapter] ←ESP-NOW→ [Adapter]                physically adjacent, any phase
Outage mode: [Terminal] ←ESP-NOW→ [Terminal]              on battery; plug in the adapter to add the powerline
```

---

## Why Does This Exist?

Every year, earthquakes, floods, and infrastructure failures cut millions of people off from communication. The internet fails. Cell towers fail. But in most of these scenarios, one thing survives: **the physical power line wiring**.

GRIDNET turns that infrastructure into a resilient local network — inspired by Minitel (France's pre-web national terminal network), FidoNet (a global decentralized BBS built by hobbyists), and the ThinkPad design philosophy (tools built to last).

---

## Hardware Overview

The system consists of two units:

### Terminal
The user-facing device. ThinkPad-inspired clamshell form factor.

| Component | Details |
|---|---|
| **Processor** | GD32VF103CBT6 — RISC-V, 108MHz, 32KB RAM, 128KB Flash |
| **Wireless** | ESP32-C3-MINI-1U — Wi-Fi 2.4GHz mesh + Bluetooth 5.0 LE |
| **Display** | 5.0" IPS TFT LCD, 800×480, 450 cd/m², RA8875 controller (onboard SDRAM frame buffer), 256 colors, white backlight; amber on black by night, black on white by day |
| **Keyboard** | 40 mechanical keys (Kailh LP), Turkish Q, amber LED backlight, red TrackPoint — see [`docs/keyboard.md`](docs/keyboard.md) |
| **Right panel** | M1–M4 for the light + 4×4 numeric keypad + speaker |
| **Speaker** | 1W / 8Ω + PAM8403 amplifier |
| **Storage** | 8MB SPI Flash (LittleFS) + microSD slot |
| **Battery** | 2× 18650, 3350mAh-class genuine cells (~6700mAh total), ~17h active use (screen on) / ~17.5 days standby (screen off, mesh-listen only) — see [`docs/firmware-arch.md`](docs/firmware-arch.md) Power Budget for the full breakdown |
| **Charging** | USB-C, ~4 hours |
| **Antenna** | External, ≤2.33 dBi, on a bulkhead SMA in the case wall — reached by an MHF III / W.FL pigtail from the module's own antenna jack, not by board copper (the module has no RF pad; see [`hardware/pcb/main-board`](hardware/pcb/main-board)) |
| **Dimensions** | ~300 × 160 × 28mm, ~680g — an estimate; the case is not drawn |
| **OS** | Zephyr RTOS, custom RISC-V BSP |

### PLC Adapter
Separate unit. Plugs directly into any wall outlet (Schuko). Connects to terminal over Wi-Fi — no cables in normal use, and [paired](docs/pairing.md) by a code that its light flashes; during a grid outage a USB-C cable can power it from the Terminal's battery, to keep the powerline in use. Replaceable independently.

| Component | Details |
|---|---|
| **PLC SoC** | ST7580 — CENELEC EN50065, OFDM/FSK (band selection under review, see [`docs/electrical-safety.md`](docs/electrical-safety.md)) |
| **Wireless** | ESP32-C3 — Wi-Fi AP for terminal connection |
| **Outage power** | USB-C inlet from the Terminal's battery + 1F supercapacitor hold-up |
| **PLC supply** | MT3608 boost, 5V → 12V for the ST7580's power amplifier |
| **Protection** | TVS P6KE250CA + MOV S20K275 (2 layers; the relay/optocoupler layer went with the inverter) |
| **Power** | HLK-5M05 SMPS, 230VAC → 5VDC |
| **Indicators** | 3× LED: Power / PLC / Wi-Fi |

**Prototype BOM cost: ~$162.78 USD** for one Terminal plus one Adapter — ~$116.91 and ~$45.87 respectively (single unit, retail component pricing). See [`hardware/bom.md`](hardware/bom.md) REV 0.10 for the full breakdown, including why the earlier ~$112 and ~$166.65 figures were both wrong.

---

## Architecture

### Communication Stack

```
┌─────────────────────────────────────────┐
│           APPLICATION LAYER             │
│   Messaging / Games / Forth Apps        │
├─────────────────────────────────────────┤
│           ROUTING LAYER                 │
│   Store-and-forward, 7-day retention    │
│   Mesh routing, automatic repeating     │
├─────────────────────────────────────────┤
│           CHANNEL LAYER                 │
│   Two interfaces, chosen per            │
│   destination by cost — not ranked      │
├─────────────────────────────────────────┤
│           PHYSICAL LAYER                │
│   ST7580 OFDM/FSK, EN 50065-1 limited   │
│   ESP32-C3 Wi-Fi 2.4GHz                 │
└─────────────────────────────────────────┘
```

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

### Outage Operation

The wire is a conductor whether or not the grid is energising it, so PLC
signalling works during an outage. What stops is the adapter's own power:
it runs from mains, and there is no battery inside it.

**The Terminal does not need it.** Address, key and messages are in the
Terminal. With mains it leaves the network's work to the adapter; when the
adapter falls silent it joins the Wi-Fi mesh itself and forwards for others.
Nobody has to do anything. An estimated 16 hours with the screen on, or under
three days of listening with it off. See [`docs/channels.md`](docs/channels.md) C5.

**A cable adds the powerline**, for places that radio does not reach: over
USB-C the adapter runs from the Terminal's battery. That leaves roughly 5–6
hours with the screen on, ~9 hours with it off.

Nothing is injected onto the wire, and there is no arbitration between
adapters — every node transmits normally under CSMA/CA, exactly as it does
when the grid is up.

Earlier revisions specified a 24V "inverter mode" here instead. It was
removed: it could never have run (the adapter had no power source during
an outage) and it sat 5–24× outside EN 50065-1's signal limits. See
[`docs/plc-adapter-power.md`](docs/plc-adapter-power.md) for the full
analysis, and [`docs/electrical-safety.md`](docs/electrical-safety.md) for
the compliance correction.

### Software Architecture

- **RTOS:** Zephyr (RISC-V support, tickless idle, LittleFS)
- **Boot time:** < 500ms target
- **Tasks:** CHANNEL_MONITOR (0) → PLC_RX (1) → MESH_RX (2) → ROUTER (3) → KEYBOARD (4) → UI (5) → BACKGROUND (6)
- **Filesystem:** LittleFS on 8MB Flash + microSD

What the user sees: [`docs/screens.md`](docs/screens.md), with pictures. What they type on: [`docs/keyboard.md`](docs/keyboard.md).

Boot screen (Commodore 64 homage), planned:
```
**** GRIDNET OS V1.0 ****
64K RAM SYSTEM  8192K FLASH  BLUETOOTH 5.0
PLC CHANNEL: ACTIVE [3 NODES FOUND]
WIFI BRIDGE: STANDBY  MICROSD: 32GB

READY.
█
```

### Forth VM — Application Platform

Users write and share applications in a sandboxed Forth. An app has 128 KB of memory for its program and data. They come from a microSD card; passing them on over the network, like in the BBS era, is planned.

Security constraints: source address lock, rate limit (5 packets/sec), max 206 bytes/message, filesystem isolation per app.

Example — local market order system in ~15 lines (run by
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

---

## Electrical Safety

GRIDNET puts a low-voltage signal on the mains through a transformer. It does not energise the wire.

- **Signal level is bounded by EN 50065-1**: 5 Vrms at 9 kHz falling to 1 Vrms at 95 kHz. The ST7580's power amplifier delivers 14 V p-p (4.95 Vrms) — ST sized the part to land on that limit — and the adapter adds a hardware current limit as a backstop.
- **PLC signals sit at 95–148.5 kHz**, roughly 2000–3000× the grid frequency. Every household power supply filters that band out; the signal is invisible to their power circuits. Same principle as HomePlug and smart metering, deployed in millions of homes for two decades.
- **Galvanic isolation is mandatory and load-bearing.** The ST7580 reaches the line only through the coupling transformer, and the HLK-5M05 is an isolated supply. The USB-C cable to the Terminal sits on that isolated secondary — the user handles it while the adapter is in a wall socket, so this barrier is what stands between them and the mains.
- **Two protection layers**: TVS (P6KE250CA) for transients, MOV (S20K275) for sustained overvoltage.

⚠️ **One open compliance item**: no EN 50065-1 conformance claim is justified until a conducted-emission sweep is run on a prototype. The band allocation itself is settled — the A-band (9–95 kHz) is reserved for electricity suppliers, so GRIDNET uses B (95–125 kHz) and C (125–140 kHz), and the hardware commits to that choice through Board 1's coupling network ([`docs/plc-coupling.md`](docs/plc-coupling.md), [`docs/protocol.md`](docs/protocol.md)). What remains is the measurement, which needs hardware that does not exist yet. See [`docs/electrical-safety.md`](docs/electrical-safety.md) REV 0.6, which also corrects an earlier claim in this project that a 24V injection was within EN 50065 limits. It was not.

---

## Use Cases

| Scenario | Description |
|---|---|
| 🏚 Disaster response | Coordinate with neighbors when grid, internet, and cell are all down |
| 🏘 Neighborhood messaging | Hyperlocal communication without internet subscriptions |
| 🛒 Local commerce | Shops write their own order systems in Forth — no cloud, no monthly fee |
| 🎮 Games | Turn-based strategy and text adventures played over the power grid |
| 🔒 No cloud | No accounts, no logs, no servers — nothing leaves the neighbourhood. Note that this is *not* the same as confidentiality: message contents are encrypted between sender and recipient in the simulator, but who writes to whom is visible to everyone on the segment, and the firmware for it has not run on hardware yet. See "Known Gaps" below |
| 👾 Retro / Hacker | Amber display, mechanical keyboard, Forth VM, RISC-V. It boots to READY. |

---

## Project Status

| Component | Status |
|---|---|
| Hardware architecture (dual-board design) | ✅ Complete |
| Communication protocol stack | 🔄 **Under revision — was marked complete, and wasn't.** Three separate design faults were documented. Routing did not scale, and that one is redesigned and running in the simulator ([`docs/routing.md`](docs/routing.md) — twenty silent nodes on a segment went from 13.2% of the channel to 1.9%, and packets now follow the routes instead of being flooded). So is the third: its channel model ranked the Wi-Fi mesh as a fallback for the powerline when the two reach different sets of nodes ([`docs/channels.md`](docs/channels.md)), and paths are now chosen by cost across both. The second was that it had no authentication of any kind; signing, key pinning and replay protection now run there too ([`docs/threat-model.md`](docs/threat-model.md)). Message contents are encrypted there as well. All of this is also written in C, tested on a PC. **Still open:** running it on hardware |
| PLC Adapter power architecture ([`docs/plc-adapter-power.md`](docs/plc-adapter-power.md)) | ✅ Complete — adapter can run off the Terminal's battery during an outage; the 24V inverter and its master-election protocol were removed (never able to run, and outside EN 50065-1) |
| Protection circuit (TVS + MOV) | ✅ Complete — two layers, not three: the relay/optocoupler layer went with the inverter. Parts selected ([`hardware/bom.md`](hardware/bom.md)) and now drawn — `P6KE250CA` and `S20K275` are in Board 1's schematic and placed on its PCB |
| Main Board schematic + PCB layout ([`hardware/pcb/main-board`](hardware/pcb/main-board)) | ✅ Complete — every net was checked against the makers' datasheets: REV 1.0 repaired the power section (the 5V chip had no ground, nearly all supply capacitors were missing), REV 1.1 the SD card, keyboard, debug port and ESP32-C3 start, REV 1.2 the supply of the display (5V). Custom parts datasheet-verified, PCB placed, routed, ground-poured on both layers, DRC clean (0 violations, 0 unconnected). REV 0.7 was a pre-fab design review that caught a refdes-drift bug placing parts in each other's positions (crystal load caps 51mm from the crystal), a boost-converter switching loop spread across 63mm, and every trace at 0.2mm including a 2.4A path. REV 0.8 found the antenna path was fiction — a phantom U.FL duplicating the module's own jack, a trace nothing could drive, and an invented `ANT` symbol pin — and that the "grid of stitching vias" was nine vias in one column, because `BOX2I.Inflate()` mutates in place (now 167, worst-case return path 55mm → 16.8mm) — see that directory's README |
| PLC/Power Board (BOM's Board 1, the PLC Adapter's PCB — see [`hardware/pcb/plc-board`](hardware/pcb/plc-board)) | ✅ REV 0.3 schematic complete, ERC-clean (350 warnings, 0 errors). Power architecture: Terminal USB-C inlet, Schottky ORing, supercapacitor hold-up, 5V→12V boost feeding the ST7580's `VCC`, hardware transmit-current limit. Line coupling now built too — transmit active filter around the ST7580's own PA, receive resonant filter, and the coupling transformer into the mains. Topology from ST's AN4068, values rescaled from its A-band reference design to GRIDNET's 95–140 kHz band ([`docs/plc-coupling.md`](docs/plc-coupling.md)). PCB placement complete (REV 0.5), now a **four-layer** board: L1/L4 signals, In1.Cu GND plane, In2.Cu +5V plane. Four layers because the ST7580's nine +5V pads on a 48-pin 0.5mm-pitch package need a plane, and two two-layer copper layers are already spoken for by ground and the mains barrier — see that directory's README for the four runs that established it. The 7.96mm isolation barrier cuts all four layers and only the AC-DC module and the coupling transformer cross it; verified geometrically on every pad, track, via and filled zone. **Routed (REV 0.7)**: DRC 0 errors, 0 unconnected, isolation barrier clean on copper. REV 0.6's "one connection short" turned out to be the first gap the repair loop could not close, not the last — the boards behind it had up to nine, all on the ST7580's 0.5mm-pitch QFN. Closing them took a fanout that stopped walling in the signal pins, two parts moved off the QFN's pin field, a 0.15mm escape rule around that one package only (the rest of the board stays 0.2mm), and a repair router that routes through other copper and lifts only what it crosses. The ST7580's grounding was then checked against its datasheet: its VCC capacitor now returns to VSS (Figure 8) rather than through the VSS–GND ferrite, and its exposed pad's thermal vias land on a VSSA island under it. DRC 0 warnings. Still wants a human look at the analog copper around the ST7580 before fab. |
| Case design (CAD) | 📋 Planned — only target external dimensions exist (see Hardware Overview); no CAD model |
| Software architecture (Zephyr + Forth VM) | ⚠️ Complete on paper, with one known conflict — [`docs/threat-model.md`](docs/threat-model.md) found that Ed25519's 1–2KB working set does not fit the `ROUTER` task's 2048B stack, which is why the crypto moves to the ESP32-C3 and the node's identity ends up belonging to that module |
| Electrical safety analysis | ✅ Complete |
| Protocol & Forth VM reference prototypes ([`tools/`](tools/), Python, pre-hardware validation) | ✅ Complete — 283 tests pass. `protocol-sim` implements the redesigned routing, channel selection, authentication, encryption and pairing |
| **PCB fabrication / Hardware prototype** | 🔄 Next step — Main Board has been through two design-review passes and is DRC-clean. RF layout is no longer on its list: there is no RF net on the board (the antenna is a cable assembly from the module's own jack). The stackup is no longer an open decision — it is now `STACKUP` in `build_pcb.py` (1.6mm FR-4, two layers, 1oz copper) and written into the board's own design rules, which turned up that KiCad's manufacturing minimums had been left at zero all along: every "0 violations" this project reported before that had been measured against no process limit at all. The board passes the real rules unchanged. What is left before fab is a return-path review of the SPI/I2C buses and a human eye on the autorouted copper (see [`hardware/pcb/main-board`](hardware/pcb/main-board) "What's not done yet"). Board 1 is placed, four-layer and routed (REV 0.7, DRC-clean). Before it is fabricated it needs a human review of the autorouted analog copper, a part for the ST7580's VSS–GND ferrite (FB1, ≥1.5A), and the mains creepage figure confirmed against the standard; before any EN 50065-1 claim it needs a conducted-emission sweep |
| Embedded firmware (Zephyr, on real hardware) | 🔄 Begun with what needs no hardware: the packet format, routing, forwarding, signing, encryption, power-cut-safe storage, the inbox, pairing and the link between the two processors in C ([`firmware/`](firmware/)), held to the simulator. Drivers and board support wait for the PCB prototype |
| **Link-budget survey** (rides along with the prototype) | 📋 Blocking four documented decisions — cross-phase attenuation, how much of a real segment hears itself, mesh reach through actual walls, and ESP-NOW throughput for small frames. Every routing and channel figure in this project is arithmetic from datasheet-class assumptions, not evidence. This is now the cheapest thing that would tell us whether the design is right |
| Field testing | 📋 Planned |

---

## Known Gaps

Things this design does not currently do. They are listed here rather than
left for a reader to discover, because two of them affect whether the
network can be trusted in the situation it exists for.

**Authentication has never run on hardware,** only in the simulator and, in C, on a PC. Every node has an Ed25519
key, pinned to its address the first time it is heard; routing and
emergency broadcasts are always signed, messages and code prove their sender by
the way they are encrypted, and replays are refused.
[`docs/threat-model.md`](docs/threat-model.md) has the reasoning and
[`tools/protocol-sim`](tools/protocol-sim/) runs it against an attacker on the
wire. What it does not cover:

- **A signature proves who said it, not that it is true.** A node can sign a
  route that does not exist, absorb the traffic, and only be identified for it.
- **First contact is trusted.** Whoever is heard first under an address owns
  it on that device, until two people compare fingerprints.
- **Strangers are limited, the patient are not.** All unknown keys together
  share one small allowance of other nodes' airtime, but a key that has been
  around for a day gets its own. On a new network everyone is a stranger.
- **Device theft, traffic analysis and jamming** are out of scope.

**Routing rests on an unmeasured assumption.** Routing advertisements used to
take 13.2% of a 2.4 kbps channel with twenty nodes on one segment, and up to
30.7% with full tables. [`docs/routing.md`](docs/routing.md) redesigned them
around a property the original missed — a PLC segment is a broadcast domain,
so one-hop neighbours can be learned passively at zero airtime cost — and the
simulator now measures 1.9%. How much of a real segment actually hears itself
has never been measured. Where it does not, messages find a relay
and broadcasts are repeated, at a cost in airtime the simulator can only
estimate.

**Duplicate addresses are detected but not resolved.** Addresses are
self-assigned with no registry. Two nodes that pick the same one both find out,
and so do their neighbours, but one of the owners has to choose another.

**Encryption hides the text and nothing else**, and exists only in the
simulator. Messages can be read by their recipient alone, but everyone on the
segment sees who writes to whom, when and how much. Emergency broadcasts are in
the clear. Keys are permanent, so someone who recorded the wire and later gets
hold of a device can read its old messages. Distant nodes learn each other's
keys through relays, and a dishonest one can sit in between until fingerprints
are compared in person.

---

## Repository Structure

```
gridnet/
├── README.md
├── LICENSE                    (CERN-OHL-W-2.0)
├── CONTRIBUTING.md
├── hardware/
│   ├── pcb/
│   │   ├── main-board/         (Board 2 — KiCad schematic + routed, ground-poured PCB, see its README)
│   │   └── plc-board/          (Board 1 — KiCad schematic + routed PCB, see its README)
│   └── bom.md                 (bill of materials)
├── docs/
│   ├── protocol.md            (full protocol stack)
│   ├── firmware-arch.md       (Zephyr + Forth VM)
│   ├── threat-model.md        (adversary scope, attacks, auth decisions)
│   ├── routing.md             (why ROUTE didn't scale, and the redesign)
│   ├── channels.md            (PLC vs mesh: what each actually reaches)
│   ├── pairing.md             (how a Terminal and its Adapter get to know each other)
│   ├── console.md             (what the two processors of a Terminal say to each other)
│   ├── screens.md             (what the user sees, with pictures)
│   ├── keyboard.md            (layout, and what its controller reports)
│   ├── electrical-safety.md   (CENELEC compliance)
│   ├── plc-adapter-power.md   (adapter power architecture + EN 50065 analysis)
│   └── plc-coupling.md        (line coupling network: AN4068 retuned for B+C)
├── firmware/
│   ├── README.md              (status and planned structure)
│   ├── src/protocol/          (packet format in portable C)
│   ├── src/router/            (routing tables in portable C)
│   ├── src/node/              (forwarding, retries, store-and-forward in portable C)
│   ├── src/auth/              (signing, encryption, known keys, replay protection in portable C)
│   ├── src/inbox/             (received messages, until the Terminal fetches them, in portable C)
│   ├── src/pairing/           (Terminal and Adapter get to know each other, in portable C)
│   ├── src/console/           (between the two processors of a Terminal, both sides in portable C)
│   ├── src/storage/           (all of that in flash, safe from power cuts, in portable C)
│   ├── lib/monocypher/        (the cryptography, by others)
│   └── tests/                 (host tests against the simulator)
├── tools/
│   ├── protocol-sim/          (Python reference implementation of docs/protocol.md)
│   └── forth-vm/              (Python prototype of the sandboxed Forth VM)
└── media/
    ├── logo-cyan.svg
    └── logo-silver.svg
```

Note: `hardware/case/` and `hardware/schematics/` (now just a pointer to
`hardware/pcb/`) aren't in the tree above because there's nothing under
either yet worth listing — see the Project Status table above.

---

## Looking For

- Hardware engineer with embedded systems / PCB experience
- Anyone with real-world ST7580 / PLC field experience
- Zephyr RTOS developers (RISC-V BSP, driver development)
- Forth enthusiasts — help design the VM standard library
- Beta testers willing to run a node in their building

Open an Issue or email directly if you're interested in collaborating.

---

## Inspiration

**Minitel** — France's pre-web national terminal network. A whole country connected, locally, before the internet existed.

**FidoNet** — A global decentralized BBS network built by hobbyists. Store-and-forward over phone lines. No servers. No company.

**ThinkPad** — A design philosophy: every detail intentional, built to last, keyboard first.

---

## License

Hardware designs and documentation: [CERN Open Hardware Licence v2 — Weakly Reciprocal (CERN-OHL-W-2.0)](https://ohwr.org/cern_ohl_w_v2.txt)

Firmware: GPL-3.0, except [`firmware/lib/monocypher`](firmware/lib/monocypher/) (2-clause BSD or CC0)

© 2026 Yasar — Open Hardware Project
