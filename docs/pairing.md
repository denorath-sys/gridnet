# GRIDNET — Pairing a Terminal with its Adapter

**REV 0.1**

A Terminal and its Adapter are two nodes with a private link between them
([`channels.md`](channels.md) C5). This is how they come to have one: how the
Terminal finds the right Adapter among twenty in the building, how the Adapter
knows whom to serve, and what keeps everybody else off the link.

Implemented in [`tools/protocol-sim`](../tools/protocol-sim/) and in C in
[`firmware/src/pairing`](../firmware/src/pairing/). Neither has run on hardware.

## What the user does

1. Plug the Adapter in. If it was in already, unplug it, wait until its green light is out, and plug it in again.
2. On the Terminal, choose "pair". It lists the Adapters that answer, strongest signal first. Take the first.
3. The Adapter's **blue light flashes a code**: four digits from 1 to 6, each as that many flashes, a pause between digits and a longer one before it starts over. If it does not flash, that was a neighbour's: take the next.
4. Type the four digits.

If somebody is paired with it already, the Terminal asks whether they keep their
access. "No" is for a used Adapter and for a lost Terminal.

## Why like this

**The Adapter has no button and no screen**, and this needs neither. It has one
light that firmware controls, and it can be unplugged. So whoever can do both, unplug it and
see it, may pair with it. That is the same rule as everywhere else here: the
trust anchor is physical ([`threat-model.md`](threat-model.md)).

| Considered | Why not |
|---|---|
| Whoever comes first owns it | After a power cut every Adapter in the street is up for grabs by radio |
| A code printed on the case | Needs a different one in each unit at manufacture, and people who build their own have no label. Anybody who has seen it once knows it for good |
| A button | Another part, another hole in a mains enclosure, and it says only that *somebody* pressed it, not that *this* Terminal is meant |
| Over a cable | The Adapter has no connector, so that nothing leaves its case |

**The code is never sent.** 1,296 codes are tried in no time by anybody who has
recorded something to try them on. [CPace](https://datatracker.ietf.org/doc/draft-irtf-cfrg-cpace/)
(X25519, SHA-512) turns the code into a strong common key only if both sides have
used the same one, and leaves nothing to try others on. What remains is guessing
live, one guess for each code shown.

## The rules

- The Adapter answers for **5 minutes** after it gets power, and for **5 tries**. A successful pairing gives its try back.
- Each code is good for **one try** and for 2 minutes.
- The first wrong answer ends an attempt on the Terminal too, or somebody posing as the Adapter could guess on.
- Everything is repeated every second until answered, ten times. Frames that come twice get the same answer twice.

So somebody within radio reach has a chance of 5 in 1,296, or 0.4%, each time the
Adapter gets power. Success would let them use it and lock its owner out of
it, which the owner notices and undoes by pairing again. They would not get
the owner's key or messages, because those are in the Terminal.

## What each side has afterwards

| | Terminal | Adapter |
|---|---|---|
| Of the other | address and public key | address and public key |
| Wi-Fi | network name and passphrase | the same |
| Its own address | had one | **gets it here**: the Terminal's with `UNIT` + 128. A second, third and fourth Adapter of the same Terminal get 32 more each, going around at 256 to 128 |

- **They know each other's keys from the start.** There is no first contact that somebody else could get in on (D1), and both are acquaintances at once instead of after some three days (D9). So the Adapter forwards for its own Terminal on that Terminal's own allowance, not on the one all strangers share.
- **The link is an encrypted Wi-Fi network of its own.** The passphrase is 128 random bits from the Adapter, in hexadecimal. The name is `GRIDNET-` and 8 digits from the hash of the Adapter's key.
- **Several Terminals can share an Adapter**, for instance a family's. They all have the same passphrase, so taking it away from one means a new one for all: that is what "no" to the question above does.
- **A Terminal remembers 4 Adapters**, for example at home and at work, and uses whichever it hears.
- **When it shows no code, the blue light is on while a Terminal uses the Adapter.**
- **An Adapter that has not been paired has no address and takes no part in the network.**

Both sides store this before they say that it worked. If power fails in between,
pairing again puts it right.

## Frames

Broadcast over ESP-NOW on the channel all Adapters share. They are not GRIDNET
packets, because an Adapter may not have an address yet. They begin with `GNP1`,
and a packet's first byte is always 0.

```
[47 4E 50 31] [KIND 1B] [...]
```

| Kind | From | Contents |
|---|---|---|
| 1 `SEEK` | Terminal | – |
| 2 `HERE` | Adapter | `ID` 8B, random for each start; paired already 1B |
| 3 `ASK` | Terminal | `ID`, `Na` 16B random |
| 4 `SHOWING` | Adapter | `Na`, `Nb` 16B random. The light is flashing |
| 5 `TRY` | Terminal | `Nb`, `Ya` 32B |
| 6 `ANSWER` | Adapter | `Nb`, `Yb` 32B, sealed: nothing |
| 7 `CLAIM` | Terminal | `Nb`, sealed: 1B with bit 0 for others out and bits 1–2 for the number of the Adapter, 0–3; address 4B, key 32B |
| 8 `GRANT` | Adapter | `Nb`, sealed: address 4B, key 32B, Wi-Fi key 16B |

- **CPace**, initiator the Terminal: `PRS` is the four digits as bytes 1–6, `CI` is `"gridnet pairing v1" ‖ ID`, `sid` is `Na ‖ Nb`, `ADa` and `ADb` are empty.
- **Keys:** SHA-512 of `"gridnet pairing v1" ‖ ISK`. The first half is for what the Terminal seals, the second for the Adapter.
- **Sealed** is ChaCha20-Poly1305 with a 16-byte tag. The nonce is 0, or 1 for `GRANT`, in the first of 12 bytes. Everything before the sealed part is covered.

Addresses and keys are never sent in the clear. An onlooker sees that somebody is
pairing.

## What it costs

The Adapter needs 5.2 million instructions once the code has been typed, at least 32 ms at
160 MHz, and 1.8 KB of stack. The code is 5.4 KB, and a Terminal needs 336 bytes of RAM for it,
an Adapter 368.

## Not defended

- **Disturbing it.** Anybody near can use up the five tries, or keep asking for new codes. Unplug it and try again, or do it later. This is the same as jamming.
- **Whoever can see the light** through a window, in the two minutes in which it flashes.
- **Whoever can unplug it.** They could carry it off as well.

## Open

- **How long the supercapacitor keeps the Adapter running after it is unplugged.** It should be some 5 seconds. The green light is on the same supply, so it tells; this has not been measured.
- **Whether Wi-Fi does what we expect of it.** The driver is written and has not run on a board.

---

Last updated: 2026 — REV 0.1
