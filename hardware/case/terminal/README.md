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
| Battery pack Adafruit 353, speaker Same Sky CLS0281MAE-L152 | See [`bom.md`](../../bom.md) for both, and for what may stand in for the battery |
| 21 screws 3 × 12 mm, for plastics | The hood's walls, and the seams |
| 4 screws 3 × 8 mm, for plastics | Main Board |
| 4 screws 3 × 6 mm, for plastics | Display |
| 9 screws 2.5 × 8 mm, for plastics | Keyboard |
| 2 screws 2.5 × 6 mm, for plastics | Speaker |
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
2. Main Board with its coin cell. Then the battery pack into its frame, cable to the left through the gap in the rib, and two cable ties, not tight. **Do not plug it in yet.**
3. Plug in `J9`, `J10`, `J11`, `J12` and the antenna's cable. Then the keyboard with its cables, screws first and caps last.
4. Screw the two hoods together, three screws from the inside of the left one. **Only then the display**: it covers them.
5. Antenna socket, speaker with two screws, and the button into the wall from inside. The speaker's wires are a few centimetres too short for `J12`: solder them to a cable of 200 mm with sockets.
6. **Measure the battery's plug**: plus has to come to the pin marked `+`. If it does not, swap the two contacts in the plug. Then into `J2`. Connect display, speaker and antenna, set the hood down, 15 screws.

## Checked by the script

It reads the places of parts and holes from the boards' files and writes nothing if one of these fails:

- 126 things inside are clear of the case, and the groups are clear of each other: boards with their parts, plugs with their cables' sockets, display, speaker, battery;
- the hood with the display comes off upwards without touching anything;
- USB-C socket and card slot are at the board's edge, and a plug and two fingertips get in; the button moves and does not press by itself;
- the whole picture can be seen, and the glass does not touch the window's edge;
- no screw comes within 3 mm of the battery or touches a part, and each has something to bite into;
- the battery's cable reaches `J2`;
- each piece is a closed body and fits the printer.

Tried with the Main Board's old sockets, a rest under a pin, a display too low, a part too tall, a screw at the battery, battery and seam out
of place, a battery too far from its connector, a speaker without room for its cone, and a piece too long: all refused.

**The case found what no check of the board could:** both USB-C and microSD sockets of the Main Board stood the wrong way round, with
their mouths towards its middle ([REV 1.3](../../pcb/main-board/README.md)).

## Open

- **Print the floor first** and lay the real parts in it. All sizes are from the makers' drawings now, but plugs, cables' sockets and keycaps are still usual sizes, not measured ones.
- **The battery's cable is tight.** The data sheet says 100 mm and the way is 93 mm in a straight line; on the shop's picture it looks longer. The extension cable in the list is for this.
- **The battery may swell with age.** There is 0.5 mm above it, and then free space.
- **Tolerance of the display.** Its glass stands 4.45 ± 0.3 mm in front of its board, by the maker's drawing with a touch panel; ours has none and may be thinner. Foam tape closes the gap.
- **Not tight.** Water and dust get in at the keys, the card and the speaker.
- **Heat** has not been calculated.
- **The keyboard's right end** can be lifted by hand, for example when a cap is pulled.
