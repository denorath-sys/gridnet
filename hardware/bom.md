# GRIDNET — Bill of Materials (BOM)

**REV 0.15 — Prototype (Single Unit, Retail Pricing)**
*(revision fifteen, following 0.14)*

> **The real cost is several times higher** (January 2027). Some prices here are old: `DS3231SN` is now $6.97 at LCSC instead of
> $1.80, `ESP32-C3-MINI-1U` $3.15 instead of $0.80. Soldering, shipping, tax and minimum quantities are missing. For the first two
> Terminals and two Adapters we estimate some $1,200 before tax, and $700 to 1,050 for instruments if you have none.
>
> **For ordering, use the `parts.csv` in each board's directory and not this file**
> ([Adapter](pcb/plc-board/parts.csv), [Main Board](pcb/main-board/parts.csv),
> [keyboard](pcb/keyboard-board/parts.csv)): each designator has a real part there, and
> `production.py` checks them against the board. The prices here are for an idea of the cost.
> What is hard to get is in [`docs/bring-up.md`](../docs/bring-up.md).
>
> **REV 0.15 note:** another audio amplifier, one that is recommended for new designs, with a filter
> for the speaker's cable ([why](pcb/main-board/README.md#the-amplifier)). The cost stays the same.
>
> **REV 0.14 note:** another charger, another 5V converter and other regulators on the Main Board. It
> charges twice as fast and no longer switches itself off in standby
> ([why](pcb/main-board/README.md#the-charger-and-the-5v)).
>
> **REV 0.13 note:** a battery pack with its own protection replaces two loose cells, a holder and a
> protection circuit, none of which had a part number. The speaker has one now.
>
> **REV 0.12 note:** the Terminal's case is [drawn](case/terminal/). It is printed, has no hinges, and
> replaces the clamshell that was only estimated here.
>
> **REV 0.11 note:** Board 1 has a fuse, a bleeder and clamps, and the TVS P6KE250CA across the
> mains is gone. The prices of the parts that changed are estimates.
>
> **REV 0.10 note:** `J1` is no longer an estimate. It is Würth 691311400102,
> the part the PCB footprint has been using all along
> (`TerminalBlock_Wuerth_691311400102_P7.62mm`) — WR-TBL 3114, 2-pole, 7.62mm,
> 300V / 20A (UL), $0.42 at single quantity.
>
> Pricing it surfaced a gap the estimate had been covering: **it is a
> pluggable header, and the plug that mates with it was never in the BOM.**
> Würth 691351400002, $1.25. Without it the board can be fabricated and
> populated with no way to attach the Schuko plug's L/N wires. `J1` therefore
> goes from an estimated $0.70 to a real $1.67 across two line items, and the
> total from ~$149.25 to **~$150.22**.
>
> The one-piece alternative was considered and declined for now — see the note
> under the Board 1 table.
>
> **REV 0.9 note:** this file described a system with three PCBs and two PLC
> modems. It has one of each. Board 1's schematic
> ([`pcb/plc-board/plc-board.kicad_sch`](pcb/plc-board/plc-board.kicad_sch)) carries the ESP32-C3, the
> status LEDs, the mains input and the USB-C outage inlet, which means Board 1
> *is* the PLC Adapter — but a separate "PLC Adapter (Separate Unit)" section
> billed the ST7580, the HLK-5M05, the protection layers and the outage power
> path a second time, and the PCB table ordered a 70×60mm "Adapter Board" that
> was never designed. Both are removed.
>
> Checking the other direction found the mirror-image error: five things in
> that schematic had never been costed anywhere — the ESP32-C3-MINI-1 (`U2`),
> the AMS1117-3.3 that feeds it (`U3`), the 8MHz crystal (`Y1`), the three
> status LEDs (`D2`–`D4`), and the ESP32/ST7580 programming headers (`J2`,
> `J3`). `J1` was also still costed as a 2×8 2.54mm header after DRC forced it
> to a 7.62mm mains terminal block.
>
> Board 1's line items are now keyed to the schematic's reference designators
> so the two can be checked against each other directly. Total moves from
> ~$166.65 to **~$149.25**.
>
> **REV 0.5 note:** several REV 0.4 part choices didn't hold up under review —
> either a real spec mismatch (a display resolution the driver IC can't
> produce) or a part variant that doesn't support a feature the board design
> assumes (an antenna connector with nothing behind it). See "Design Notes —
> REV History" at the bottom of this file for what changed and why.
>
> **REV 0.6 note:** the antenna chain REV 0.5 added to fix that last item was
> itself unbuildable — the wrong connector generation, a connector style that
> cannot be reached by a cable, and no antenna at all. Board 2 items 13-15
> and the totals are corrected here.
>
> **REV 0.7 note:** AN4068 was finally obtained, so Board 1's line coupling is no
> longer a placeholder. The coupling transformer has a real part number, and
> the rest of the coupling network is costed as items 11-13. Note that its
> values are not AN4068's — that reference design is an A-band node and this
> one is not; see [`docs/plc-coupling.md`](../docs/plc-coupling.md).
>
> **REV 0.8 note:** Board 1 is a four-layer board. Not for signal density — it
> could very nearly be routed on two — but because the ST7580's nine +5V pads
> on a 48-pin 0.5mm-pitch package need a plane, and on two layers both copper
> layers are spoken for by ground and the mains barrier. See
> [`hardware/pcb/plc-board/README.md`](pcb/plc-board/README.md) for the four two-layer routing runs that
> established this. The PCB line below moves from 2 to 4 layers accordingly.

## Board 1 — PLC / Power Board (100×92mm)

**This board *is* the PLC Adapter's electronics.** Everything the Adapter does
electrically happens here: mains input and protection, the AC-DC supply, the
ST7580 modem and its line coupling, the ESP32-C3 that serves the Terminal's
Wi-Fi link, and the status LEDs. The Adapter's only
other parts are mechanical — see "PLC Adapter — Non-PCB Parts" below. The two
products in this project are the Terminal (Board 2 + display + keyboard +
battery + case) and the Adapter (this board + plug + enclosure); they
never connect to each other electrically.

Reference designators below are the ones in
[`hardware/pcb/plc-board/plc-board.kicad_sch`](pcb/plc-board/plc-board.kicad_sch), so this table can be
checked against the schematic directly.

| # | Component | Part Number | Description | Qty | Unit Cost (USD) | Total |
|---|---|---|---|---|---|---|
| 1 | PLC SoC | ST7580 | `U4` — CENELEC EN50065, FSK and PSK, 9–148kHz | 1 | $5.70 | $5.70 |
| 2 | Wi-Fi module | ESP32-C3-MINI-1-H4X | `U2` — Wi-Fi AP for the Terminal's link, and UART host for the ST7580. Plain MINI-1, not the "U" variant Board 2 uses: the antenna is on the module. The `-N4` of earlier lists is no longer recommended by Espressif and out of stock | 1 | $2.50 | $2.50 |
| 3 | Fuse, varistor, bleeder | Littelfuse 0215001.MXP + holder XFCN PTF-77, Littelfuse TMOV20RP275E, 2× Vishay VR25 1M | `F1` T1AH 250V ceramic, `RV1` with a thermal cutoff inside, `R22` and `R9` 1600V | 1 set | $3.80 | $3.80 |
| 4 | Clamps | P6KE15CA, 2× STPS1L30A, PESD5V0S1BA | `D1` behind `C17` at the transformer; `D9`, `D10`, `D11` at the ST7580 | 1 set | $0.70 | $0.70 |
| 5 | SMPS Module | HLK-5M05 | `U1` — 230VAC → 5VDC, 1A, isolated | 1 | $3.50 | $3.50 |
| 6 | Boost converter | MT3608 | `U5` — 5V → 12.6V for the ST7580's VCC/PA rail | 1 | $0.30 | $0.30 |
| 7 | LDO | AMS1117-3.3 | `U3` — 3.3V rail for the ESP32-C3 | 1 | $0.15 | $0.15 |
| 8 | Crystal | 8MHz | `Y1` — ST7580 clock reference | 1 | $0.15 | $0.15 |
| 9 | Boost inductor | 22µH, 1.8A | `L1` — MT3608 switching inductor | 1 | $0.20 | $0.20 |
| 10 | Schottky diodes | SS34 | `D5`–`D8` — mains supply and bench header (2), supercap discharge (1), boost rectifier (1) | 4 | $0.10 | $0.40 |
| 11 | Supercapacitor | Eaton PHV-5R4V155-R | `C7` — 1.5F 5.4V, 0.16Ω. Hold-up so the ESP32 can tell the Terminal mains has gone | 1 | $4.50 | $4.50 |
| 12 | Bench supply header | — | `J4` (`BENCH_5V`) — 1×2, 2.54mm, inside the case, for tests on 5V. It was a USB-C receptacle until REV 1.1 | 1 | $0.05 | $0.05 |
| 13 | Coupling transformer | Würth Elektronik 750510231 | `T1` — PLC line coupling, 1:1 ±1%, 1mH, leakage ≤1µH, 30pF interwinding — the exact part AN4068 names (alternate: TDK SRW13EP-X05H002). REV 0.5 carried "WE-PLCC series, confirm against the application note"; that note has now been read, and every AN4068 Table 4 line is met except withstanding voltage, where Würth quotes 2000VAC/1s against Table 4's ≥4kV impulse figure — confirm with Würth before ordering ([`docs/plc-coupling.md`](../docs/plc-coupling.md)) | 1 | $2.00 | $2.00 |
| 14 | Coupling inductor | Würth 7447779112 | `L3` — 12µH, 2.4A saturation, 58mΩ; AN4068 asks for ≥2A and ≤0.1Ω | 1 | $2.00 | $2.00 |
| 15 | X1 safety capacitor | Vishay F339X141548KIP2T0, 150nF X1 480VAC | `C17` — series coupling into the live conductor. X1 grade is a safety requirement, not a filter one: this part sits between the board's analog ground and 230V. Its maker allows it in series with the mains; most X1 and X2 types are not for that | 1 | $1.00 | $1.00 |
| 15a | Input filter | TDK B82731M2351A030 (2×100mH, 0.35A), 100nF X2 310VAC | `L4`, `C36` — between the mains and `U1`. The choke's stray inductance of 1mH keeps `C36` from loading the signal | 1 set | $2.10 | $2.10 |
| 16 | Coupling passives | 150µH + 12nF (Rx resonance), 10µF/50V X5R (DC block), 68pF/1nF C0G + 5.1k/22k/33k/10k/1k/150R (Tx active filter) | `L2` (TDK NLCV32T-151K, 6.1Ω), `C15`, `C16`, `C12`–`C14`, `C24`, `C25`, `C27`–`C29` and the Tx filter resistor network — the rest of the line coupling, values rescaled from AN4068's A-band reference design to GRIDNET's 95–140kHz band, see [`docs/plc-coupling.md`](../docs/plc-coupling.md) | 1 set | $0.80 | $0.80 |
| 17 | Mains header | Würth Elektronik 691311400102 | `J1` (`MAINS_L_N`) — WR-TBL series 3114, closed vertical PCB header, 2-pole, 7.62mm pitch, 300V / 20A (UL), 1600 VAC withstanding. The pitch is not a preference: the 5.08mm placeholder left 2.08mm between its own pads against the `Mains` netclass's standards-derived 2.5mm L-to-N rule, so it failed DRC on its own connector. The current rating is irrelevant here — the HLK-5M05 draws about 30mA at 230V — the pitch is what the clearance rule buys. This is the part the PCB footprint already uses | 1 | $0.42 | $0.42 |
| 18 | Mains header mating plug | Würth Elektronik 691351400002 | Female plug for item 17 — the Schuko plug's L/N wires terminate here, and it plugs onto `J1`. **A pluggable header is only half a connector**; this part was missing from the BOM entirely through REV 0.9, so the board could have been fabricated with no way to attach mains wiring. Kept pluggable rather than swapped for a one-piece block because being able to detach mains from the board without desoldering is worth $1.25 during prototype bring-up | 1 | $1.25 | $1.25 |
| 19 | Status LEDs | — | `D2`/`D3`/`D4` — Power (green, always-on), PLC (amber, driven by the ST7580's `PL_TX_ON`), Wi-Fi (blue, GPIO-driven so firmware can show real status). On-board and wired to the rails directly, not brought out to a separate header | 3 | $0.10 | $0.30 |
| 20 | Programming header | — | `J2` (ESP32-C3 UART0 with `IO9` and `EN`) — without it nothing can be written into the module | 1 | $0.20 | $0.20 |
| 21 | Passive components | — | All the rest. **`FB1` is not a signal bead**: it is the ST7580's VSS–GND bridge, and the amplifier's supply current returns through it. Murata BLM21PG300SN1D, 30Ω, 3A; `FB2` is BLM21PG331SN1D | — | $2.00 | $2.00 |
| 22 | Protection against a failed part | BZT52C15, MMBT3904, TL431BIDBZR, SMAJ5.0A | `D12` with `Q1` switches the boost converter off above some 15V, `U6` keeps `C7` below its 5.4V, `D13` clamps the output of `U1`. With `R10`, `R31`, `R37`–`R39`. TI's pins for `U6`: other makers swap 1 and 2 | 1 set | $0.25 | $0.25 |
| | | | | | **Board 1 Total** | **~$34.27** |

> **On the one-piece alternative.** Würth 691214410002 (WR-TBL 2144, 7.62mm
> horizontal entry, rising cage clamp) would replace both items above with a
> single part at roughly $0.83–1.07, and carries a VDE rating of 450 VAC with
> 2500 VAC withstanding — the latter lining up with IEC 60664's 2500V rated
> impulse for overvoltage category II at 230V, where the 3114's published
> cULus figure is 1600 VAC. It was not adopted here because it needs a
> footprint change, a PCB regeneration and a fresh DRC pass on a board that is
> otherwise ready to fabricate. Worth revisiting before any production run —
> note also its 1.31 mm² (16 AWG) wire ceiling, which rules out 1.5 mm²
> internal wiring.

## Board 2 — Main Board (100×80mm)

| # | Component | Part Number | Description | Qty | Unit Cost (USD) | Total |
|---|---|---|---|---|---|---|
| 1 | MCU | GD32VF103CBT6 | RISC-V, 108MHz, 32KB RAM, 128KB Flash, LQFP48 — the largest of the family. Earlier versions of this list named a CCT6 with 256KB, which GigaDevice's datasheet does not have. Sold by Maritex, €5.79 for one ([`bring-up.md`](../docs/bring-up.md#the-terminals-processor)) | 1 | $6.90 | $6.90 |
| 2 | Wi-Fi / BT Module | ESP32-C3-MINI-1U | Wi-Fi 2.4GHz mesh + Bluetooth 5.0 LE — "U" variant, has the on-module external-antenna jack REV 0.4's plain MINI-1 lacks (see items 13-14). That jack is the module's only RF output: datasheet v2.2 Table 3-1 gives the module 53 pads and none of them is an RF pad | 1 | $0.80 | $0.80 |
| 3 | SRAM | 23LC1024 | 1Mb SPI SRAM | 1 | $1.20 | $1.20 |
| 4 | Flash | W25Q64JVSSIQ | 8MB SPI NOR Flash | 1 | $0.60 | $0.60 |
| 5 | RTC | DS3231SN | I2C RTC, ±2ppm accuracy | 1 | $1.80 | $1.80 |
| 6 | RTC Battery | CR2032 | 3V coin cell | 1 | $0.30 | $0.30 |
| 7 | Charger | MCP73871-2CCI/ML | Charges the cell with 1A and feeds the Terminal from the cable meanwhile | 1 | $2.16 | $2.16 |
| 8 | Boost converter | TPS61023DRLR | 5V from the cell, always on | 1 | $0.30 | $0.30 |
| 9 | LDO | LDL1117S33R | 3.3V, takes 0.25mA for itself | 2 | $0.60 | $1.20 |
| 10 | Amplifier | PAM8302A | 2.5W class-D audio amplifier, mono, with the beads `FB1` and `FB2` | 1 | $0.40 | $0.40 |
| 11 | microSD socket | — | SPI, push-push type | 1 | $0.50 | $0.50 |
| 12 | USB-C connector | — | Power input, DFU firmware update | 1 | $0.40 | $0.40 |
| 13 | SMA jack, bulkhead | — | Antenna port through the enclosure wall. Not a PCB part: an edge-mount SMA soldered to the board cannot be fed by a pigtail, because its centre pin is a board pad. REV 0.5 specified the edge-mount version and it was placed on the PCB as J8; see [`hardware/pcb/main-board/README.md`](pcb/main-board/README.md) | 1 | $0.80 | $0.80 |
| 14 | Antenna pigtail | MHF III (W.FL / AMC) plug to SMA | ~100mm, from item 2's on-module jack to item 13. Not U.FL: datasheet section 10.2 specifies the third-generation connector (2.05×1.7×1.40mm, compatible with Hirose W.FL, I-PEX MHF III, Amphenol AMC), and a U.FL/MHF I plug does not mate with it | 1 | $0.60 | $0.60 |
| 15 | 2.4GHz antenna | — | SMA male, ≤2.33 dBi, 50Ω. The gain ceiling is not a preference: 2.33 dBi is the antenna Espressif certified the module with, and exceeding it puts the product outside the module's existing test reports (datasheet section 10.2). Missing from REV 0.5 entirely — the BOM had the connector and the cable but no antenna | 1 | $1.20 | $1.20 |
| 16 | Crystal | 8MHz HC49/SMD, load capacitance 20pF, + 2×30pF | GD32VF103 HSE clock reference | 1 | $0.15 | $0.15 |
| 17 | Passive components | — | Resistors, capacitors, inductors. 37 capacitors (up to `C39`; there is no `C27` and `C29`), 39 resistors (`R1`–`R39`), 1 inductor, 1 diode, 2 lights. The table of the supply capacitors is in [`hardware/pcb/main-board/README.md`](pcb/main-board/README.md) | — | $1.50 | $1.50 |
| 18 | USB protection | USBLC6-2SC6 | `U11` — static discharge on the USB data lines, SOT-23-6 | 1 | $0.15 | $0.15 |
| | | | | | **Board 2 Total** | **~$20.96** |

## Display & Input

| # | Component | Part Number | Description | Qty | Unit Cost (USD) | Total |
|---|---|---|---|---|---|---|
| 1 | LCD Display + controller | EastRising **ER-TFT050-6-6428** ([buydisplay.com](https://www.buydisplay.com/ips-tft-5-inch-lcd-display-module-with-controller-board-serial-i2c-ra8875)) | 5.0" IPS TFT, 800×480, 256-color (8bpp) mode, RA8875 with its own frame buffer, white backlight, 450 cd/m², 500:1. **Order it with: pin header connection, 4-wire SPI, VDD = 5.0V, no touch panel.** See "The display" below | 1 | $37.31 | $37.31 |
| 2 | Keyboard controller | WCH CH32V203K8T6 | RISC-V, LQFP32. Why this one: [`docs/keyboard.md`](../docs/keyboard.md). Second choice: STM32G030K6T6 | 1 | $0.99 | $0.99 |
| 3 | Key switches | Kailh PG1350 (Choc V1) | Low-profile mechanical, one for each of the 64 keys and a second one for the space bar | 65 | $0.25 | $16.25 |
| 4 | Keycaps | — | Low-profile, custom legend: Turkish Q as in [`docs/keyboard.md`](../docs/keyboard.md), 64 pcs | 1 set | $4.80 | $4.80 |
| 5 | Keyboard backlight | BrtLed BL-HJC36G-AV-TRB, or another amber one | Amber SMD LED, 0603, 605 nm, at most 0.8 mm high: it stands under the switch | 65 | $0.03 | $1.95 |
| 6 | Diodes | 1N4148W, SOD-123 | One for each key | 64 | $0.01 | $0.64 |
| 7 | Speaker | Same Sky CLS0281MAE-L152 | 8Ω, 2W, 28mm diameter, 5.2mm deep, two ears for screws, 152mm wires. Often out of stock; Arrow had it | 1 | $4.92 | $4.92 |
| 8 | Small parts of the keyboard board | 0603, 0805 | Resistors: 65 × 3.3 kΩ, 2 × 10 kΩ. Capacitors: 4 × 100 nF, 1 × 10 µF | 72 | — | $0.30 |
| 9 | Headers and cables | 2.54 mm | Headers 1×4 and 1×2 angled, 1×5 straight, and straight cables 1:1 to `J10` and `J11` of the Main Board | 1 set | $0.50 | $0.50 |
| | | | | | **Display & Input Total** | **~$67.66** |

### The display

Prices and data sheets are of December 2026. The aim was 500 cd/m² or better 1000, a matt
surface and an RA8875. **No module was found that has all of it.**

| | ER-TFT050-6-6428, chosen | Riverdi RVT50HQBNWN00 |
|---|---|---|
| Price for one | $36.98, and $0.33 for the 4-wire SPI pin header | about £71 without VAT |
| Brightness, contrast | 450 cd/m², 500:1 | 1000 cd/m², 1000:1 |
| Surface | Not in the data sheet; the maker does not call it readable in sunlight | Anti-glare |
| Controller | RA8875 | BT817Q, which needs another driver |
| Current at 5V | 280 mA at most, for everything | 353 mA for the backlight alone |

It is good to read in the shade and hard to read in full sun
([`docs/screens.md`](../docs/screens.md)). For work in the sun the Riverdi is the better
one; it needs another connector on the Main Board and another driver.

- **5V, not 3.3V.** `J8` on the module open. At 3.3V it takes up to 450 mA, too much for the Main Board's regulator.
- **Backlight.** `J15` open and `J16` short on the module: the RA8875 dims it with its PWM. That belongs to the jumpers for 4-wire SPI. The other way round it waits for a signal that the Main Board does not have, so check it when the module arrives.
- **Cable** from `J9` of the Main Board to the module's 40-pin header `JP1`:

| `J9` | Signal | `JP1` |
|---|---|---|
| 1 | +5V | 3 and 4 |
| 2 | GND | 1 and 2 |
| 3 | SCK | 8 (`SCLK`) |
| 4 | MISO | 6 (`SDO`) |
| 5 | MOSI | 7 (`SDI`) |
| 6 | CS | 5 (`/SCS`) |
| 7 | RESET | 11 |
| 8 | INT | 10 |

- An earlier revision specified the ILI9488. It ends at 480×320, and a small MCU cannot hold a frame of 800×480 itself.

## Power System

| # | Component | Part Number | Description | Qty | Unit Cost (USD) | Total |
|---|---|---|---|---|---|---|
| 1 | Battery pack | Adafruit 353 (PKCELL ICR18650, 3.7V 6600mAh) | Three cells in parallel with a protection circuit (6A) and a JST PH plug, all in one: 69 × 55.5 × 18.3 mm, 155 g | 1 | $24.50 | $24.50 |
| 2 | Extension cable | Adafruit 1131, JST PH, 500mm | Only if the pack's own cable does not reach `J2` | 1 | $1.95 | $1.95 |
| | | | | | **Power Total** | **~$26.45** |

**Why a pack and not two loose cells in a holder.** That was the plan until REV 0.12.

- Most holders for two 18650 have two wires and put the cells **in series**: 8.4V, on a board made for 4.2V.
- In parallel, one cell put in the wrong way round shorts both. The protection circuit sits behind them and sees nothing of it.
- Two cells of different charge push a high current into each other.

In a pack the cells are welded together and checked. It also brings its protection and the plug that fits `J2`.

- **Measure the plug before the first time.** Plus belongs on pin 1, marked `+` on the board. Makers do it both ways, and reversed it destroys the board.
- On the day it was looked up the maker had none in stock; DigiKey lists it as 1528-1835-ND. [Adafruit 354](https://www.adafruit.com/product/354) (two cells, 4400mAh, 69 × 37.5 × 18.6 mm) was in stock at $19.95 and fits the same frame with a strip of foam: two thirds of the time.
- Another pack will do if it is **one** cell high (3.7V), no larger than 69 × 55.5 × 18.5 mm, and has a protection circuit for at least 2A.

## Enclosure

The parts of the [Terminal's case](case/terminal/). Prices are estimates.

| # | Component | Description | Qty | Unit Cost (USD) | Total |
|---|---|---|---|---|---|
| 1 | Filament | PETG or ABS, for floor and hood in two pieces each, and the button | 0.6 kg | — | $13.00 |
| 2 | Screws for plastics | 21 of 3×12, 4 of 3×8, 4 of 3×6, 9 of 2.5×8 mm | 1 set | $2.50 | $2.50 |
| 3 | Small parts | 4 rubber feet, 2 cable ties, tape | 1 set | $1.00 | $1.00 |
| | | | | **Enclosure Total** | **~$16.50** |

## PLC Adapter — Non-PCB Parts

Only what Board 1 does not already carry. Through REV 0.8 this section was a
second, parallel bill for the whole Adapter — see the REV 0.9 note at the top
of this file.

| # | Component | Part Number | Description | Qty | Unit Cost (USD) | Total |
|---|---|---|---|---|---|---|
| 1 | Cord | Plastro Mayer 0L1205720 or another one | H05VV-F 2×0.75mm², round, moulded plug CEE 7/17, open end. Wires to Board 1's `J1`. Until December 2026 this was a plug in the case itself | 1 | $3.00 | $3.00 |
| 2 | Enclosure | [`hardware/case/adapter`](case/adapter/) | 119×111×51mm, printed solid from a filament with UL 94 V-0, some 180g. **It is what protects people.** Earlier revisions said ~120×110×45mm inside, ~110×90×30mm and ~80×80×40mm, none of them drawn | 1 | $7.50 | $7.50 |
| 3 | Cable gland | Lapp SKINTOP ST-HF-M 53111417, with nut | M16×1.5, plastic, V-0, for 4.5–9mm | 1 | $1.60 | $1.60 |
| 4 | Screws | 3×12mm, for plastics | For the lid | 4 | $0.05 | $0.20 |
| | | | | | **Adapter Non-PCB Total** | **~$12.30** |

These four prices are estimates and not offers.

## PCB Manufacturing (JLCPCB, 5 units each)

Three boards: Board 1 (the Adapter), Board 2 (the Terminal) and the keyboard's
board, also in the Terminal. Through REV 0.8 this table also carried a
70×60mm "Adapter Board", which was the same double-count as the section above:
there is no such board and none is designed. The price of the keyboard's board is
an estimate from its size and not an offer.

| Board | Size | Layers | Qty | Cost |
|---|---|---|---|---|
| Board 1 — PLC / Power Board | 100×92mm | 4 — see [`hardware/pcb/plc-board/README.md`](pcb/plc-board/README.md) | 5 pcs | ~$20.00 |
| Board 2 — Main Board | 100×80mm | 2 — 1.6mm FR-4, 1oz copper, per `STACKUP` in `build_pcb.py` | 5 pcs | ~$8.00 |
| Keyboard board | 292×85mm | 2 | 5 pcs | ~$30.00 |
| | | | **PCB Total** | **~$58.00** |

## Cost Summary

Grouped by the two products this project actually builds.

| Module | Cost (USD) |
|---|---|
| **Terminal** | |
| Board 2 — Main Board | ~$20.96 |
| Display & Input | ~$67.66 |
| Power System | ~$26.45 |
| Enclosure | ~$16.50 |
| Board 2 fabrication | ~$8.00 |
| Keyboard board fabrication | ~$30.00 |
| *Terminal subtotal* | *~$169.57* |
| **PLC Adapter** | |
| Board 1 — PLC / Power | ~$34.27 |
| Non-PCB parts (cord, enclosure) | ~$12.30 |
| Board 1 fabrication | ~$20.00 |
| *Adapter subtotal* | *~$66.57* |
| **TOTAL (single prototype, one of each)** | **~$236.14** |

REV 0.4 totaled ~$135.80 and the top-level README separately claimed ~$112;
REV 0.8 corrected those to ~$166.65. That figure did not survive either — it
counted the PLC Adapter twice, once as Board 1's line items and again as a
parallel "PLC Adapter" bill, plus a 70×60mm PCB that does not exist. Removing
the duplicate takes $14.60 of parts and $5.00 of fabrication off; adding the
five components Board 1's schematic has but its BOM never listed (ESP32-C3,
AMS1117-3.3, 8MHz crystal, 3 status LEDs, 2 programming headers) puts $1.80
back, and pricing `J1` as the real part plus the mating plug it needs adds
another $1.37 over the header it replaced. Net: ~$150.22; the USB protection chip of Main Board REV 1.1 made it ~$150.37, and choosing a real display made it ~$155.68. The 20 keys on the right were in the README but never here; with them, four arrow keys and no TrackPoint it was ~$162.83, the board that carries the keys made it ~$193.91, and the repair of Board 1 (fuse, clamps, a supercapacitor that can give the current) made it ~$202.41, and a varistor with a thermal cutoff in place of a plain one, less the USB-C connector, made it ~$203.76. With a real case, a cord and a gland it was ~$211.56, with the protection of REV 1.2 ~$212.11, and at the price somebody really asks for the GD32VF103CBT6 ~$217.21. With a case for the Terminal that is drawn and not only estimated it was ~$212.21, and with a real battery pack and speaker it was ~$231.38, and with a charger that keeps up it was ~$233.64, and with the input filter of Board 1's REV 1.4 and a better `C17` it is **~$236.14**.

The display module remains the single largest line at $37.31 — more than
either PCB and its parts.

Every subtotal in this file equals the sum of its own line items, and the
total equals the sum of the subtotals.

**Note:** Costs are single-unit retail estimates. Volume pricing significantly reduces cost (per-unit ratios carried over from REV 0.4's estimate, rescaled to this total):

- 10 units → ~$130/unit
- 100 units → ~$85/unit
- 1000 units → ~$52/unit

## Where To Source

| Supplier | What To Buy |
|---|---|
| LCSC | All ICs, passives, connectors (China, fast shipping) |
| JLCPCB | PCB fabrication + optional SMT assembly |
| AliExpress | Enclosure parts, mechanical parts — **not** battery cells (see note) |
| Adafruit, DigiKey | The battery pack. **Not from a general marketplace**: "8000mAh 18650" listings are practically always false, real cells end around 3500mAh |
| Mouser | ST7580 (official distributor), DS3231, protection ICs |
| buydisplay.com (EastRising) | Display module |
| DigiKey | Alternative for all major ICs |

## Design Notes — REV History

REV 0.5 replaces five REV 0.4 choices that didn't survive a component-level
review — each one reproducible from the datasheet/module spec, not a
judgment call:

1. **Display driver couldn't produce the specified resolution.** ILI9488 tops
   out at 480×320; the spec called for 800×480. Even a corrected driver IC
   needed a second property the GD32VF103 doesn't have: an LTDC/RGB display
   peripheral, or enough RAM (800×480 at 8bpp is 384KB — more than the 32KB
   on-chip RAM and the 128KB external SPI SRAM combined) to hold a frame
   buffer itself. Fix: an RA8875-based module, which ships with its own
   onboard SDRAM and talks to the host MCU over SPI a command/pixel stream
   at a time — the standard way small MCUs drive displays too large to
   buffer themselves.
2. **Wi-Fi module variant had no connector for the antenna next to it in the
   BOM.** ESP32-C3-MINI-1 has an onboard PCB antenna and no external-antenna
   connector at all; ESP32-C3-MINI-1U (same pinout/footprint) has the
   antenna jack the SMA connector needs something to plug into. Fix: swap
   the module, add the missing pigtail. (REV 0.5 called that jack "U.FL"
   and specified a U.FL pigtail and an edge-mount SMA to go with it. All
   three were wrong — see the REV 0.6 note below.)
3. **MCU flash size in the top-level README (1MB) doesn't exist in this chip
   family**. This was first corrected to 256KB and a "CCT6", which does not
   exist either: the datasheet's list ends at the CBT6 with 128KB. The BOM and
   the README now name that one.
4. **Battery capacity claim (8000mAh) doesn't match** either the BOM's actual
   2×2500mAh cells (5000mAh) or physical reality for 2 cells of any genuine
   18650 chemistry (would need 4000mAh/cell; real cells top out ~3500mAh).
   Fixed to genuine 3350mAh-class cells (~6700mAh total) — the honest
   ceiling for 2 real cells (a pack of three with 6600mAh since REV 0.13), and flagged the "8000mAh 18650" claims common
   on general marketplaces as effectively always counterfeit. (The "~5 days
   active use" runtime derived from this capacity was also wrong for
   unrelated reasons — see [`docs/firmware-arch.md`](../docs/firmware-arch.md)'s Power Budget section.)
5. **TrackPoint description said "PS/2 compatible"** (a synchronous serial
   protocol) while [`docs/firmware-arch.md`](../docs/firmware-arch.md)'s own task table already said
   "TrackPoint ADC" (raw analog reads) — these need different firmware and
   different wiring. The part class that's actually sourced for DIY
   keyboard builds is analog/ADC-compatible, matching the firmware doc; only
   the BOM's description was wrong, not the part. **That was wrong:** what is sold
   does speak PS/2, and costs ten times the price given here. The Terminal has
   arrow keys instead ([`docs/keyboard.md`](../docs/keyboard.md)).
6. **PLC Adapter enclosure sized for a different PCB than the one in its own
   BOM.** Board 1 (the PLC Adapter's PCB) is spec'd at 100×80mm, but the
   Adapter's enclosure line said "~80×80×40mm" — physically too small to
   hold that PCB. Unlike items 1-5 above, this one wasn't part of the
   original REV 0.5 pass; caught later, once Board 1's schematic work
   started. Fixed to ~110×90×30mm (fits the PCB plus the Schuko plug and
   wall clearance). Also clarified Board 1's `J1` connector description —
   "main board interface" read as if it connected to Board 2 (the Terminal's
   Main Board), but Board 1 and Board 2 are different products that never
   connect to each other (see the top-level README's Hardware Overview);
   `J1` is this board's own interface to the Adapter's Schuko-plug wiring
   and status LEDs.

REV 0.6 corrects the antenna chain, all of it from the ESP32-C3-MINI-1/1U
datasheet v2.2 while laying out Board 2 (see
[`hardware/pcb/main-board/README.md`](pcb/main-board/README.md)'s "The antenna path never touched the
board"):

7. **The pigtail was the wrong connector generation.** Section 10.2 specifies
   the module's jack as the third-generation connector — 2.05×1.7×1.40mm,
   compatible with Hirose W.FL, I-PEX MHF III and Amphenol AMC. U.FL /
   MHF I is the first generation, ~2.6mm across, and does not mate with it.
   Every "U.FL" in REV 0.5's Board 2 items and design notes was wrong about
   the part on the module.
8. **The SMA was specified edge-mount, which the pigtail cannot reach.** An
   edge-mount SMA's centre pin is a pad on the PCB, so it has to be fed by
   board copper — and the module has no RF pad to feed it from (Table 3-1:
   53 pads, all GND, 3V3, EN or IO). It is now a bulkhead jack in the
   enclosure wall, which is what a pigtail actually terminates in, and it
   is no longer a PCB part.
9. **There was no antenna in the BOM.** Items 13 and 14 bought a connector and
   a cable to nowhere. Added, with the gain ceiling the module's
   certification depends on (≤2.33 dBi).

Also added two REV 0.4 omissions that would have blocked fabrication
regardless: an explicit crystal for the GD32VF103's clock (was silently
folded into a generic "passives" line with no frequency specified), and a
named component family for the PLC coupling transformer (was a bare "—"
with no part reference at all — still needs confirming against ST7580's
application note before ordering, this isn't a fully closed item).

---

Last updated: 2026 — REV 0.10
