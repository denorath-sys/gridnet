# GRIDNET — The Terminal's screens

**REV 0.1**

What the user sees and which keys do what. 80 by 25 characters, amber on black by night
and black on white by day.
Implemented in [`firmware/src/ui`](../firmware/src/ui/) and tried on a PC. It has not run on
hardware: the drivers for the display and the keyboard are not written.

The pictures are made by the code itself, with `make -C firmware/tests screens`. The
display has a font of its own, so the letters will look a little different there.

## Messages

![The list of conversations](screens/2-messages.png)

The first screen: one line for each conversation, the newest on top. What has
something unread is bright, with the number. At the top are the Terminal's address, how
many nodes its radio hears, whether the Adapter can be reached, and the clock.

**`N`** asks whom to write to. The beginning of a name is enough, or an address.
**`E`** writes to everybody at once; those texts are signed but not encrypted.

![A conversation](screens/3-conversation.png)

What one types goes below the line; Enter sends it. If one leaves without sending, it
is still there on coming back, until something else is typed. Our own messages say
how far they have got:

| | |
|---|---|
| `waiting` | has not left the Terminal's main processor |
| `sent` | the node has it and goes on trying, for up to seven days |
| `arrived` | the recipient's Terminal has confirmed it. For a call to everybody nobody does that, so it stays at `sent` |
| `failed` | seven days without an answer, or it could not be sent at all |

With messages from others, `new key` means that this was the first contact, and
`unproven` that nothing shows who sent it.

## People

![The address book](screens/4-people.png)

Up to 96 names, sorted as in Turkish and in English. `ı` comes before `i`, and `ç` after `c`.

![One person](screens/5-person.png)

The numbers after "Key" are the fingerprint of [`console.md`](console.md). Comparing them
in person is the only defence against somebody who was there first
([`threat-model.md`](threat-model.md)).

![Two with the same address](screens/9-conflict.png)

If somebody turns up with another key than before, the first screen says so. `N` keeps
the old key. The question comes back after a restart of the ESP32-C3, when that
key is heard again.

## This Terminal

![The first start](screens/1-welcome.png)

A new Terminal asks for an address and does nothing else until it has one.

![This Terminal](screens/8-this-terminal.png)

![Pairing](screens/6-pairing.png)

![The code](screens/7-code.png)

Pairing is described in [`pairing.md`](pairing.md). The strongest signal comes first. If
somebody uses the Adapter already, the Terminal asks whether they may go on.

## Applications

![The list of applications](screens/12-applications.png)

**`A`** on the first screen shows them. **`C`** shows what is on the microSD card, in its
directory `apps`, and Enter copies one. Names have up to 8 letters or digits, like
`SHOP.FTH`; others do not appear.

![An application](screens/13-application.png)

An application has the whole screen. **Esc** leaves it and it goes on, so a shop takes
orders while one reads messages. The first screen says that it is running. Enter in the
list brings it back, `S` stops it. If it stops by itself, its last line says why, and
where in the source text.

- **`B`** allows an application to call everybody. Without it such an application is stopped when it tries.
- **`D`** deletes it with all that it has stored.
- **While it has the screen, nothing shows that a message has arrived.**
- What it draws with lines and blocks appears as `+`, `=`, `|` and `#`.

## Day and night

![Messages by day](screens/10-day-messages.png)

![A conversation by day](screens/11-day-conversation.png)

**`L`** changes between day and night, **`+`** and **`-`** the brightness in five steps.
Each of the two has its own brightness, and both are remembered. While one types these
are letters; for that, the keyboard driver can send them from a combination of keys.

Amber on black does not dazzle in the dark, but light that falls on the display hides
it soon. Black on white lasts longest. Dark blue is what is bright by night. These
contrasts are **calculated, not measured**, for a display of 500 cd/m² that reflects 2% of
the light. Reading in comfort takes about 4.5.

| | Shade, 10,000 lx | Sun, 80,000 lx |
|---|---|---|
| By night: text / dim text | 5.2 / 2.6 | 1.5 / 1.2 |
| By day: text / dim text | 8.7 / 5.8 | 2.0 / 1.9 |
| By day, 1000 cd/m² and 1% | 31 / 10 | 4.9 / 3.9 |
| **Chosen display, 450 cd/m²:** by night | 4.8 / 2.4 | 1.5 / 1.2 |
| **Chosen display:** by day | 8.0 / 5.5 | 1.9 / 1.8 |

So in the shade the day colours are enough. In full sun the
chosen display is hard to read; one of 1000 cd/m² costs twice as much
([`hardware/bom.md`](../hardware/bom.md)). Its data sheet does not say what it reflects, so the 2% are a guess.

The five steps are for the driver to set: about 2, 8, 25, 55 and 100% of the backlight, as
the eye sees steps in proportion. The Main Board has no line for it, so it has to be the
PWM output of the RA8875.

## Rules

- **Letters are commands wherever nothing is being typed.** Every screen names its keys in the last line. The keyboard has 40 keys, so nothing needs a function key.
- **Esc always goes back**, and never loses anything that was stored.
- **Whatever is deleted is asked about first.** The question is about the conversation that was chosen, even if a message arrives meanwhile.
- **Nothing from others reaches the display as a command.** Control characters become spaces, and characters that the display does not have become `?`.
- **Names come only from the user's own address book.** Nobody can choose what they are called on somebody else's screen.
- **If something does not work, the screen says so**: the ESP32-C3 does not answer, or the memory takes nothing.

## Text

Texts are UTF-8 ([`protocol.md`](protocol.md)). The display shows one byte for each
character, in ISO 8859-9: the letters of Turkish, English, German, French, Spanish and
others in Western Europe. Greek, Cyrillic and Arabic arrive intact and show as `?`.

The RA8875's own font has ISO 8859-1 in it (data sheet, `REG[21h]`). The six Turkish letters `ğ Ğ ı İ ş Ş` that are not in it
have to be loaded into its memory for user-defined characters, which has room for 256. That is for the driver to do.

## What it costs

22 KB of flash, some 4 KB of that texts, and 1.6 KB of RAM, besides Forth. There is no copy of the
screen in RAM, because the display has one. So nothing can be read back from it: the
interface draws from what is stored. The test compares the display after every key with
one drawn anew.

## Open

- **All texts are in English.** A second language needs some 5 KB of flash, which is not there, or room for the texts in the flash chip.
- **The clock** is set to local time and knows nothing of summer time.
- **Applications from others** over the network, and starting one when the Terminal starts.
- **Whoever is a stranger** cannot be blocked. Their messages can only be deleted.

---

Last updated: 2026 — REV 0.1
