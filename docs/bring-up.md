# From the files to a working prototype

What to order, which board to try first, and what to measure before an Adapter goes into a wall socket.

**Nothing described here has been done yet.** No board has been made. The numbers are from data sheets and calculation; where a
measurement disagrees, stop and find out why.

> **Two rules**
>
> 1. **Before ordering, somebody who designs electronics looks at the boards**, above all at the left third of the Adapter's, which
>    carries 230 V. So far only scripts and their checks have. [What to look at](#0-the-review) is listed below.
> 2. **Steps 6 and 7 are for a person who has worked with mains voltage before.** Everything up to step 5 runs on 5 V and
>    cannot hurt anybody. It also finds nearly every fault.

## 0. The review

| Board | Look at |
|---|---|
| Adapter | Fuse, varistor, bleeder and their tracks. The [distances](electrical-safety.md#distances-on-the-board). All of it against the standards, which we have not read |
| Adapter | The tracks around `U4`: they were laid by a program. `/ST_PA_OUT` is 0.2 mm wide and 37 mm long |
| Adapter | The [case](../hardware/case/adapter/), which protects people: closed, insulating, flame retardant ([what it has to be](electrical-safety.md#what-protects-people)) |
| Adapter | The transformer `T1`. Würth gives 2000 V AC for one second and "functional insulation"; ST asks for 4 kV of impulse. People do not depend on it any more, but the electronics do |
| Main Board | The supplies around `U1` and `U2`, and the battery's connector |
| Keyboard | One real switch on the paper print of the board at 1:1 |

## 1. Ordering

[`hardware/pcb/production/`](../hardware/pcb/production/) has three files for each board, in the form JLCPCB reads:

| File | For |
|---|---|
| `…-gerbers.zip` | Making the board: upload it as it is |
| `…-bom.csv` | The parts, with LCSC numbers, and notes where another part would not do |
| `…-positions.csv` | Where they go, if the maker also solders |

| Board | Size | Layers | Options |
|---|---|---|---|
| `plc-board` | 100 × 92 mm | **4** | 1.6 mm, 1 oz outside. Tracks and gaps down to 0.15 mm |
| `main-board` | 100 × 80 mm | 2 | 1.6 mm |
| `keyboard-board` | 292 × 85 mm | 2 | 1.6 mm |

- **Order in two rounds:** first the boards and one set of parts, then the rest when step 5 has worked.
- **Let the maker solder the small parts.** `U4` on the Adapter and the ESP32-C3 have pads underneath that no iron reaches. The preview has to be checked part by part: position files and the maker's parts often disagree about which way round a chip lies.
- **Parts that are hard to get** (December 2026):

| Part | |
|---|---|
| `GD32VF103CBT6`, the Terminal's processor | At [Maritex](https://www.maritex.com.pl/polprzewodniki/mikrokontrolery/gigadevice/gd32vf103cbt6.html) in Poland. **Buy it before ordering the Main Board**, see below |
| `ST7580` | None at LCSC, but at Mouser |
| `T1`, `L3`, `J1` and its plug, `C7`, `R9`, `R22` | At Mouser |
| `C17`, the X1 capacitor | Vishay [F339X1 480VAC](https://www.vishay.com/docs/28186/f339x1480vac.pdf), `F339X141548…`, at Mouser and others. **Another one must be class X1 and its data sheet must allow it in series with the mains.** 150 nF, 22.5 mm between the pins, at most 26.5 × 7 mm |
| `L4`, the choke | `B82731M2351A030`: a few at LCSC, thousands elsewhere. Its stray inductance counts, so a choke with a ring core will not do |

### The Terminal's processor

`GD32VF103CBT6`, looked for in December 2026:

| Seller | Pieces | One piece |
|---|---|---|
| [Maritex](https://www.maritex.com.pl/polprzewodniki/mikrokontrolery/gigadevice/gd32vf103cbt6.html), Poland | 2315 | €5.79 without tax, €1.80 from 1500 |
| [LCSC](https://www.lcsc.com/product-detail/C717614.html) | None, still listed as a normal product | $3.47 |
| Mouser | Does not stock it | |

- **Maritex's figures come from a search engine's copy of its page**, not from the page itself. It sells mostly to companies. Ask whether it sells single pieces to you.
- **The board maker cannot get it from LCSC**, so send him the chips or solder them yourself: the package has legs, 0.5 mm apart.
- **The `GD32F103CBT6` is another chip.** It has nearly the same name, and will not run this program. Read the V on the chip.
- **If none can be bought: [`CH32V303CBT6`](https://www.lcsc.com/product-detail/C7494374.html)** of WCH, $1.27, 1026 at LCSC. It is a RISC-V too, with the same 128 KB and 32 KB, and by its data sheet (V3.9, 3.1.3) all 48 pins are where the
  GD32's are, so the board stays as it is. **The firmware does not run on it yet:** Zephyr 4.1 does not know the chip, and the bootloader and our drivers speak to the GD32's registers. It is debugged over two wires, through `JTMS` and `JTCK` of `J4`.

## 2. What is needed

- A bench supply with a **current limit**, 0 to 15 V
- A multimeter
- An oscilloscope of 20 MHz or more, with 10:1 probes
- A USB to serial converter for **3.3 V** (not 5 V), a JTAG adapter for RISC-V such as an FT2232H, a WCH-LinkE for the keyboard
- Resistors 47 Ω and 100 Ω, 1 W

And for steps 6 and 7: an **isolating transformer** 230 V : 230 V, a residual-current device of 30 mA, a lamp of 40 to 60 W as a series limiter, a
differential probe for 600 V or more, and an insulation tester for 500 V.

**For every first start:** look at the soldering, measure each supply against ground with the meter (below 10 Ω is a short circuit), then set
the voltage with the limit low, and touch the parts for heat. If the limit is reached, switch off and look; do not raise it.

## 3. Keyboard board

The simplest one, so the first.

1. 3.3 V at `J1` pin 1, ground at pin 2, limit 50 mA. It should take some 10 mA or less.
2. Write [the program](../firmware/keyboard-controller/) through `J3` with the WCH-LinkE.
3. A converter on `J1` pin 4: each key must send something, and only one key at a time.
4. 3.3 V at `J2` pin 1, ground at pin 2, limit 50 mA: all lights, some 30 mA in all. Is that bright enough?

## 4. Main Board

`J9`, `J10` and `J11` need **angled** pins that point out over the edge, and `SW1` is pressed from the side: otherwise the board does not fit into the [case](../hardware/case/terminal/).
In step 4 try a plug and a card first: through REV 1.2 both sockets stood the wrong way round.

**Without a battery and without display and keyboard at first.** The bench supply is the battery. *Never connect USB while the
bench supply is at `J2`:* the charger would push current into it.

| Step | Do | Expect |
|---|---|---|
| 1 | 3.8 V at `J2`, limit 100 mA. Plus at pin 1, marked `+`. **Check twice**: battery cables are sold both ways round | Next to nothing |
| 2 | Press `SW1` for a moment, limit 500 mA. **It stays on by itself**, also without firmware; to switch such a board off, switch the supply off | 5 V (4.9 to 5.2) at `J9` pin 1. 3.3 V (3.2 to 3.4) at `J4` pin 1 and `C15` |
| 3 | JTAG at `J4` (3V3, TMS, TCK, TDI, TDO, NRST, GND). Read the chip's number, then write [`terminal.bin`](../firmware/terminal/) to 0x08000000. Then let it start **twice, without taking the supply away in the first second**: it [write-protects its bootloader](../firmware/bootloader/#write-protection) | JTAG reads 0xFFFFFFE0 at 0x40022020 after the second start |
| 4 | Supply off, USB-C into `J1`: write `terminal.bin` of the [ESP32-C3](../firmware/radio/) to address 0 with esptool | It finds an ESP32-C3 |
| 5 | Supply off. The display at `J9` with **`J8` on the module open** (5 V), then keyboard at `J10` and `J11` | The first screen |
| 6 | Supply gone for good. The battery pack: **measure its plug first**, plus to the pin marked `+`. Then USB | The amber light, and some 1 A into the pack. The green one when it is full |
| 7 | Hold `SW1` down for two seconds, let go. Once on the battery, once with USB | Dark, and it stays so: `BOOST_EN` (at `R31`) does not come back above 0.6 V while the 5 V fall |
| 8 | With USB, screen on, hood closed, for half an hour: the current into the pack, and how warm `U1` is | Close to 1 A with a charger of 1.5 A or more. `U1` may get hot; above 110 °C inside it charges more slowly by itself |
| 9 | On the battery, touch nothing for two minutes, then press a key. Measure the current at `J2` lit and dark | Dim after 110 s, dark after 120, back at once. By estimate, dark some 20 to 25 mA at 3.8 V on average: without an Adapter with a peak of 160 ms every 2 s, linked to one with short ones three times a second. Much more means that the ESP32-C3 does not sleep. Then leave two Terminals without Adapter dark for ten minutes and write from one to the other: it must arrive within some seconds, or they do not listen at the same time |
| 10 | With a paired Adapter: dark and linked for an hour, then send it messages. Then plug it into a computer | Each arrives within some 2 s, and the Terminal never said that the radio does not answer. The computer finds the ESP32-C3 |
| 11 | *This Terminal*, then `S` four times | Two notes at loud, quiet and medium, nothing at off. No click before or after. Medium should be heard in the next room |
| 12 | A Bluetooth keyboard that takes a code: *This Terminal*, `B`, `S`. Type a page, leave it alone until it goes to sleep, press a key. Then repeat steps 9 and 10 with it, connected and away, and compare the current | No letter is missing. It is back within some 2 s. **Nobody knows yet** what it costs, and whether messages still arrive in time without an Adapter: [the two share the antenna](../firmware/radio/README.md#bluetooth) |
| 13 | The voltage at `J2` against the percentage under *This Terminal* | 3.8 V is some 50 % |

On a source that cannot give 1.5 A, a computer's socket for example, the voltage at `J1` should stay near 4.55 V while it charges, and the source should not switch off.

## 5. Adapter on 5 V

**No mains, no plug, nothing at `J1`.** The left third of the board stays dead. Power comes from the bench supply to the two pins of `J4`; `+5V` and `GND` are printed beside them.

1. **Resistance**, without power: `J1` pin 1 to pin 2 must be about 500 kΩ, or less for a moment. **1 MΩ means that `R22` or `R9` is missing or broken.** From either of them to `GND` of `J4` there must be **no reading at all**, on the highest range.
2. **5 V at `J4`**, limit 300 mA. The green light. Then:

| Measure | Against | Expect |
|---|---|---|
| `C8`, the end at `D6` | GND | 4.6 to 4.8 V |
| `C1` plus | GND | Close to 0 V. This is the output of the mains supply, which is off |
| `J2` pin 4 | GND | 3.2 to 3.4 V |
| `C10` plus | GND | 12.2 to 13.0 V |
| `C7` plus, after ten minutes | GND | 4.5 to 4.8 V, and never more than 5.4 V |
| **`PA_OUT`**, at the stripe of `D10` | GND | **Half of `C10`: 6.1 to 6.5 V.** If it is near 0 or 12 V, stop: the amplifier's bias is wrong and it will get hot |
| `C32` | GND | 1.8 V |
| `U4`, with a finger | | Hand-warm at most |
| `U1`, `J1`, `F1` | | Nothing happens there |

   **What holds the 12.6 V, once per board**, because nothing shows later whether it works. A second supply at `C10`, limit 100 mA: turn it up
   slowly from 13 V and watch the end of `R10` at `Q1`. It must fall from about 4.7 V to nearly 0 between 14 and 16.5 V. **Stop at 17 V**, `U4`
   works up to 18.

3. **Write the bench program.** The firmware's [`build.sh`](../firmware/radio/) makes `bench.bin`. A 3.3 V converter at `J2`: its RX to `TX`, its TX to `RX`, ground to `GND`; leave `3V3` open. Bridge `IO9` to `GND`, give `EN` a short touch to `GND`, and:

```bash
esptool.py --chip esp32c3 -p /dev/ttyUSB0 write_flash 0 bench.bin
```

4. Take the bridge away, restart, and listen with 115200 baud. Once a second there should be a line like this:

```
modem ready, resets 0 | mains no | quiet, sent 0, refused 0, line busy 0, overcurrent 0 | heard 0 good 0 broken, SNR 0 dB | chip below 70 C
```

If the resets count up, the modem does not answer: `Y1`, `/ST_RESETN`, and the four signals at the ESP32-C3.

### The signal level, without mains

The signal leaves through `J1` just the same when there is no mains, so its level can be measured without any danger.

1. 47 Ω between the pins of `J1`, the probe across it, and the fuse in its holder.
2. Type `s`. The board now sends one packet of 0.4 s after another. Type `q` to stop.
3. Measure within a packet, at 110 kHz:

| | Volts RMS | Peak to peak | dB(µV) |
|---|---|---|---|
| **Expected** | 0.76 | 3.0 V | 117.6 |
| Highest with every tolerance | 0.97 | 3.8 V | 119.7 |
| **Must not be exceeded** | **1.26** | 4.9 V | 122 |

The signal is phase modulated, so its height changes within a packet, and its highest peaks are some 3.9 times the RMS value apart, not 2.8 times as with a
sine. The RMS value counts. **If it is above 1 V RMS, do
not go on.** Something is not what we calculated, and `GN_PLC_GAIN` in [`plc.h`](../firmware/src/plc/plc.h) has to come down, by 1 for each decibel.

4. Without the resistor: at most a little more. With 4.7 Ω: a little less, `overcurrent` stays 0, and nothing gets hot.
5. Look at it on the spectrum display (FFT): 220, 330 and 440 kHz should be far below 110 kHz, by our guess 40 dB or more. Write the numbers down. `PA_OUT` must not show any oscillation above 1 MHz, neither in a pause nor in a packet.
6. Ten minutes of `s`: `chip below 70 C`, or at most `70 to 100`.

### How long it lives without mains

The bench supply at `J4` does not count as mains for the board, so this time it goes to `C1`, where the HLK-5M05 would put its 5 V. Nothing at `J4`.

1. 5.0 V, limit 1 A, plus to the plus of `C1`, ground to `GND`. The bench program says `mains yes`. Leave it for ten minutes, for `C7` to fill.
2. An oscilloscope or a voltmeter at the joint of `R29` and `R30`: 2.8 to 3.0 V.
3. Pull the plus wire off. **The joint falls below 0.8 V, and the program says `mains no`, within 1.5 s**: that is `C1` with whatever is inside the HLK-5M05.
4. **The program goes on for some 4 seconds more.** Count its lines, one a second. Write both times down. If it stops before it has said `mains no`,
   the Terminal will have to find out by itself that the Adapter is gone, in some 11 s.

### Two Adapters on a wire

Connect the `J1` of two boards with two wires, both on 5 V at `J4`. Type `s` on one: the other must count `good`, and its blue light flickers. Now
put resistors in the way, until it begins to count `broken`. That gives the first real figure for the reach.

This is also the time to write [`adapter.bin`](../firmware/radio/) and to [pair](pairing.md) them with Terminals. **All of GRIDNET can be tried like
this, without mains.** Stay here until it works.

## 6. Before the mains

**Stop: the [case](../hardware/case/adapter/) is only drawn**, and it is what protects people ([`electrical-safety.md`](electrical-safety.md)). Until it is made and a qualified
person has looked at it and at the board, the Adapter does not go further than step 5. A board of REV 1.0, with the USB-C connector, never does.

For a person with experience of mains voltage. The board is unplugged, and the case is ready, because the board must never lie open on a table
with 230 V on it.

1. **Look**: no solder, flux or wire in the gap between the mains side and the rest. Clean it with alcohol. **No metal screw in the board's holes**: there are live tracks around `H1` and `H2`. The case holds the board without screws.
   `RV1` is the `TMOV20RP275E`, not a plain varistor. Nothing is connected to `J2` and `J4`.
2. **The fuse** is `T1AH 250V`, ceramic, with the cover on its holder.
3. **Insulation**: line and neutral joined at one end, `GND` of `J4` at the other. 500 V DC between the two groups for a minute: **more than 100 MΩ**. The 500 V must not get between line and neutral.
4. A test with 3 kV as for a product belongs in a laboratory. Without one, the prototype stays behind the isolating transformer in step 7.
5. **The case** is closed, of an insulating material, flame retardant, and **has no openings**. **Test it like the board:** metal foil tight around the closed case, 500 V DC for a minute between the foil and the two pins of the plug joined together: more than 100 MΩ. The gland holds the cord when somebody pulls at it. The lights shine through the wall.

## 7. The first mains

Order of the chain: wall socket → residual-current device → isolating transformer → lamp in series → Adapter. Case closed. **Nothing at `J4`,
no converter at `J2`**: the Adapter runs the bench program by itself.

| Step | Do | Expect |
|---|---|---|
| 1 | Switch on, one hand in the pocket | The lamp may flash for a moment and then stays dark. The green light comes on. If the lamp stays bright, switch off |
| 2 | After ten minutes, off, unplugged. After a further minute feel for heat | Only `U1` warm |
| 3 | Pull the plug and measure between its pins at once | Below 60 V within a second |
| 4 | Without the lamp | The same. The bench program would say `mains yes` now, but nobody may be connected to `J2` to read it |
| 5 | Now with `adapter.bin` and a paired Terminal. An hour of sending, then unplugged: how warm is the case, and `RV1` inside | `RV1` well below 85 °C |
| 6 | The level between line and neutral at the socket **with the differential probe**, while the Adapter sends. An ordinary probe there puts mains on the oscilloscope's case | The same table as above, or less: the mains load it |
| 7 | Two Adapters on the same transformer, each paired with a Terminal | Messages arrive |
| 8 | Unplug one of them, and look at its Terminal | It turns to the mesh within two seconds, and what is written then arrives |

An isolating transformer hides nothing that matters here, but the noise and the load of a real network come only at the wall socket. That is for later,
after the review has said yes to the barrier, in one's own flat, and never unattended.

**The first measurements go into this file.**

## What this does not prove

- **That it may be used on the public network.** That takes a measurement after EN 50065-1 with a line impedance network, in a laboratory. An oscilloscope says whether it is worth going there.
- **That it is safe for others.** One prototype that works is not a tested product. Do not give one away.
