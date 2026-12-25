GRIDNET — Electrical Safety and Regulatory Analysis
REV 0.9

Overview
--------

GRIDNET couples a low-voltage signal onto household mains wiring in the
CENELEC signalling band, through a transformer, to carry data between
adapters. This document covers what that means for connected equipment,
for people, and for regulatory compliance.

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

What replaces it: the adapter is powered from the Terminal's battery over
a detachable cable during an outage, and the signal is driven by the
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

Galvanic isolation
------------------

This is mandatory and non-negotiable in the design, and REV 0.6 gives it
one more job than it had before.

There is no direct electrical connection between the mains and any
low-voltage circuit:

- The **ST7580's line interface** reaches the mains only through the
  coupling transformer.
- The **HLK-5M05** is an isolated AC-DC module; its output ground is the
  adapter's logic ground and is galvanically separate from L and N.
- The **USB-C cable to the Terminal** sits on that isolated secondary.
  This is new in REV 0.6 and it matters: the user physically handles this
  cable while the adapter is plugged into a wall socket. Two barriers
  stand between them and the mains: the one inside the HLK-5M05 and the
  one inside the coupling transformer `T1`.

Consequences:

- As long as both barriers hold, the user cannot receive a mains shock through the Terminal or its cable.
- **If one of them fails, they can.** `T1` is sold with "functional insulation", which is not meant to protect people.
- Earlier revisions said here that the design follows IEC 60950/62368. Nobody has checked that against the text of the standards, so the claim is withdrawn.

Anyone reviewing this project for safety should start here: the isolation
barrier is the single load-bearing safety property, and the adapter-to-
Terminal cable is the newest thing depending on it.

Protection circuit
------------------

In the order in which the mains meets it (`hardware/pcb/plc-board`):

| Part | Where | What it does |
|---|---|---|
| **Fuse** `F1`, T1AH 250 V | First, before everything else | Slow, 1 A, ceramic: it can break 1500 A. A glass fuse of this size breaks 35 A and does not belong in a wall socket. In a holder with a cover |
| **Varistor** `RV1`, S20K275 | Across the mains, behind the fuse | Takes surges. A varistor at its end becomes a short circuit; then the fuse goes |
| **Bleeder** `R22`, 1 MΩ, 1600 V | Across the mains | Empties `C17` when the plug is pulled: below 60 V within 0.3 s, because its pins can be touched |
| **X1 capacitor** `C17`, 150 nF | In series with the transformer | Keeps the 230 V away from the transformer |
| **TVS** `D1`, P6KE15CA | Behind `C17`, across the transformer | Takes what a surge pushes through `C17`. There are only some volts of signal here |
| `D9`, `D10`, `D11` | On the isolated side | Keep what still gets through within what the ST7580 stands |

This is what the data sheet of the HLK-5M05 and ST's application note AN4068 ask for. There is no thermal fuse at the varistor;
a product would want one.

### When a part fails

One fault at a time, by thought and calculation only; nothing has been tested, and no qualified person has checked it.

| Fault | What happens | State |
|---|---|---|
| **`T1` breaks down between its windings** | Its pin 7 is tied straight to `AC_N`. With the plug turned round, that is the live wire. It then reaches `ST_VSSA`, GND and the shell of the USB-C connector. Nothing limits the current, and the fuse protects nobody from a shock | **Open, dangerous.** Remove the USB-C connector and close the case, or take a transformer with reinforced insulation |
| **`RV1` wears out, or the neutral of the house breaks** | It conducts some tenths of an ampere for a long time. At 0.5 A and 275 V that is 137 W, and a 1 A fuse carries it for ever. It can burn | **Open, dangerous.** Needs a thermal fuse touching it, or a varistor with one inside |
| The HLK-5M05 breaks down between its sides | As with `T1` | Open. Rests on the maker's word |
| `C17` becomes a short circuit | `D1` conducts the mains, the fuse goes | `D1` has to fail as a short. To be confirmed |
| `D1` becomes a short circuit | `C17` limits the current to 11 mA. No signal | Harmless |
| `R22` breaks | The pins of the plug may stay charged after it is pulled | Open. Two resistors, or a measurement with the supply connected |
| `R12` breaks, or `R13` becomes a short circuit | The 12.6 V supply rises until a part gives way: `U4`, `C10` | Open. Up to 5 W of heat in the case |
| The HLK-5M05 gives more than 5 V | The supercapacitor `C7` (5.4 V) is overcharged and can vent | Open |

**The board must not be connected to the mains before the two dangerous ones are solved and a qualified person has looked at it.**

**Not a layer of safety for people.** All this protects the parts and prevents fire. What protects people is the barrier described above.

**Layer 3 has been removed.** Earlier revisions specified a relay
(HK19F), an optocoupler (PC817) and a voltage-sensing circuit whose sole
function was isolating the inverter from the line and re-synchronising at
a zero crossing when the grid returned. With no inverter there is nothing
for them to isolate or re-synchronise, so they are gone from the design
rather than left as unexplained parts.

What happens during a grid outage
----------------------------------

There is no voltage injection and therefore no arbitration between
adapters. Each adapter is powered by its own Terminal over the USB-C
cable, and all of them transmit and receive normally using CSMA/CA at the
data layer, exactly as they do when the grid is up. The wire remains a
conductor whether or not it is energised.

This also removes the inverter master protocol entirely, which existed
only to ensure exactly one device injected energy at a time. See
docs/plc-adapter-power.md.

Frequently asked questions
---------------------------

**Will GRIDNET damage my neighbour's television / refrigerator /
computer?**
No. The signal sits inside EN 50065-1's limits at 95–148.5 kHz and is
filtered out by every household appliance's power supply.

**Will GRIDNET interfere with my neighbour's HomePlug adapter?**
HomePlug AV operates at 1.8–30 MHz, far above GRIDNET's band, so direct
interference is unlikely. Other CENELEC-band devices in the same
95–148.5 kHz range could conflict; GRIDNET uses CSMA/CA
(listen-before-transmit) to minimise this.

**Is it legal to put signals on the power line?**
In Europe, yes, within EN 50065-1's limits and in the bands available to
general-purpose equipment (95–148.5 kHz). It is *not* legal for a project
like this to operate in the A-band, and docs/protocol.md still needs
updating on that point. Elsewhere, check local EMC regulations.

**What happens when the power goes out?**
The adapter loses mains power and runs from the Terminal's battery over
the USB-C cable, which the user connects. A supercapacitor in the adapter
keeps it alive long enough to tell the Terminal that mains has gone so the
Terminal can prompt for the cable. Networking continues normally on
battery power; nothing is injected onto the wire.

Last updated: 2026 — REV 0.9
See also: docs/plc-adapter-power.md — the power architecture and the
analysis behind this revision
