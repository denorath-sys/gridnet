# GRIDNET — The Terminal's keyboard

**REV 0.1**

60 keys and a pointing stick. A controller of its own reads them and reports them to the
GD32VF103, which knows what stands on each key: [`firmware/src/keyboard`](../firmware/src/keyboard/keyboard.h).
That half is written and tried on a PC. **The controller's program and the board that carries the
keys do not exist yet.**

## Layout

![The keyboard](keyboard.png)

White is the key alone or with Shift, amber with **Fn**, blue with **Fn and Shift**. The picture is made
from the table that the test holds the driver to, with `make -C firmware/tests keyboard`.

- **Turkish Q.** All 32 letters have a key: the 29 of Turkish, and Q, W and X. `I` gives `ı`, `İ` gives `i`. In the screens, where letters are commands, both are the same.
- **All characters of ASCII are there**, because Forth needs most of them.
- **Shift and Fn have to be held.** There is no Caps Lock.
- **The stick gives the four arrows.** So do 8, 4, 6 and 2 on the right with Fn.
- **M1 to M4** are for the light: day or night, darker, brighter, and the light of the keys on or off. They also work while one types and in applications. The user cannot give them another meaning yet; there is hardly any flash left for that.
- **What is held repeats** after 0.4 s, 20 times a second: only the arrows, Backspace, darker and brighter. Letters do not, because one of them may be the answer to a question that comes next. Nor does Enter.

## From the controller to the GD32VF103

UART at 115200 baud, 8N1, on `J10`: the controller sends, and nothing is sent to it. Each report has two bytes:

| Byte | |
|---|---|
| 1 | `1 d k k k k k k`: `d` is 1 if the key is down and 0 if it has been let go, `k` its number |
| 2 | the first with all bits inverted |

| Numbers | Keys |
|---|---|
| 0–11, 12–23, 24–35 | the first three rows, from the left |
| 36–39 | Esc, Fn, space, Tab |
| 40–43 | M1 to M4 |
| 44–59 | the block on the right, row by row |
| 60–63 | the stick: up, down, left, right |

The controller has to

1. report every change at once, after removing the bouncing of the contacts (some 5 ms);
2. report **every key that is down again, once in 100 ms**;
3. make up to one direction from the stick, with a dead zone in the middle, and treat it as a key.

The second rule repairs what the wire damages. A lost press comes 100 ms late. If the report that a
key was let go is lost, the driver sees that nobody mentions the key any more, and forgets it after 0.35 to 0.7 s. That
is also what happens when the cable comes off, so nothing repeats for ever.

## Open

- **The controller has too few pins for a plain matrix.** 60 keys need at least 16 lines; a CH552G in its 16-pin package has not got them, next to supply, UART and the two inputs for the stick. With one diode for each key and every line used both ways, 9 lines are enough for up to 72 keys. Or a larger chip.
- **The board with the keys, diodes, light and controller** is not drawn, and its parts are not in the [BOM](../hardware/bom.md).
- **The case has to be wider.** Twelve columns and four more, 18 mm each, take 288 mm, and the case was planned with 260 mm.
- **Bluetooth keyboards** come in through the ESP32-C3, which has nothing for them yet.

---

Last updated: 2026 — REV 0.1
