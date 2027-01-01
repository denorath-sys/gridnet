# GRIDNET — Between the two processors of a Terminal

**REV 0.2**

The GD32VF103 has the screen, the keyboard and the user's archive. The ESP32-C3
has the node: the keys, the radio, and every message until it has been fetched.
This is what they say to each other over the UART between them (`USART1`,
115200 baud, 8N1, no flow control).

Implemented in C in [`firmware/src/console`](../firmware/src/console/):
`console.c` for the ESP32-C3, `screen.c` for the GD32VF103, `wire.c` for both.
Not run on hardware. An Adapter has no second processor and needs none of it.

## The rules

- **The GD32VF103 asks, the ESP32-C3 answers.** One question at a time. Without an answer it asks the same again after 500 ms, with the same number, and goes on until there is one. After six tries (3 s) the user is told that the radio does not respond.
- **The same number again gets the same answer again**, and nothing is done twice. The ESP32-C3 keeps its last answer for that.
- **What nobody asked for is only a hint.** `NEWS` says what there is to ask about, at once and then every second until it has been asked. Losing one loses nothing. The exception is `LIVE`: a move in a game, or a broadcast that there was no room for; and `KEY`, as somebody who sees that a letter is missing types it again.
- **After a reboot of either side** comes `HELLO`. Whoever has not been greeted answers every question with `WHO`.

**Why not let the ESP32-C3 just send what arrives?** The GD32VF103 may be
drawing, writing to flash or rebooting. Whatever it has not stored would be lost
after the sender has been told that it was delivered.

## Frames

```
00  COBS( [KIND 1B] [NUMBER 1B] [...] [CRC16 2B] )  00
```

COBS replaces every zero, so zeros occur only at the two ends. Whatever came
before, a receiver is in step again with the next one. That also covers what the
boot ROM of the ESP32-C3 prints on this very UART. The CRC is the one of
[`protocol.md`](protocol.md), over `KIND` up to itself. `KIND` to before the CRC is
2 to 252 bytes. Integers are big-endian.

An answer has the `KIND` of the question plus `0x80`, its `NUMBER`, and a status.
Numbers run from 1 to 255 and over again. `HELLO`, `NEWS`, `LIVE` and `KEY` have 0.

```
00 02 01 04 01 EB 8D 00                                → HELLO, version 1
00 02 81 01 04 01 3F 6D 00                             ← OK, version 1
00 03 05 01 01 01 01 06 01 03 07 0F 01 05 48 49 73 18 00   → SEND "HI" to 01.03.07.15
00 03 85 01 01 01 01 04 11 64 20 00                    ← OK, it has SEQ 17
00 02 40 04 04 91 B5 00                                ← NEWS: an outcome
00 05 07 02 A4 DA 00                                   → OUTCOME
```

| | Asks | With | Answer after the status |
|---|---|---|---|
| `01` | `HELLO` | version | version |
| `02` | `STATUS` | – | address 4B; for powerline, mesh and link: 0 none, 1 down, 2 up, and neighbours; messages waiting for an `ACK`; messages to fetch; Adapters paired with |
| `03` | `NEXT` | id 4B | the first message after that one: id 4B, `SRC`, `SEQ`, `TYPE`, trust, acquainted yes/no, hours it has been there 2B, text |
| `04` | `REMOVE` | id 4B | – |
| `05` | `SEND` | highest `SEQ` known 4B, `DST`, `TYPE`, signed yes/no, text | `SEQ` 4B |
| `06` | `CALL_ALL` | text | – |
| `07` | `OUTCOME` | – | `SEQ` 4B, acknowledged (1) or given up (0) |
| `08` | `TOLD` | `SEQ` 4B | – |
| `09` | `PEER` | address 4B | cost (0: no known way), interface, acquainted, in conflict, fingerprint 12B if its key is known |
| `0A` | `CONFLICT` | index | address 4B, known fingerprint 12B, offered fingerprint 12B, offered key 32B |
| `0B` | `ACCEPT` | address 4B, key 32B | – |
| `0C` | `SET_ADDRESS` | address 4B | – |
| `10` | `PAIR_SEEK` | – | – |
| `11` | `PAIR_CHOOSE` | id 8B, others out yes/no | – |
| `12` | `PAIR_ENTER` | four ASCII digits | – |
| `13` | `PAIR_STOP` | – | – |
| `14` | `PAIR_STATE` | – | step; for up to 8 Adapters, strongest first: id 8B, paired already, dBm |
| `18` | `KEYS_SEEK` | – | – |
| `19` | `KEYS_CHOOSE` | id 8B | – |
| `1A` | `KEYS_STOP` | – | – |
| `1B` | `KEYS_FORGET` | – | – |
| `1C` | `KEYS_STATE` | – | step; code 4B, or 0; for up to 8 Bluetooth keyboards, strongest first: id 8B, 0, dBm |
| `40` | `NEWS` | set of: 1 rebooted, 2 mail, 4 outcome, 8 conflict, 16 pairing, 32 status, 64 Bluetooth keyboard | |
| `41` | `LIVE` | `SRC`, `TYPE`, trust, text | |
| `42` | `KEY` | what was typed on the Bluetooth keyboard, a character or a key of `ui.h`, 2B; 1 if it is only still down | |

| Status | |
|---|---|
| 0 `OK` | |
| 1 `NONE` | there is none, or no more. Ends what `NEWS` said about it |
| 2 `WHO` | `HELLO` first |
| 3 `BAD` | not understood, or not possible now |
| 4 `TOO_LONG` | |
| 5 `FULL` | 32 messages are waiting for an `ACK` or for `TOLD` |
| 6 `FAILED` | could not be stored |
| 7 `NO_ADDRESS` | `SET_ADDRESS` first |

Steps of pairing: 0 idle, 1 seeking, 2 asking the chosen one, 3 its light is
flashing, 4 checking the code, 5 done, 6 wrong code, 7 no answer, 8 could not be
stored. See [`pairing.md`](pairing.md).

Steps of the Bluetooth keyboard: 0 there is none, 1 it is not connected, 2 it is, 3 seeking, 4 asking the chosen one, 5 the code is to
be typed on it, 6 no answer, a wrong code, or it does not take one, 7 it has no keys that we understand, 8 could not be stored. Seeking ends
after three minutes, pairing after 90 s.

## Nothing lost, nothing twice

Either side can lose power between any two steps. Three rules for the GD32VF103:

1. **A message that arrives:** fetch it, store it, and only then `REMOVE` it. If it comes again with the same id, `SRC` and `SEQ`, it is stored already: just remove it.
2. **A message to send:** store it, `SEND` it, store the `SEQ` it got. After a reboot, send those without a `SEQ` again before anything else.
3. **What became of it:** ask for `OUTCOME`, store it, and only then say `TOLD`.

For 2, `SEND` says which `SEQ` is the highest that the GD32VF103 has stored. If the
ESP32-C3 has the same message with a higher one, it is that message: it was taken,
and the answer got lost. It then answers with that number and sends nothing.

For 3, the ESP32-C3 keeps a message in its flash until `TOLD`. If it reboots before,
it sends the message again under the same `SEQ`. The recipient knows it and
acknowledges it again.

[`src/archive/post.c`](../firmware/src/archive/post.h) does all of this on the
GD32VF103. **The order in rule 2 matters.** Its first version asked for outcomes
before it sent what had no `SEQ`, and then a message could arrive twice: the ESP32-C3
had it already, its outcome meant nothing to the archive and was confirmed, and it
was sent again as a new one. And the highest `SEQ` must be stored on its own, for the
message that had it can be deleted.

Writing the test for this found two mistakes elsewhere:

- **A message could arrive twice** if the recipient lost power after keeping it and before noting its number, and the GD32VF103 then fetched it before the sender tried again. `gn_inbox_resume()` now makes up for the number at boot.
- **A node with a new address did not introduce itself**, because it had done so under the old one. So nobody noticed if the address was taken. `SET_ADDRESS` now makes it start over.

**A broadcast can go out twice** if the ESP32-C3 reboots between sending it and
answering. That is better than not at all.

## Addresses and keys

**A new Terminal has the address 0.0.0.0** and a key it made itself. The node does
not run until the user has chosen an address. `SET_ADDRESS` stores it, and the
ESP32-C3 reboots. The key stays the same. After changing the address, pair with
the Adapter again.

**The private key never crosses the UART.** There is no question for it.

**A fingerprint** is what two people compare to know that they have each other's
right key:

```
01.03.07.12   9876 6876 2692 4972 8061 6573
```

It is taken from SHA-512 of `"gridnet fingerprint v1"`, the address and the public
key: the first six pairs of bytes, each modulo 10,000. That is some 79 bits, too many
to make a key that fits. `PEER` with one's own address gives one's own.

**A conflict** ([`threat-model.md`](threat-model.md) D1) stays in the list until
`ACCEPT` or a reboot. Rejecting is not a question: the GD32VF103 remembers which key
it has asked about. If the address is one's own, somebody else uses it too, and one
of the two has to choose another.

## What it costs

| | Flash | RAM |
|---|---|---|
| ESP32-C3 | 5.8 KB | 1.3 KB |
| GD32VF103 | 3.0 KB | 0.5 KB |

The longest frame takes 22 ms. The ESP32-C3 answers after up to 30 ms of
cryptography, more if it has to erase flash.

## For the drivers

- **The GD32VF103 receives by interrupt** into a ring of 512 bytes. On the emulated board it loses none, not even while it stores a message. If it did, frames would be repeated, which is slow and not wrong.
- **The ESP32-C3's receive interrupt has to run from RAM.** Its 128-byte FIFO is full after 11 ms, and erasing a sector takes longer.
- **ESP-IDF must not log to this UART.**

## Waking the ESP32-C3

Linked to an Adapter, the ESP32-C3 sleeps when there is nothing to do, and then its UART hears nothing. Three rising edges on the line wake
the chip up, and what they were part of is lost. So:

- **The ESP32-C3 stays awake for 200 ms** after each byte it gets or sends.
- **If nothing was said for 100 ms, the GD32VF103 first sends eight zeros** and waits 10 ms. Each zero has one rising edge, and between frames zeros mean nothing.
- **If that goes wrong**, a question gets no answer and is repeated after 500 ms, like any other.

The GD32VF103 needs nothing like it: it slows down to 8 MHz in standby but goes on receiving. It changes its clock only after 2 ms without a
byte, as a byte that arrives meanwhile would be damaged.

## When the ESP32-C3 hangs

Since REV 0.9 of the Main Board the GD32VF103 can restart it: `PB8`, open drain, low for at least 10 ms ([`hardware/pcb/main-board/README.md`](../hardware/pcb/main-board/README.md)). Since REV 1.1 it can also hold `IO9` low with `PB9`, open drain, during that restart; the ESP32-C3 then starts its own loader instead of the firmware. A restart loses nothing that was confirmed, because the storage survives a power cut at any moment, and the screen side starts again with the next `HELLO`.

[`firmware/src/machine`](../firmware/src/machine/machine.h) does it:

- It asks for the state every 30 s if there is nothing else to ask. Otherwise a hang would only be noticed when the user writes.
- It pulls the line for 20 ms, and never less than 12, when the screen side reports silence (`silent()` in `screen.h`).
- If the silence goes on, it waits longer before each further pull: 10 s, 20 s, 40 s, up to 11 minutes. A module that never gets to finish starting is worse than a silent one.
- Not while new firmware is being written to the ESP32-C3. It is silent then too.

## Open

- **`PB9`** is not used yet.
- **Forgetting an Adapter, or an address book entry's key**, is not possible yet.

---

Last updated: 2027 — REV 0.2
