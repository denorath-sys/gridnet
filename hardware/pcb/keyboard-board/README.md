# Keyboard board

The board under the Terminal's keys: 65 switches, a light in each, and the CH32V203K8T6 that reads them.
292 × 85 mm, two layers. What each key does and how the controller talks to the Main Board is in
[`docs/keyboard.md`](../../../docs/keyboard.md).

![Top and bottom](../../../media/keyboard-board.jpg)

**Drawn and routed; KiCad's electrical and design rules pass. None has been made, and nobody but the scripts and their
checks has looked at the copper.**

## The circuit

- **Matrix, 8 rows by 8 columns.** From the row through the switch and a 1N4148W to the column. `SW1` is key 0, `SW2` key 1 and so on, and each switch has the diode of the same number.
- **The space bar has two switches**, `SW39` and `SW65`, one key left and right of its middle. It is four keys wide (72 mm) and would tilt on one. They are in parallel and share `D39`, so to the firmware they are one key.
- **Low is low enough.** A pressed key pulls its row down to the drop of the diode, about 0.6 V. The controller takes everything below 1.02 V as low, at 3.3 V.
- **Light.** One amber LED in each switch, with a 3.3 kΩ resistor of its own: some 0.45 mA each and 30 mA in all, as the [power budget](../../../docs/firmware-arch.md) has it. The Main Board switches and dims them together, with `Q1`. Whether that is bright enough shows only on a real one; the resistors decide it.
- **`R66`** holds the line to the Main Board high while the controller starts, **`R67`** makes it start from its flash.

| Connector | Pin 1 | 2 | 3 | 4 | 5 |
|---|---|---|---|---|---|
| `J1`, to `J10` of the Main Board | 3.3 V | GND | from the Main Board (`PA10`) | to the Main Board (`PA9`) | |
| `J2`, to `J11` | 3.3 V | light, switched to GND | | | |
| `J3`, programming | 3.3 V | GND | `SWDIO` | `SWCLK` | reset |

`J1` and `J2` get **angled** pins that point to the back edge: straight ones do not fit into the case.

Both cables are straight, pin 1 to pin 1. **The headers have no key: turned round, a cable puts 3.3 V on a signal.** Pin 1 is
marked on both boards.

## The board

- **Keys and lights are on top, everything else is underneath.** The controller and the connectors are in the strip above the letters, where no keys are.
- **Pitch 18 × 17 mm**, for the caps made for these switches, and 4 mm between the letters and the block on the right.
- **Nine holes for M2.5.** There is no room for any at the right edge or between the keys of the right block: the [case](../../case/terminal/) holds the board from below there.
- **The LED stands under the window of the switch**, 4.8 mm above its middle, and may be 0.8 mm high at most.
- 0.2 mm tracks, 0.4 mm for 3.3 V and the light, ground on both sides.

## Making it from the scripts

As for the other boards, the KiCad files are written by [`kicad_gen`](kicad_gen/) and not by hand:

```bash
cd kicad_gen
FREEROUTING_JAR=/path/to/freerouting.jar ./route.sh
```

`layout.py` has the places of the keys and compares them with the picture in the document. At the end `check.py` reads the
finished board and follows every key from the controller's pin through switch and diode back to the controller, against the table in
the document and the ports in the [firmware](../../../firmware/keyboard-controller/main.c), and the connectors against the Main Board's.

The footprint of the switch is drawn here, after [kiswitch](https://github.com/kiswitch/kiswitch) and
[Keebio-Parts](https://github.com/keebio/Keebio-Parts.pretty), which agree on where the pins are. The model in the picture is a plain
box, not Kailh's.

## Open

- **Compare the footprint with a real switch**, or print the board on paper at 1:1, before ordering.
- **The space bar's cap**: one of four keys with two stems 36 mm apart, or two caps of two keys side by side. None has been chosen.
