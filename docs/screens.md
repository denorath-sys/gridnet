# GRIDNET — The Terminal's screens

**REV 0.1**

What the user sees and which keys do what. 80 by 25 characters, amber on black.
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

The RA8875's own font should have ISO 8859-1 (to be checked against its data sheet). The six Turkish letters `ğ Ğ ı İ ş Ş` that are not in it
have to be loaded into its memory for user-defined characters. That is for the driver to do.

## What it costs

16 KB of flash, a quarter of that texts, and 1.4 KB of RAM. There is no copy of the
screen in RAM, because the display has one. So nothing can be read back from it: the
interface draws from what is stored. The test compares the display after every key with
one drawn anew.

## Open

- **All texts are in English.** A second language needs some 4 KB of flash, which is not there, or room for the texts in the flash chip.
- **The clock** is set to local time and knows nothing of summer time.
- **Running applications**: a list of them, starting and stopping.
- **Whoever is a stranger** cannot be blocked. Their messages can only be deleted.

---

Last updated: 2026 — REV 0.1
