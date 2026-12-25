# The Terminal's case

| Closed | Open |
|---|---|
| ![The case with keys, display and antenna](pictures/closed.png) | ![Floor with the boards, and the hood](pictures/open.png) |

**Drawn and checked by a program. None has been printed.** 300 × 178 × 86 mm outside; the case weighs some 500 g printed solid, the whole
Terminal some 1.1 kg by estimate.

GitHub shows the parts in 3D: floor [left](terminal-floor-left.stl) and [right](terminal-floor-right.stl), hood
[left](terminal-hood-left.stl) and [right](terminal-hood-right.stl), [button](terminal-button.stl). `.step` files are for changing them in a CAD
program, and `build_case.py` makes all of them.

## How it is built

- **The display is fixed, at 45°.** The first plan was a lid with hinges, as on a laptop. That needs steel hinges and a display cable that bends each time it is opened, and it is the part that breaks first. The price: it is thicker, and the display is not covered when it is carried.
- **A floor that carries the boards and the battery, and a hood that carries display, speaker and antenna.** The hood lifts straight off.
- **Each of them in two pieces**, because 300 mm do not fit on a home printer. The seams are at different places, so each piece ties the two others together.
- **The keyboard is tilted by 6°** and lies on nine screwed posts and ten rests. Its right end lies on the rests only, as there is no room for screws there.
- **Everything reached from outside is on the left:** the button, USB-C, the microSD card, and the lights for battery and charging. The antenna is at the back.

## What to buy

| | |
|---|---|
| Filament | PETG or ABS, 0.6 kg |
| 21 screws 3 × 12 mm, for plastics | The hood's walls, and the seams |
| 4 screws 3 × 8 mm, for plastics | Main Board |
| 4 screws 3 × 6 mm, for plastics | Display |
| 9 screws 2.5 × 8 mm, for plastics | Keyboard |
| 2 cable ties, 4 rubber feet, double-sided tape | |
| Clear filament 1.75 mm, two pieces of 5 mm | They lead the light of `D1` and `D2` through the wall |

**The headers have to be angled:** `J9`, `J10` and `J11` of the Main Board point out over its edge, `J1` and `J2` under the keyboard point to its back edge. With
straight ones the cables do not fit.

## Printing

- The files lie the right way. The largest needs 220 × 210 mm and a height of 200 mm.
- The floor needs no support. **The hood's halves stand on their side walls** and need support in the display's window, under the key openings and at the small posts.
- 0.2 mm layers, 4 perimeters.

## Putting it together

1. Screw the two floors together, three screws from the left.
2. Main Board, then the battery holder **without cells** with its two cable ties, and the protection circuit with tape in front of it.
3. Plug in `J9`, `J10`, `J11`, `J12` and the antenna's cable. Then the keyboard with its cables, screws first and caps last.
4. Screw the two hoods together, three screws from the inside of the left one. **Only then the display**: it covers them.
5. Antenna socket, speaker (a little glue in its ring), and the button into the wall from inside.
6. Cells in. Check plus and minus. Connect display, speaker and antenna, set the hood down, 15 screws.

## Checked by the script

It reads the places of parts and holes from the boards' files and writes nothing if one of these fails:

- 124 things inside are clear of the case, and the groups are clear of each other: boards with their parts, plugs with their cables' sockets, display, cells;
- the hood with the display comes off upwards without touching anything;
- USB-C socket and card slot are at the board's edge, and a plug and two fingertips get in; the button moves and does not press by itself;
- the whole picture can be seen, and the glass does not touch the window's edge;
- no screw comes within 3 mm of the cells or touches a part, and each has something to bite into;
- each piece is a closed body and fits the printer.

Tried with the Main Board's old sockets, a rest under a pin, a display too low, a part too tall, a screw at the cells, the battery and a seam out
of place, and a piece too long: all refused.

**The case found what no check of the board could:** both USB-C and microSD sockets of the Main Board stood the wrong way round, with
their mouths towards its middle ([REV 1.3](../../pcb/main-board/README.md)).

## Open

- **Print the floor first** and lay the real parts in it. The battery holder (78 × 41 × 21 mm), the speaker (28 mm), the protection circuit and the coin cell's holder (7 mm high) are assumed sizes: no exact part has been chosen, or its height is not known.
- **Tolerance of the display.** Its glass stands 4.45 ± 0.3 mm in front of its board, by the maker's drawing with a touch panel; ours has none and may be thinner. Foam tape closes the gap.
- **Not tight.** Water and dust get in at the keys, the card and the speaker.
- **Heat** has not been calculated.
- **The keyboard's right end** can be lifted by hand, for example when a cap is pulled.
