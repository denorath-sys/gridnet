# GRIDNET — The Terminal's screens

**REV 0.3**

What the user sees and which keys do what. 80 by 25 characters, amber on black by night
and black on white by day.
Implemented in [`firmware/src/ui`](../firmware/src/ui/) and tried on a PC. It has not run on
hardware. The keys are in [`keyboard.md`](keyboard.md).

The pictures are made by the code itself, with `make -C firmware/tests screens`. They
show the dots that the driver sends to the display.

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

The battery's percentage is an estimate from its voltage. From 10% on, the top line shows it in
place of the date. **Holding the button at the left for 1.5 seconds switches the Terminal off** when it
is let go, and it switches itself off when the battery is empty.

Pairing is described in [`pairing.md`](pairing.md). The strongest signal comes first. If
somebody uses the Adapter already, the Terminal asks whether they may go on.

![Pairing a Bluetooth keyboard](screens/14-bluetooth.png)

**`B`** is for a [Bluetooth keyboard](keyboard.md#a-bluetooth-keyboard). Switch on its pairing, press `S` here, and choose it with
Enter: the strongest signal comes first. They have no names here, because anybody near could choose one. Then type the six digits on
that keyboard, and Enter. From then on it connects by itself when a key is pressed. `F` forgets it.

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
- **While it has the screen, nothing on it shows that a message has arrived.** There is only the [sound](#sound).
- What it draws with lines and blocks appears as `+`, `=`, `|` and `#`.

## Day and night

![Messages by day](screens/10-day-messages.png)

![A conversation by day](screens/11-day-conversation.png)

**`L`** changes between day and night, **`+`** and **`-`** the brightness in five steps.
Each of the two has its own brightness, and both are remembered. While one types these
are letters; the keys M1, M2 and M3 always work.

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

The five steps are about 2, 8, 25, 55 and 100% of the backlight, as
the eye sees steps in proportion. The Main Board has no line for it, so the driver uses the
PWM output of the RA8875 (jumper J16 of the display closed, J15 open).

## Rules

- **Letters are commands wherever nothing is being typed.** Every screen names its keys in the last line. Nothing needs a function key.
- **Esc always goes back**, and never loses anything that was stored.
- **Whatever is deleted is asked about first.** The question is about the conversation that was chosen, even if a message arrives meanwhile.
- **Nothing from others reaches the display as a command.** Control characters become spaces, and characters that the display does not have become `?`.
- **Names come only from the user's own address book.** Nobody can choose what they are called on somebody else's screen.
- **If something does not work, the screen says so**: the ESP32-C3 does not answer, or the memory takes nothing.

## Sound

**Two short notes tell that a message has arrived**, from the same people for whom the display makes light, and as rarely.

- **`S`** under *This Terminal* sets the loudness: medium, loud, off, quiet. Each press lets it be heard, and it is remembered.
- **It stays silent for whoever is writing with that person**: their conversation is on the display, and a key was pressed within the last 15 seconds.
- **Many messages at once ring once.** The next sound comes after ten seconds at the earliest.
- **It also rings while an application has the screen.**

## Going dark

The display and its light take more than half of what the Terminal uses, so both go off when nobody is there, and
the light under the keys with them.

- **After two minutes without a key**, or ten with the cable in. For the last ten seconds the display is dim. A key pressed then does what it always does.
- **Any key makes light, and does nothing else**: whoever pressed it could not see what it would do. The display is back after 0.2 s.
- **A short press of the button** at the left makes light, too, or makes dark at once.
- **A message makes light for half a minute.** It counts as unread until a key is pressed, even if its conversation is on the display. If a conversation already has unread messages, the next ones make light only once every ten minutes.
- **Strangers make light and sound only once every ten minutes**, all together, and each time it takes twice as long, up to 160 minutes, until somebody presses a key. Otherwise anybody could empty the battery. But one of them may need help, so they are not ignored.
- **Whoever is in the address book is no stranger**, even if the radio part has hardly heard of them.
- **Messages for applications** do not make light.
- **Everything else goes on**: messages are stored, and applications run.

## Text

Texts are UTF-8 ([`protocol.md`](protocol.md)). The display shows one byte for each
character, in ISO 8859-9: the letters of Turkish, English, German, French, Spanish and
others in Western Europe. Greek, Cyrillic and Arabic arrive intact and show as `?`.

The RA8875 has a font, but it is not used. Its letters are 8 by 16 dots, with capitals of some
1.3 mm on this display, and the six Turkish letters `ğ Ğ ı İ ş Ş` are not in it. Ours is
["10x20" of the X Window System](../firmware/src/display/font.h), which is in the public domain. Its capitals are
13 dots high, about 1.7 mm. The 25 rows leave 19 dots for each, so the ring of `Å` lost one.

## The driver

[`firmware/src/display`](../firmware/src/display/display.h) sends one bit for each dot, and the RA8875 makes the two
colours of the text from it (data sheet, BTE "Color Expansion"). The whole screen is 50 KB, some 60 ms at
6.75 MHz without the pauses between the transfers; one line takes a twenty-fifth of that.

- **The light goes on last**, so nobody sees what happens to be in the display's memory at first.
- **If the display loses its settings**, after a disturbance or a short power failure, the driver can tell. Then it starts the display again and everything is drawn anew.
- **Asleep it takes 0.32 mA** instead of 20 to 50 (data sheet, without the backlight). It is started anew afterwards, as it may have forgotten everything. That is also right if the processor was restarted meanwhile and does not know that the display sleeps.
- **If the display hangs or its cable is off**, the driver gives up after a limited wait, and the Terminal goes on without it.

**To be tried on the hardware:** whether the RA8875 takes a row of 100 bytes in one go at 6.75 MHz. The data sheet
does not say how much it can hold back, and the driver only asks between the rows.

## What it costs

22 KB of flash, some 4 KB of that texts, and 1.6 KB of RAM, besides Forth. The driver with its font takes another
3.8 KB. There is no copy of the
screen in RAM, because the display has one. So nothing can be read back from it: the
interface draws from what is stored. The test compares the display after every key with
one drawn anew.

## Open

- **All texts are in English.** A second language needs some 5 KB of flash, which is not there, or room for the texts in the flash chip.
- **The clock** is set to local time and knows nothing of summer time.
- **Applications from others** over the network, and starting one when the Terminal starts.
- **Whoever is a stranger** cannot be blocked. Their messages can only be deleted.

---

Last updated: 2027 — REV 0.2
