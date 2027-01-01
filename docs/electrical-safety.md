GRIDNET — Electrical Safety and Regulatory Analysis
REV 1.1

Overview
--------

GRIDNET couples a low-voltage signal onto household mains wiring in the
CENELEC signalling band, through a transformer, to carry data between
adapters. This document covers what that means for connected equipment,
for people, and for regulatory compliance.

**REV 1.1 closes three open faults** on the Adapter's board (its REV 1.2): a second bleeder, and parts that hold the voltages when a
regulator fails. See "When a part fails".

**REV 1.0 closes the case.** The Adapter's USB-C connector is gone and nothing that conducts leaves the case except the pins of
the plug. The varistor has a thermal cutoff inside. Both answer faults that would have been dangerous; see "When a part fails".
It is on paper only: the [case](../hardware/case/adapter/) is drawn, but no board and no case has been made.

**REV 0.9 is a correction of the protection circuit.** Up to then the Adapter's board had a TVS diode P6KE250CA
straight across the mains and no fuse. That diode conducts above some 250 V, and the peak of 230 V is 325 V:
it would have burned at the first plugging in, with nothing to stop it. No board was made. See "Protection circuit".

**REV 0.7 corrects the signal limit:** the one given so far is for the A-band, which
GRIDNET does not use. See "EN 50065-1 signal levels".

**REV 0.6 is a correction.** Every earlier revision of this document was
written around a 24V AC "inverter mode" in which one adapter energised the
wire during a grid outage. That feature has been removed — see
docs/plc-adapter-power.md for the full reasoning. Two things were wrong
with it:

1. **It could never have run.** The PLC Adapter's only supply was the
   HLK-5M05, which needs 90–264V AC. When the grid fails the adapter loses
   power, so it could not have driven an inverter, and the 24V it was
   meant to inject could not have powered a neighbouring adapter either.
2. **It was not compliant.** This document previously stated that
   "GRIDNET's 24V AC, 100mA injection is within these limits", citing
   EN 50065-1. That was false by a factor of 5 to 24 — see "Regulatory
   compliance" below.

What replaces it: during an outage the adapter is off and the Terminals mesh
by radio. With mains, the signal is driven by the
ST7580's own integrated power amplifier at a level that the firmware keeps below the limit of the standard.

Regulatory compliance
---------------------

### EN 50065-1 signal levels

EN 50065-1 governs signalling on low-voltage electrical installations
between 3 kHz and 148.5 kHz. For narrow-band signals in the A-band, the
output level **shall not exceed 134 dB(µV) at 9 kHz, decreasing linearly
with the logarithm of frequency to 120 dB(µV) at 95 kHz** — that is
5 Vrms falling to 1 Vrms.

**That is not the limit for GRIDNET, which does not use the A-band.** Earlier
revisions of this document applied it anyway. For 95–148.5 kHz the standard
has two classes of equipment, 122 for general use and 134 for industry.
Class 122 would mean 122 dB(µV), or **1.26 Vrms**. We have this from summaries, not from the
text of the standard, and it has to be checked there.

GRIDNET's transmitter is the ST7580's integrated power amplifier. At full
level it delivers 14 V p-p (datasheet DocID022644 Rev 2), which is 4.95 Vrms:
**about 12 dB too much for class 122.** So it must not run at full level. The
chip can be turned down by up to 31 dB with its `TX_GAIN` parameter, so
this is the firmware's job, and no part has to change.

**The driver ([`firmware/src/plc`](../firmware/src/plc/plc.h)) sends with `TX_GAIN` 18**, and has no
function that takes another. What that should put on the mains, calculated
from ST's application note AN4068 and the values of our coupling network:

| | Between line and neutral |
|---|---|
| Typical | 117.6 dB(µV), 0.76 Vrms |
| With every tolerance at its worst | 119.7 dB(µV), 0.97 Vrms |
| The limit, if it is what we think | 122 dB(µV), 1.26 Vrms |

By ST's AN1714, the measuring network of the standard shows 6 dB less than there is between
line and neutral, so what is measured there should be 111.6 to 113.7. Some sources give
the limit as 116 instead of 122, and that would be met as well. The gain goes with every
packet, the modem says with which one it has sent, and it is reset if that was higher.

**None of this is measured, and it is no claim of conformance.** The first
prototype needs its level checked before it stays on the mains: [`bring-up.md`](bring-up.md), first without any mains.

The hardware current limit described in
hardware/pcb/plc-board/README.md protects the chip and does not hold the
voltage below the limit. The reach of the powerline has to be estimated for
the lower level.

A 24V injection would have been 5 to 24 times over this limit depending
on frequency. It is not in the design any more.

### Band allocation

| Band | Frequency | Permitted users |
|---|---|---|
| A | 9–95 kHz | **Electricity suppliers only** |
| B | 95–125 kHz | General use, no access protocol required |
| C | 125–140 kHz | General use, CSMA access protocol required |
| D | 140–148.5 kHz | General use, alarm and security systems |

**GRIDNET is not an electricity supplier and cannot use the A-band.**
Earlier revisions of this document listed the A-band's users as "Energy
companies, smart meters, GRIDNET", which was wrong. General-purpose
equipment is confined to 95–148.5 kHz.

**GRIDNET uses B alone, at 110 kHz** (REV 0.8). Earlier revisions wanted C as well,
with listening before sending as its access protocol. That is not enough: as far as we know,
who uses C has to send a signal at 132.5 kHz along with the data, and to listen for that of others, and the ST7580 does
neither. Board 1's line coupling passes 95 to 140 kHz
([`plc-coupling.md`](plc-coupling.md)), so nothing has to change there. What remains open is the measurement: no
EN 50065-1 conformance claim is justified before a conducted-emission
sweep on a prototype, and harmonic suppression is tighter in B than it
would have been in the A-band.

### Other regions

Outside Europe, regulations differ — FCC Part 15 in the US allocates
different bands and limits. Check local EMC regulations before deploying.

Why the signal is safe for household equipment
-----------------------------------------------

PLC signalling operates at 95–148.5 kHz, between 1900 and 3000 times the
50 Hz grid frequency. Consumer electronics power supplies, transformers
and filter capacitors are designed for 50 Hz and naturally attenuate
signals at these frequencies. The signal is effectively invisible to
their power circuits.

This is the same principle used by HomePlug, G.hn and smart-metering
systems deployed in millions of homes for over two decades. GRIDNET's
signal level is comparable to theirs, which is the point of staying inside
EN 50065-1 rather than above it.

| Technology | Frequency | Signal level | In use since |
|---|---|---|---|
| HomePlug AV | 1.8–30 MHz | ~1V | 2005 (HomePlug 1.0 from 2001) |
| G.hn | 2–100 MHz | ~1V | 2009 |
| Smart meter (DLMS) | 9–95 kHz | ~1V | 1990s |
| GRIDNET | 95–140 kHz | ≤1.26 Vrms planned (class 122, to be confirmed) | — |

What protects people
-------------------

**The closed case of insulating material.** Nothing that conducts leaves it except the pins of the plug: no connector, no
cable to the Terminal, no screw that reaches the room inside, no lead of a light. The Terminal reaches the Adapter by Wi-Fi only.

Treat everything inside as live, on both sides of the board. Behind the case there is a second line, which keeps the
electronics alive and is not counted on for people:

- The **ST7580** reaches the mains only through the coupling transformer `T1`. It is sold with "functional insulation", which is not meant to protect people.
- The **HLK-5M05** is an isolated AC-DC module.
- **7.96 mm** without copper between the two sides, on all four layers.

What the case has to be ([the drawing](../hardware/case/adapter/) follows this):

- Insulating and flame retardant (UL 94 V-0), and closed so that it takes a tool to open.
- **No openings**, also not for the three lights: they shine through a thin or clear part of the wall.
- Room for the heat: up to some 6 W while sending without a pause, 1.3 W at rest ([why](plc-adapter-power.md#energy-budget)). The varistor is rated for 85 °C around it. To be measured.
- `J2` and `J4` are inside, for the bench. **Never use them while the plug is in a wall socket.**

Up to REV 0.9 a USB-C cable led from the isolated side to the Terminal, and people would have touched it while the Adapter was in the wall
socket. Earlier still, this document said that the design follows IEC 60950/62368. Nobody has checked that against the text of the
standards, so the claim is withdrawn.

Anyone reviewing this project for safety should start here.

Protection circuit
------------------

In the order in which the mains meets it (`hardware/pcb/plc-board`):

| Part | Where | What it does |
|---|---|---|
| **Fuse** `F1`, T1AH 250 V | First, before everything else | Slow, 1 A, ceramic: it can break 1500 A. A glass fuse of this size breaks 35 A and does not belong in a wall socket. In a holder with a cover |
| **Varistor** `RV1`, TMOV20RP275E | Across the mains, behind the fuse | Takes surges. When it overheats, a cutoff inside opens it for good; if it becomes a short circuit, the fuse goes |
| **Bleeders** `R22` and `R9`, 1 MΩ, 1600 V each | Across the mains | Empty `C17` and `C36` when the plug is pulled, because its pins can be touched: below 60 V within 0.25 s, and within 0.5 s if one of the two is broken |
| **X1 capacitor** `C17`, 150 nF, [Vishay F339X1 480VAC](https://www.vishay.com/docs/28186/f339x1480vac.pdf) | In series with the transformer | Keeps the 230 V away from the transformer. Its maker names "in series with the mains" as what it is for; most X1 and X2 capacitors are not |
| **TVS** `D1`, P6KE15CA | Behind `C17`, across the transformer | Takes what a surge pushes through `C17`. There are only some volts of signal here |
| **Choke** `L4`, 2 × 100 mH, and **X2 capacitor** `C36`, 100 nF | Between the mains and the HLK-5M05 | Keep the noise of the supply off the mains, and the supply from swallowing the signal |
| `D9`, `D10`, `D11` | On the isolated side | Keep what still gets through within what the ST7580 stands |

The fuse, the varistor and the filter are what the data sheet of the HLK-5M05 asks for, the coupling and its clamps what ST's application note AN4068
does. The filter was missing up to REV 1.3, though this page said otherwise, and `C17` was a type its maker forbids in this place. **Nothing shows when `RV1` has cut itself off:**
the Adapter goes on working, without protection from surges.

### Distances on the board

Copper to copper, measured on all four layers of REV 1.4. The figures asked for come from a reviewer of the published schematic (IEC 60664-1,
pollution degree 2, material group IIIb, overvoltage category II). We have not read the standard.

| | On the board | Asked for |
|---|---|---|
| Line to neutral, before the fuse | 5.08 mm | 2.5 mm |
| Line before the fuse to line behind it | 2.92 mm | 2.5 mm |
| Line to neutral, behind the fuse | 2.60 mm | 2 mm |
| Behind `C17` to neutral, where only `D1`'s 15 V can be | 2.50 mm | 2 mm |
| Mains side to low voltage | 7.96 mm | 5 mm, reinforced |

### When a part fails

One fault at a time, by thought and calculation only; nothing has been tested, and no qualified person has checked it.

| Fault | What happens | State |
|---|---|---|
| **`T1` breaks down between its windings** | Its pin 7 is tied straight to `AC_N`. With the plug turned round, that is the live wire. It then reaches `ST_VSSA`, GND and everything on the low-voltage side | **Stays inside the case** since REV 1.1. Up to REV 1.0 it reached the shell of a USB-C connector. Rests on the case |
| **`RV1` wears out, or the neutral of the house breaks** | It conducts some tenths of an ampere for a long time. At 0.5 A and 275 V that is 137 W, and a 1 A fuse carries it for ever. A plain varistor can burn | The [TMOV20RP275E](https://datasheet.lcsc.com/datasheet/pdf/0ce147474912915d8267dfaf71a9c9f0.pdf) opens by itself; UL 1449 tests it for this. Its maker warns that some units heat up, arc and vent before that, and that the device around them has to contain it: **the case has to be flame retardant (UL 94 V-0)** |
| The HLK-5M05 breaks down between its sides | As with `T1` | Stays inside the case |
| `C17` becomes a short circuit | `D1` conducts the mains, the fuse goes | `D1` has to fail as a short. To be confirmed |
| `D1` becomes a short circuit | `C17` limits the current to 11 mA. No signal | Harmless |
| `R22` or `R9` breaks | The other one empties `C17` and `C36` alone, in 0.5 s | Closed in REV 1.2 |
| `C36` or the choke becomes a short circuit | The fuse goes, or the noise comes back | Harmless |
| `R12` breaks, or `R13` becomes a short circuit | `U5` drives the 12.6 V supply up; calculated, it would pass 45 V. `D12` and `Q1` switch `U5` off between 14.3 and 16.3 V, again and again. `U4` works up to 18 V, `C9` and `C10` stand 25 V | Closed in REV 1.2 |
| `Q1` or `D12` fails | As a short circuit: `U5` stays off, no signal. Open: nothing happens until `R12` or `R13` fails too | Harmless alone. **Nothing shows it**; [`bring-up.md`](bring-up.md) tests it once |
| The HLK-5M05 gives more than 5 V | `U6` takes the current that comes through `R11` and holds `C7` at 5.26 V, at most 5.38 V; it stands 5.4 V. From 6.4 V on `D13` conducts too, heats up and becomes a short circuit, and the HLK-5M05 limits its own current | Closed in REV 1.2, if `D13` fails as a short. To be confirmed |
| `U6`, `R38` or `R39` fails | `C7` is not charged, or only to 2.5 V: the Adapter cannot say that the mains has gone. Or its protection is missing until the supply fails too | Harmless alone |

**The board must not be connected to the mains before the case exists and a qualified person has looked at both.**

**Not a layer of safety for people.** All this protects the parts and prevents fire. What protects people is the case described above.

**Layer 3 has been removed.** Earlier revisions specified a relay
(HK19F), an optocoupler (PC817) and a voltage-sensing circuit whose sole
function was isolating the inverter from the line and re-synchronising at
a zero crossing when the grid returned. With no inverter there is nothing
for them to isolate or re-synchronise, so they are gone from the design
rather than left as unexplained parts.

What happens during a grid outage
----------------------------------

The adapters are off, and nothing is on the wire: no voltage and no signal.
The Terminals carry on by radio from their batteries. When the mains is
back, the adapters start by themselves.

This also removes the inverter master protocol entirely, which existed
only to ensure exactly one device injected energy at a time. See
docs/plc-adapter-power.md.

Frequently asked questions
---------------------------

**Will GRIDNET damage my neighbour's television / refrigerator /
computer?**
We do not expect it. The signal is meant to stay inside EN 50065-1's limits at
95–148.5 kHz, where smart meters work as well, and household power supplies filter
such frequencies. But nothing has been measured yet, and we know the limits only from summaries.

**Will GRIDNET interfere with my neighbour's HomePlug adapter?**
HomePlug AV operates at 1.8–30 MHz, far above GRIDNET's band, so direct
interference is unlikely. Other CENELEC-band devices in the same
95–148.5 kHz range could conflict; GRIDNET uses CSMA/CA
(listen-before-transmit) to minimise this.

**Is it legal to put signals on the power line?**
As far as we know, in Europe yes, within EN 50065-1's limits and in the bands available to
general-purpose equipment (95–148.5 kHz). It is *not* legal for a project
like this to operate in the A-band. Elsewhere, check local EMC regulations.

**What happens when the power goes out?**
The adapter goes off. The Terminals carry on from their batteries and pass
messages on by radio, without anybody doing anything. The power line carries
again when the mains is back.

Last updated: 2026 — REV 1.1
See also: docs/plc-adapter-power.md — the power architecture and the
analysis behind this revision
