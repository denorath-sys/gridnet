GRIDNET — PLC Adapter Power Architecture
REV 0.3

**REV 0.2 withdraws the cable from the Terminal.** The Adapter has no connector any more and is off while the mains is. See
"The cable is withdrawn" below; what stands before it is how the decision came about.

Why this document exists
------------------------

Two questions were blocking the PLC Adapter's PCB: where the ST7580's 8–18V
`VCC` rail comes from, and how the IRF540N inverter is driven and configured.
Trying to answer them surfaced a third question that makes the first two much
easier — what the adapter runs on when the grid is down — and a fourth that
changes what the adapter should do at all: whether the 24V injection the
design is built around is legal.

This document records what was found, what was decided, and the numbers the
decisions rest on. Everything quoted from the ST7580 datasheet is from
STMicroelectronics DocID022644 Rev 2, read directly.

Finding 1 — the adapter had no power source during an outage
------------------------------------------------------------

The PLC Adapter's only supply was the HLK-5M05, which needs 90–264V AC. When
the grid fails the adapter loses its supply and stops. A stopped adapter
cannot run an inverter, so the entire inverter mode could never have been
entered.

Nothing in the design solved this. `hardware/bom.md` gives Board 1 no battery
and no supercapacitor; every battery line item in that file belongs to the
Terminal. And the 24V the master was supposed to inject could not have
powered any other adapter either, because 24V is far below the HLK-5M05's
input range — despite the inverter-master protocol document stating that a
slave "listens on the wire powered by the master's 24V injection". That
document, `docs/inverter-master.md`, has since been removed; it is in git
history.

The firmware protocol had already been written as though a battery existed:
`MASTER_ALIVE` carries a `battery_pct` field documented as "Master's battery
level", and `MASTER_RESIGN` defines reason `0x01 = low battery`. The protocol
was describing hardware the BOM never contained.

**Decision: the adapter is powered from the Terminal's battery** over a
detachable USB-C cable, with a supercapacitor in the adapter covering the gap
between the grid failing and the user connecting that cable. *(Withdrawn, see the next section.)*

Why from the Terminal rather than giving the adapter its own cell:

- The protocol already models one battery per node. `MASTER_ALIVE` has a
  single `battery_pct` field; a second cell in the adapter would have meant
  two batteries per node and no defined answer for which one to report.
- It avoids a lithium cell sealed inside a wall-plug enclosure under permanent
  float charge, which is a real fire-safety concern and would have pushed the
  chemistry choice towards LiFePO4 for that reason alone.
- The Terminal already carries 24.8Wh. Adding a second energy store to the
  system to cover the same outage is duplication.

What it costs, stated plainly:

- The README's "no cables needed inside the home" holds only in normal
  operation. During an outage the user must connect the cable.
- Channel switching is therefore no longer automatic in the outage case. Any
  claim of a "< 20ms" transition into outage mode is wrong — the transition
  takes as long as the user takes.
- If the Terminal is switched off, discharged, or not at home, its adapter is
  dead for the duration. An adapter with its own cell would not have been.

The cable is withdrawn (December 2026)
--------------------------------------

The cable's shell was joined to the Adapter's ground, and between that ground and the mains stand two parts. One
of them, the coupling transformer `T1`, is sold with "functional insulation", which is not meant to protect people.
Had it failed, the cable would have carried 230 V to a hand. Reviewers of the published schematic said the same:
keep the mains side to itself and talk by radio.

**Decision: nothing that conducts leaves the Adapter's case, except the pins of its plug.** The Terminal reaches it by
Wi-Fi, as before.

- **Lost:** the power line in a power cut. The Terminals mesh by radio without the Adapters, so only places out of reach of any radio are cut off, until the mains is back.
- **Gained:** the closed case protects people, whatever fails inside. The Terminal does not have to become a power source, which it was never able to be.
- **`J4` is now a two-pin header** on the board, for tests on 5 V with the case open and no mains.
- **Considered instead:** a transformer with reinforced insulation, tuned anew. That would leave the user's safety to one part and one board layout.

Finding 2 — the 24V injection is outside EN 50065-1
----------------------------------------------------

`docs/electrical-safety.md` claims "GRIDNET's 24V AC, 100mA injection is
within these limits", citing EN 50065-1. It is not.

EN 50065-1 limits the A-band (9–95 kHz) output to **134 dB(µV) at 9 kHz,
falling linearly with log frequency to 120 dB(µV) at 95 kHz** — that is 5 Vrms
down to 1 Vrms. A 24V injection is between 5 and 24 times the permitted level
depending on frequency.

Two further problems with the same paragraph:

- The A-band is allocated to **electricity suppliers**. General-purpose
  equipment is confined to 95–148.5 kHz. The document's own table lists the
  A-band users as "Energy companies, smart meters, GRIDNET" — GRIDNET is not
  an electricity supplier.
- The document lists the inverter's output frequency as "9–148 kHz (PLC
  band)", conflating a power waveform with a signalling band. These are
  different things and the design needs to say which one it meant.

The ST7580's own integrated power amplifier delivers **14 V p-p**, which is
4.95 Vrms — ST sized the part to land precisely on the A-band limit. The chip
already produces the strongest signal the standard permits.

> **Correction, December 2026:** that holds for the A-band only, which GRIDNET does not
> use. In 95–148.5 kHz the limit for general equipment appears to be 1.26 Vrms, so the
> amplifier has to be turned down. See [`electrical-safety.md`](electrical-safety.md). The decision below does not change.

**Decision: the 24V injection and the inverter are removed.** Its two
justifications were powering other adapters, which Finding 1 solves a
different way, and signal reach, which the ST7580's PA already provides at the
maximum legal level once `VCC` is actually supplied. What remains is not an
inverter but a properly-fed line driver.

This deletes the IRF540N pair, their gate driver, the HK19F relay, the PC817,
the voltage-sense circuit and the whole of protection Layer 3, whose only
function was isolating the inverter from the line.

It also removes the need for the inverter master protocol. That protocol
exists to stop two devices injecting energy simultaneously; with no injection
there is no energy conflict to arbitrate, and CSMA/CA at the data layer
already handles simultaneous *transmission*. See "Consequences" below.

Power architecture
------------------

The mains supply and the capacitor feed one 5V rail through Schottky diodes. `J4` does so on the bench:

```
  mains ──► HLK-5M05 ──┐
                       ├──►┤◄── 5V rail ──┬──► AMS1117-3.3 ──► +3V3 (ESP32-C3, ST7580 VDDIO)
  bench 5 V ─► J4 ─────┘                  │
                                          └──► boost ──► +12V ──► ST7580 VCC
                                     100Ω ─┴─ supercap (hold-up)
```

- **Schottky ORing** rather than an ideal-diode controller, consistent with
  this BOM's price point. Costs ~0.3V, leaving ~4.7V, which is above the
  boost's input minimum and leaves the AMS1117 enough headroom at the ~100mA
  it supplies.
- **The supercapacitor charges through a series resistor** (100Ω, so at
  most 50mA; 10Ω would have had to take 2W in a part for a quarter) and discharges into the rail through its own Schottky, so
  the resistor does not sit in the discharge path.
- **`J4` is for the bench only.** `D6` keeps the board alive if plus and minus are swapped there.
- **If a regulator fails**, `D13` holds the HLK-5M05's output, `U6` keeps the supercapacitor below its 5.4 V, and `D12` with `Q1` switches
  the boost off above some 15 V. In normal use they do nothing. See [`electrical-safety.md`](electrical-safety.md#when-a-part-fails).

### ST7580 VCC rail

| Parameter | Datasheet value |
|---|---|
| `VCC` operating range | 8 / 13 / 18 V (min/typ/max) |
| `VCC` undervoltage lockout | 6.1–7.5 V |
| `I(VCC)` receive | 0.35 mA typ, 0.5 mA max |
| `I(VCC)` transmit, no load | 22 mA typ, 30 mA max |
| `I(VCC)` transmit, full drive | ~550 mA at `I(PA_OUT)` = 1.1 A (Figure 4) |
| `I(PA_OUT)` max | 1000 mA RMS |
| `V(PA_OUT)` | 14 V p-p |

12V was chosen as the rail: comfortably inside the 8–18V window, far above the
7.5V lockout, and a standard boost output.

The transmit figure is what sizes everything. At full drive the PA alone is
~7.2W, which from a 5V input at 85% efficiency is about 1.7A on the cable —
more than the Terminal should be asked to source, and more than the Terminal's
own +5V rail was sized for in Main Board REV 0.7.

### Bounding transmit power

The ST7580 has a hardware output-current limit programmed by a single
resistor `RCL` between the `CL` pin and `VSS`. The chip mirrors 1/`CL_RATIO`
of the PA output current through it and, when the resulting voltage exceeds
`CL_TH`, walks `TX_GAIN` down one step at a time until it is back under.

```
RCL = CL_TH × CL_RATIO / I(PA_OUT) peak        CL_TH = 2.35 V, CL_RATIO = 80
```

Checked against the datasheet's own Table 8: 1 A RMS in FSK is 1.41 A peak,
giving 2.35 × 80 / 1.41 = 133 Ω, which is exactly the value tabulated. PSK's
2 A peak gives 94 Ω, also as tabulated.

This design targets **500 mA RMS** as the hardware ceiling — 705 mA peak in
FSK, so `RCL` ≈ 267 Ω (use 270 Ω, E24). The limit is a backstop, not the
operating point: the firmware sends far below it, with a fixed `TX_GAIN` ([`electrical-safety.md`](electrical-safety.md)).

`CL_SEL` exists to switch `RCL` between the two modulations, whose crest
factors differ. This design does not use it — one fixed resistor means the
effective RMS ceiling differs slightly between FSK and PSK, which is
acceptable for a backstop. `CL_SEL` is a digital output and is left
unconnected. Anyone wanting the switched arrangement should take it from
AN4068 rather than infer it here; the datasheet does not give the circuit.

### Energy budget

| Mode | ST7580 `VCC` | Logic, from 5 V through the linear `U3` | From the HLK-5M05 | From the socket |
|---|---|---|---|---|
| Receive / idle | 0.35 mA at 12 V | ESP32-C3 ~120 mA, ST7580's digital part 35 to 41 mA | ~0.8 W | ~1.3 W |
| Transmit without a pause, at the ceiling of `RCL` | ~250 mA at 12 V, 3.5 W into the boost | the same | ~4.5 W | ~6.5 W |

- **The last column is what heats the case**, less the few tenths of a watt that leave as signal. The HLK-5M05 is 70 % efficient at full load by its data sheet; at rest we reckon with 60 %.
- **The ceiling is not the working point.** The firmware sends far below it, and not without a pause.
- It fits the HLK-5M05's 5 W without much margin, so the 12 V rail has bulk capacitance for the bursts.

Up to REV 0.3 this table said 0.5 W and 4 W: it had left out the ST7580's digital part, the loss in `U3` and that of the HLK-5M05.

In an outage the adapter does not run. The Terminal joins the mesh itself ([`channels.md`](channels.md) C5) and
lasts about 12 hours of use or 11 days of standby.

### Supercapacitor sizing

**Board 1 has 1.5 F, 5.4 V, 0.16 Ω** (Eaton PHV-5R4V155-R). The 1 F part named before had some 30 Ω inside and could not have given the
current.

It is charged to 4.7 V, and `D7` and the 3.3 V regulator take some 1.4 V. So the ESP32-C3 gets its 3 V until the capacitor is down to about 4.4 V:

```
E = ½ · 1.5 · (4.7² − 4.4²) = 2 J        at 0.4 to 0.5 W: 4 to 5 seconds
```

It runs a little longer below its 3 V. Earlier revisions of this document counted down to the 3.5 V of the boost converter and came to 16 seconds.
After an outage it takes `R11` some eight minutes to fill it again.

Its job is not to keep the adapter running but to let the ESP32-C3 say over Wi-Fi that mains has gone. **`R29`/`R30` tell it, on `IO3`**: high as
long as the HLK-5M05 works, and low 0.2 to some 1.2 seconds after it has stopped, when they have emptied `C1` and what is inside the module (since
the board's REV 1.3; before, it would have taken longer than `C7` lasts).

**What the firmware does then** ([`unit.c`](../firmware/src/unit/unit.c)), once the line has been low for 0.1 s:

- It tells every Terminal in its Wi-Fi, up to five times in 1.2 s, and answers with the same whatever still comes. The Terminal turns to the mesh at once.
- It says goodbye on the mesh, so that neighbours do not send through it any more.
- It holds the modem in reset and puts its light out: the powerline is dead, and the capacitor lasts longer.
- If mains is back before the capacitor is empty, it waits for 2 s and takes everything up again.

An Adapter that has had no mains since it started, on the bench supply for instance, works as if it had. How long the capacitor really lasts, and whether the news
gets out in time, can only be seen on a board ([`bring-up.md`](bring-up.md)).

Consequences for the rest of the project
-----------------------------------------

Removing the inverter is not a local change. These all assert things that are
no longer true:

- `docs/inverter-master.md` — **removed.** The protocol it specified had no
  remaining purpose: `MASTER_ALIVE`, `MASTER_RESIGN`, the three inverter
  states and the master-selection algorithm all existed to arbitrate an
  injection that no longer happens. Available in git history.
- `tools/protocol-sim` — implements that state machine as its reference
  implementation.
- `docs/protocol.md` — the channel priority table drops from three rows to
  two (PLC, Wi-Fi mesh); the inverter master section goes.
- `docs/electrical-safety.md` — the EN 50065 compliance claim is wrong as
  written and needs replacing with the real limits; the Layer 3 section
  describes isolating an inverter that no longer exists. What the document
  gets right and should keep: galvanic isolation through the coupling
  transformer, and Layers 1–2 (TVS, MOV).
- `README.md` — the "Inverter mode" line in the architecture diagram, the
  Inverter Master Protocol section, and the PLC Adapter hardware table.
- `hardware/bom.md` — IRF540N ×2, HK19F relay, PC817 come out; USB-C inlet,
  supercapacitor, boost converter and the ORing diodes go in.

What GRIDNET still is: a mesh over the power line and by radio, whose radio half
keeps working through a grid outage on battery power, at a signal level that is
meant to be legal. What it no longer claims: energising the wire itself.

Open questions
--------------

- ~~**The coupling transformer is still unspecified.**~~ Closed. It is the
  Würth 750510231 that AN4068 names (`T1`), and the PA output network, series
  coupling capacitor and `RX_IN` path are built around it on Board 1
  ([`docs/plc-coupling.md`](plc-coupling.md)). What is still open is one
  rating: Würth quotes 2000 VAC for 1 s against AN4068's ≥4 kV impulse
  withstand — confirm with Würth before ordering.
- ~~**`ZC_IN` (zero crossing)** has no circuit yet.~~ Closed by decision:
  Board 1 deliberately does not build it. The ST7580 datasheet calls it
  optional, `docs/protocol.md` defines no mains-synchronous behaviour, and
  during an outage there is no mains to synchronise to. AN4068's circuit is
  recorded in `docs/plc-coupling.md` in case it is ever wanted.
- ~~**Which CENELEC band to use.**~~ Closed. A-band is not available to this
  project; B (95–125 kHz) and C (125–140 kHz) are, the ST7580 covers them, and
  `docs/protocol.md` first specified both, and only B since the driver was written. Board 1's coupling network
  is tuned for that band (`docs/plc-coupling.md`), so the choice is committed
  in hardware rather than only on paper. What is still open is the
  conducted-emission sweep that any EN 50065-1 claim depends on.
- ~~**The Terminal must become a power source.**~~ Closed: it does not feed the
  adapter any more.

Last updated: 2026 — REV 0.3
See also: hardware/pcb/plc-board/README.md, docs/electrical-safety.md
