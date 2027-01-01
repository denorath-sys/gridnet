# The Adapter's case

| Closed | Open |
|---|---|
| ![The closed case with its cord](pictures/closed.png) | ![Base, board and lid](pictures/open.png) |

**The case is what protects people from the mains** ([why](../../../docs/electrical-safety.md#what-protects-people)). It has been drawn and checked
by a program. **None has been printed, and no qualified person has looked at it.** Until both have happened, no mains.

119 × 111 × 51 mm outside, about 180 g. GitHub shows the parts in 3D: [base](adapter-base.stl), [lid](adapter-lid.stl).
`.step` files are for changing them in a CAD program, and `build_case.py` makes all of them.

## How it is built

- **Base and lid, walls 3 mm, no opening.** The lights shine through three windows of 1.2 mm solid plastic, each through its own tube.
- **A cord with a moulded plug, not a plug in the case.** Pins in a printed case would carry the weight of the device and be the most dangerous part to get wrong. A bought cord is tested.
- **A cable gland** closes the only hole and holds the cord against pulling.
- **The board needs no screws.** It lies on four posts with pins, and four posts of the lid press on it. So no metal reaches the room inside.
- **The lid's four screws** sit in blind holes outside the room, behind 3.4 mm of plastic. The case opens only with a tool.
- **The joint** goes 3 mm in and 4.5 mm down, and nothing live is less than 4 mm below its end.

## What to buy

| | | |
|---|---|---|
| Material | Filament with **UL 94 V-0**, light and translucent so that the lights can be seen | For example [Prusament PETG V0 Natural](https://www.prusa3d.com/product/prusament-petg-v0-natural-25g-sample/): V-0 from 0.75 mm, but certified [only for Prusa's MK3S+, MK4 and XL](https://help.prusa3d.com/article/petg-v0_1050343) |
| Cord | H05VV-F 2 × 0.75 mm², **round**, moulded plug CEE 7/17, open end | For example [Plastro Mayer 0L1205720](https://www.buerklin.com/en/p/plastro-mayer/power-cords/0l1205720/88F2936), 2 m |
| Gland and its nut | M16 × 1.5, plastic, V-0, for 4.5 to 9 mm | For example [Lapp SKINTOP ST-HF-M 53111417](https://www.buerklin.com/en/p/lapp/cable-glands/53111417/12H6962/) |
| 4 screws | 3 × 12 mm, for plastics, flat underneath | |

**Ordinary PLA, PETG or resin will not do:** the varistor may arc and vent before it cuts itself off, and then the case has to go out by itself.

## Printing

- Base as it stands, lid with its outside on the plate; the files lie the right way. No supports.
- **100 % infill, at least 4 perimeters**, 0.2 mm layers, hot rather than cool: a gap between two layers is a hole in the insulation.
- Hold each part against a lamp. A point of light in a wall means: print again.

## Putting it together

1. Gland into the base, nut inside, tight.
2. Cord through the gland. Take off some 40 mm of its jacket, ferrules on the wires, into the plug for `J1`. **The jacket has to end inside the case, behind the gland.**
3. Tie the two wires together close to the plug, so that one that comes loose cannot wander.
4. Board onto its pins, plug into `J1`, tighten the gland, pull hard at the cord.
5. Lid, four screws. The wires must not lie under a post.
6. **The test with foil and 500 V** in [`bring-up.md`](../../../docs/bring-up.md#6-before-the-mains), step 5. Without it the case counts as open.

## Checked by the script

It reads the positions of holes and parts from the board's file, and writes nothing if one of these fails:

- each tall part keeps 0.8 mm from the case, and there is room for the gland's nut and 10 mm for bending the wires;
- the board's holes fit the pins, and the pins below it stay off the floor;
- there is one room inside, joined to the outside by the joint alone, and nowhere less than 1.2 mm of plastic around it;
- both parts are closed surfaces and do not cut into each other.

Tried with a part too high, a window too thin, a hole in the lid, a slot in the wall, a gland out of place and posts out of place: all refused.

## Open

- **Heat.** By estimate the air inside gets some 40 °C warmer than the room when the Adapter sends without a pause at the modem's ceiling (6.5 W), and 8 °C at rest (1.3 W). The varistor is rated for 85 °C around it. To be measured. Earlier versions of this page counted with 4 W and 0.5 W, which was too little.
- **Heights** of `J1` with its plug and of the fuse holder with its cover are partly guesses. Print the base first and try the board in it.
- **A moulded box would be better than a printed one**, because it has no layers. Hammond's [1591U](https://uk.rs-online.com/web/p/general-purpose-enclosures/4936010) (120 × 120 × 59 mm, ABS, V-0) might do for a prototype. We have not found its inner dimensions, and it would need posts and a hole for the gland.
