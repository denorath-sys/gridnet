# GRIDNET — The Terminal's keyboard

**REV 0.5**

64 keys. A controller of its own reads them and reports them to the
GD32VF103, which knows what stands on each key: [`firmware/src/keyboard`](../firmware/src/keyboard/keyboard.h).
The controller's own program is [`firmware/keyboard-controller`](../firmware/keyboard-controller/main.c). Both are
tried on a PC, together. The board that carries the keys is drawn: [`hardware/pcb/keyboard-board`](../hardware/pcb/keyboard-board/README.md).
**None has been made, and nothing has run on the chips.**

## Layout

![The keyboard](keyboard.png)

White is the key alone or with Shift, amber with **Fn**, blue with **Fn and Shift**. The picture is made
from the table that the test holds the driver to, with `make -C firmware/tests keyboard`.

- **Turkish Q.** All 32 letters have a key: the 29 of Turkish, and Q, W and X. `I` gives `ı`, `İ` gives `i`. In the screens, where letters are commands, both are the same.
- **All characters of ASCII are there**, because Forth needs most of them.
- **Shift and Fn have to be held.** There is no Caps Lock.
- **8, 4, 6 and 2 on the right are arrows too**, with Fn.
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
| 60–63 | the arrows: up, down, left, right |

The controller has to

1. report every change at once, after removing the bouncing of the contacts (some 5 ms);
2. report **every key that is down again, once in 100 ms**.

The second rule repairs what the wire damages. A lost press comes 100 ms late. If the report that a
key was let go is lost, the driver sees that nobody mentions the key any more, and forgets it after 0.35 to 0.7 s. That
is also what happens when the cable comes off, so nothing repeats for ever.

## The controller

A **CH32V203K8T6** (WCH): RISC-V, 64 KB of flash, 20 KB of RAM, 26 lines, LQFP32 with 0.8 mm between the pins, 3.3V.
$0.99 for one, 622 in stock at LCSC in December 2026. The keys form a plain matrix of 8 by 8 with a diode at each,
so any number of them can be held without others seeming to be. Prices and figures are from LCSC and the data sheets:

| | Lines | Price for one | |
|---|---|---|---|
| CH552G, in the BOM until now | 12, two of them USB | $0.50 | 64 keys and the UART need 17 lines |
| CH552T | 16, two of them USB, and the reset pin | $0.63 | One line short. An 8051, with a compiler of its own |
| CH32V003F4P6 | 18, with reset and the debug line | $0.31 | 16 are free, so it would need a trickier matrix. Not in stock |
| STM32G030K6T6 | 30 | $1.27 | Fits, and is easier to get, with 8299 in stock: **the second choice.** But ARM, so another compiler |
| **CH32V203K8T6** | 26, with the two debug lines and the boot pin | $0.99 | The compiler we have for the GD32VF103 builds for it |

It takes some 0.4 mA asleep at 8 MHz between two looks at the keys, and 10.5 µA in Stop mode, from which any key can wake it.

### Its program

1.2 KB of flash, without interrupts or an operating system. Every millisecond it looks at all keys. A change counts after
5 ms without a bounce, and is at the GD32VF103 0.2 ms later. As soon as no key is down, it pulls all columns low and goes to Stop mode,
where any key wakes it. A watchdog starts it anew if it hangs, and also every 4 s or so while it is stopped, which nobody notices.

`make -C firmware/keyboard-controller` builds it. `make test` there runs the finished program on a stand-in for the
chip, with bouncing keys wired to its pins, and gives what comes out to the GD32VF103's driver.

**To be tried on the hardware:** whether an event wakes the chip as its maker's own code suggests, and what it takes then.

### Wiring

| Pin | Line | For |
|---|---|---|
| 6–13 | `PA0`–`PA7` | rows 0–7, inputs with the pull-ups of the chip (30–50 kΩ). Each has an interrupt line of its own, to wake up by |
| 14, 15 | `PB0`, `PB1` | columns 0, 1 |
| 26–30 | `PB3`–`PB7` | columns 2–6 |
| 18 | `PA8` | column 7 |
| 19 | `PA9`, `USART1_TX` | to `J10` pin 4 |
| 20 | `PA10`, `USART1_RX` | to `J10` pin 3. Nothing uses it yet |
| 23, 24 | `PA13`, `PA14` | programming |
| 21, 22 | `PA11`, `PA12` | free; the chip's USB |

One column at a time is low, the others float. The diode at each key points to its column. The number of a
key is 8 × row + column.

## Why there is no TrackPoint

The Terminal was planned with a red pointing stick, for $2.50 and with an analogue output. No such part could be found.
What is sold for 3.3V, the Sprintek SK8707-01, speaks PS/2 and costs $24 to $28.55. All it would do here is replace four arrow keys, so there are four arrow keys.

## A Bluetooth keyboard

One can be used beside the built-in keyboard, which goes on working. It talks to the ESP32-C3, which passes its keys on
([`console.md`](console.md), `KEY`). How to pair it is in [`screens.md`](screens.md).

- **It must be Bluetooth LE**; the ESP32-C3 has no other. Older keyboards, and those with a USB receiver of their own, do not work.
- **It must know Secure Connections** (Bluetooth 4.2 or newer) **and take a code of six digits.** Others are refused: what they send could be read ([`threat-model.md`](threat-model.md) D12).
- **Turkish Q, whatever is printed on it**: letters, Shift and AltGr are as on a computer with that layout. `€` and `₺` are missing because the display does not have them.
- **Caps Lock works, but its light does not go on.** The number pad always gives numbers.
- **`F1`, `F2` and `F3`** do what M1, M2 and M3 do: day or night, darker, brighter.
- **Together with Ctrl, Alt or the Windows key** a key does nothing.
- **What repeats** is the same as above.
- **One at a time.** A new one takes the place of the old one, but only once it is paired.

Tried with keyboards made of software, never with a real one.

## Open

- **Other layouts** for the Bluetooth keyboard.
- **What a Bluetooth keyboard costs**: the time the battery lasts, and whether it disturbs the mesh ([`firmware/radio`](../firmware/radio/README.md)).

---

Last updated: 2027 — REV 0.5
