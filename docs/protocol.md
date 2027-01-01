# GRIDNET — Communication Protocol Stack

## Overview

GRIDNET uses a custom lightweight protocol designed for low-bandwidth, high-latency powerline communication. Every device is both a node and a repeater.

## Physical Layer

| Parameter | Value |
|---|---|
| Technology | PLC (Powerline Communication) |
| Chip | ST7580 (STMicroelectronics) |
| Standard | CENELEC EN50065, band B (A-band is utility-only, see [`electrical-safety.md`](electrical-safety.md)) |
| Frequency | 110 kHz, some 19 kHz wide. Why not the band C: [`electrical-safety.md`](electrical-safety.md) |
| Modulation | B-PSK with error correction (`TX_GAIN` 18) |
| Data rate | 4800 bit/s: 251 bytes take 0.43 s, and 0.05 more to get into the modem and out of it. The figures for airtime in these documents still assume 2400 |
| Second interface | ESP32-C3 Wi-Fi 2.4GHz mesh — not a fallback, see [`channels.md`](channels.md) |

## Packet Format

```
[AA AA AA] [55] [LEN 2B] [SRC 4B] [DST 4B] [NEXT 4B] [SEQ 4B] [TYPE 1B] [PAYLOAD] [SIG 64B?] [CRC16 2B]
 preamble   sync   len    source    dest    next hop    seq      type       data    if SIGNED  checksum
```

- Header and CRC: 21 bytes, 25 on air with preamble and sync
- **On the powerline** the ST7580 has a preamble, a sync word and a length of its own: it is given `LEN` to `CRC16`, and `AA AA AA 55` is not sent
- `LEN` to `CRC16` is at most **251 bytes**, so the maximum payload is **230 bytes, or 166 if signed**
- Multi-byte fields are big-endian
- `CRC16` is CRC-16/CCITT-FALSE (polynomial `0x1021`, initial value `0xFFFF`, not reflected, no final XOR) over `LEN` up to but not including itself
- A packet whose `LEN` does not match its size, or whose type is unknown, is dropped
- If `TYPE` bit 7 is set, a 64-byte Ed25519 signature sits between payload and CRC. `LEN` does not count it, `CRC16` covers it
- Broadcast address: `FF.FF.FF.FF`

A `GAME_STATE` with payload `HI` from 01.03.07.12 to 01.03.07.15 by way of
01.03.07.14, `SEQ` 258, from `LEN` to `CRC16`:

```
00 02 01 03 07 0C 01 03 07 0F 01 03 07 0E 00 00 01 02 11 48 49 B3 41
```

### Why 251 bytes

The limit used to be 256 bytes of payload, up to 341 from `LEN` to `CRC16`. The
powerline modem cannot carry that. An ST7580 accepts 254 bytes for a frame, or
250 if frequency and gain are given with each one, and hands at most **251** to
the receiving host (ST UM0932, tables 35 and 39). Splitting packets was the
alternative. Every lost piece would cost the whole packet, on the channel where
losses are likeliest, and nothing here needs more than 230 bytes. The mesh keeps
the same limit, since any packet may have to cross a powerline.

A sender that uses the per-frame settings has to leave out one of them for
packets of 251 bytes, or keep them in the modem's configuration instead.

### Preamble and sync belong to the link

Over Wi-Fi there are neither, and no `CRC16`: a frame holds the packet from `LEN` to the signature,
because Wi-Fi has a CRC-32 of its own and an ESP-NOW frame ends at 250 bytes. The receiver adds it again.

On the powerline the modem produces them. Its own frame starts with a
programmable preamble of 2–5 bytes `AA` and a unique word, and adds one length
byte, so the driver hands it `LEN` to `CRC16` and nothing else. Airtime figures
in these documents count 4 bytes for this; the real number depends on the
configuration by a few bytes.

On a plain byte stream, such as the UART to the ESP32-C3, `AA AA AA 55` precedes
each packet as shown. A receiver that finds no valid packet there searches again
from the next byte, because the real one may have begun inside.

### `NEXT` — who acts on this hop

`SRC` and `DST` never change. `NEXT` is rewritten each time the packet is
transmitted: `DST` itself if it is in earshot, the neighbour that should
forward it if not, `FF.FF.FF.FF` for a flood. A node ignores a packet whose
`NEXT` is somebody else, unless it is the `DST`. See [`routing.md`](routing.md) R8.
On a `BROADCAST` the field carries a digest of whom the transmitter can hear
instead (R9).

### `SEQ` is 4 bytes

`SEQ` was 2 bytes through REV 0.5, sized for duplicate suppression during
flooding — a window measured in seconds. It is not big enough for anything
that outlives that window:

| Send rate | 16-bit wrap | 32-bit wrap |
|---|---|---|
| 5 packets/s (the Forth app rate limit) | 3.6 hours | 27 years |
| 10 packets/min | 4.6 days | 817 years |

**Store-and-forward retains messages for 7 days.** At any plausible send
rate a stored message outlives the counter that identifies it, so its `SEQ`
may have been reused before it is delivered. That breaks ordering and makes
replay indistinguishable from a legitimate retransmission — a correctness
problem before it is a security one.

At 32 bits the counter does not wrap in the life of the hardware. The cost
is two bytes: a signed short message goes from 410.0 ms to 416.7 ms on air
(+1.6%), and network-wide beacon load from 1.844% to 1.889%.

`SEQ` must be **persisted across reboots**, or a reboot resets the counter
and reopens replay. Writing it on every packet would wear the flash
(W25Q64, ~100k cycles), so the implementation should persist a high-water
mark ahead of the current value — `current + 1000` — and resume from it on
boot. The 32-bit space makes the discarded interval irrelevant.

### `TYPE` bit allocation

```
TYPE byte:  [7] SIGNED   [6] RELAYED   [5:0] type code (0x00-0x3F)
```

Codes occupy `0x01`–`0x12`, so six bits are sufficient and the two flags
cost no bytes. Bit 7 is defined in [`threat-model.md`](threat-model.md),
bit 6 in [`routing.md`](routing.md). A relay sets bit 6 on the copy it
transmits and rewrites `NEXT`, so a signature covers neither.

In an unsigned packet `SRC` is whatever the sender typed. In a signed one it is
checked against the key that address has always had — see "Security" below.

## Addressing

Hierarchical 4-byte address — no central registry required:

```
[CITY 1B] [DISTRICT 1B] [BUILDING 1B] [UNIT 1B]
   01           03            07           12      →  01.03.07.12
```

Addresses are self-assigned, and two nodes can pick the same one. A node that
gets another address introduces itself again. Both notice:
a joining node broadcasts its key, the node already there finds its address
signed for by somebody else and answers with its own, and everyone else keeps
the key they saw first and reports the conflict. Nothing resolves it
automatically; one of the two has to choose another address.

A Terminal and its Adapter are two nodes with two addresses. By convention
`UNIT` is 1–127 for a Terminal, and its first Adapter has the same number plus 128.
The Adapter gets its address when the two are paired ([`pairing.md`](pairing.md)).

## Message Types

| Type | Code | Description |
|---|---|---|
| MSG | `0x01` | Standard message, encrypted, up to 214 bytes of text, 150 if also signed |
| ACK | `0x02` | Delivery acknowledgement: the 4-byte `SEQ` received. Encrypted (20 bytes) and signed if what it acknowledges was |
| BROADCAST | `0x03` | Emergency broadcast, all nodes, always signed. Payload: the sender's 32-byte public key, then up to 134 bytes of text. Never acknowledged, never retried. Without a text it only says that its sender is there, see below |
| ROUTE | `0x04` | Routing table update, always signed |
| IDENT | `0x05` | A node's 32-byte Ed25519 public key, signed with it |
| IDENT_REQ | `0x06` | Asks `DST` for its `IDENT`; no payload, unsigned |
| BEACON | `0x07` | "I am here" from a node with nothing else to say; no payload, always signed |
| APP_DATA | `0x10` | Forth application data, encrypted |
| GAME_STATE | `0x11` | Game state packet |
| GAME_ACTION | `0x12` | Game action packet |

## Mesh Routing

- One-hop neighbours are learned per interface by listening: a signed packet with `RELAYED` clear came from the station that signed it. A node that has sent nothing signed for 300 s sends a `BEACON`
- Remote destinations are learned from `ROUTE`, see below
- Known destination: sent by the cheapest path, naming the next hop in `NEXT`; only that node forwards it
- Unknown destination, or a routed attempt that got no `ACK`: flooded on every interface. On the mesh everyone repeats a flood once ([`routing.md`](routing.md) R10). A node on several interfaces carries it across after a random delay of up to 0.5 s, unless it hears another node do it first
- Broadcast: every node repeats it once on each interface after a random delay of up to 5 s, unless it has by then heard three copies there from nodes that hear exactly whom it hears
- Presence: a Terminal sends a `BROADCAST` without a text 1–11 minutes after it starts and then every 180–190 minutes, without an Adapter only every fourth time. It is relayed like any other, but not shown to anybody. It makes the Terminal known before it has to call for help ([`threat-model.md`](threat-model.md) D9)
- Store-and-forward: if the destination is unreachable, the sender keeps the message for up to 7 days, across reboots. At most 32 messages wait at a time; the next is refused, and the user told
- Retries: four after 30 s each, then after 1, 2, 4, 8 and from there on every 16 minutes, each plus up to 10% random. A signed packet from the destination, an `ACK` from it or a new route to it starts the schedule over, with the first attempt within 5 s but not less than 30 s after the last
- Every device forwards for others automatically. A message received twice is acknowledged twice and shown once
- On the powerline a station asks its modem before each packet whether the line is free. After anything heard, sent, or found in the way it waits 20 ms and a random part of 0.6 s more; after a silence, a random part of 0.2 s. With eight stations that always have something to send, 81% of packets of 100 bytes get through undamaged, and 53% of the longest

### ROUTE Packet (since REV 0.7)

A distance-vector advertisement, broadcast to one hop and never relayed. The
reasoning behind every rule is in [`routing.md`](routing.md); this is what an
implementation has to do. The reference is
[`tools/protocol-sim`](../tools/protocol-sim/), and
[`firmware/src/router`](../firmware/src/router/) does the same in C.

```c
// The payload of a ROUTE packet is a bare array of these — nothing else.
typedef struct {
    uint8_t  address[4];    // Destination address
    uint8_t  cost;          // From the advertiser to it: 0-63, or 64 = unreachable
} RouteEntry;               // 5 bytes per entry — 33 entries fit in one signed packet
```

- **Cost** accumulates: a PLC hop adds 4, a mesh hop adds 1, and 64 is infinity ([`channels.md`](channels.md) C4). The receiver adds the cost of the interface it heard the packet on.
- **What to advertise**, separately on each interface: every destination reachable through *another* interface, unless it is directly audible on this one. Nothing learned on an interface is advertised back onto it. With nothing to say, nothing is sent.
- **When:** changed entries 1–5 s (random) after the change, at most once per 30 s per interface; everything every 600 s plus up to 10% random.
- **On receipt:** take a cheaper route from anyone, and any cost, better or worse, from the current next hop. Ignore entries for this device's own address and for anything directly audible at no greater cost.
- **Losing a destination:** advertise it once at 64, and again in the next periodic update.
- **Hearing 64:** drop the route if the sender was its next hop. A node that hears the destination directly, or reaches it through another interface, answers with its own cost after the usual delay, unless someone answers first at equal or lower cost. It then keeps that destination in its periodic updates for 1990 s.
- **Asking:** a node with an undelivered message, or an `ACK` to send, and no path sends the destination at 64, at most once per 600 s per destination.
- **Expiry:** a neighbour after 1000 s of silence, with every route through it; a route after 1990 s without refresh.

On a single segment, where every node hears every other and none has a second
interface to somewhere else, no `ROUTE` packet is ever sent. Twenty silent nodes spend 1.9% of a 2.4 kbps channel, against
13.2% for the REV 0.5 scheme that re-broadcast full tables every 60 s.

## Text

The text of a `MSG` or `BROADCAST` is UTF-8, without a zero at the end. Its length
counts bytes: `ş` is two. A receiver must cope with anything, and must not pass control
characters on to its display.

## Channel Selection

> ⚠️ **The priority table this section used to carry is withdrawn.** It
> ranked PLC first and the Wi-Fi mesh second, to be used when the "line
> [is] damaged or PLC failed". That is the wrong model: the two channels
> reach different sets of nodes, and neither set contains the other. See
> [`channels.md`](channels.md).

PLC reaches **electrical** neighbours — the same distribution segment, and
in practice the same phase. The mesh reaches **physical** neighbours —
adjacent flats, through walls. A node on another phase in the same building
is often unreachable by PLC and one mesh hop away, which is precisely the
case a fallback model handles worst.

So there is no ranking and no "line damaged" state to detect. An adapter has two
routing interfaces to others, `PLC` and `MESH`, discovers neighbours independently on
each ([`routing.md`](routing.md)), and chooses per destination by metric. A
PLC path that stops working simply stops being advertised, and the mesh path
wins on its own.

During a grid outage the Terminals make up the mesh themselves, and the adapters are silent.

## Operation During a Grid Outage

The adapter's power supply runs from mains, so PLC stops with it.

**The Terminal carries on alone.** It holds the address, the key and all messages, and when it no longer hears its adapter it joins the mesh itself ([`channels.md`](channels.md) C5). Nobody has to do anything.

**The powerline comes back with the mains, not before.** Earlier revisions let a USB-C cable from the Terminal power the adapter. That connector is gone: it was a conductor from inside a mains device to somebody's hand ([`electrical-safety.md`](electrical-safety.md) REV 1.0). Places that radio does not reach are cut off for that time.

Earlier revisions specified a 24V "inverter mode" and an inverter master election protocol here. Both were removed: the adapter had no power source during an outage and so could never have run an inverter, and a 24V injection sits 5-24x outside EN 50065-1's signal limits. See [`plc-adapter-power.md`](plc-adapter-power.md) for the analysis and [`electrical-safety.md`](electrical-safety.md) REV 0.6 for the compliance correction.

## Electrical Safety

- **Signal level:** bounded by EN 50065-1. The ST7580 can deliver 4.95 Vrms, but the limit appears to be 1.26 Vrms, so the driver turns it down to about 0.76 with `TX_GAIN`. See [`electrical-safety.md`](electrical-safety.md).
- **Nothing is injected onto the wire** — GRIDNET signals, it does not energise.
- **Frequency:** consumer electronics naturally filter the CENELEC band.
- **Band allocation:** A-band (9–95 kHz) is for electricity suppliers; general equipment belongs in 95–148.5 kHz. GRIDNET uses B (95–125 kHz) only: C (125–140 kHz) wants an access protocol that the ST7580 cannot do, and D (140–148.5 kHz) is reserved for alarm and security systems. What remains open is the measurement — harmonic suppression is inherently tighter in B than in the A band, and no EN 50065-1 conformance claim is justified before a conducted-emission sweep on a prototype.
- **Galvanic isolation:** the ST7580 reaches the line only through the coupling transformer. People are protected by the adapter's closed case, which has no connector.

## Forth Application Protocol

Forth applications communicate using TYPE `0x10` packets, sealed like a `MSG`:

```c
typedef struct {
    uint8_t  app[8];        // name of the application, filled up with zeros
    uint8_t  text[206];     // or less: the packet says how much
} AppPacket;                // at most 214 bytes, what a sealed packet has room for
```

The name is that of the file, `SHOP` for `shop.fth`: 1 to 8 of `A`–`Z`, `0`–`9` and
`-`. A message goes to the application of the same name at the other end. The
Terminal adds and removes the name, so an application can neither read nor send
messages in the name of another **on its own device**. Two different applications
with the same name do get each other's messages; there is no registry of names.
Names that begin with a zero are reserved, for sending applications themselves.

A broadcast from an application is an ordinary `BROADCAST`: text for people, shown
to all neighbours like any other. Applications do not receive it.

There was an `msg_type` of one byte before the text. It meant nothing to the
network, so an application that needs one begins its text with it.

Security constraints enforced by the VM sandbox:

- Source address locked — an app cannot spoof the sender **of its own device**
- Rate limit: 5 packets/second per application
- Max message size: 206 bytes, 134 for a broadcast
- Broadcast requires an explicit permission flag
- Filesystem isolation: each app can only access its own directory

## Security

The constraints above are sandbox rules. They bound what a Forth application
can do on the device running it. What protects the network is in
[`threat-model.md`](threat-model.md), which gives the reasoning; in short, and
in the simulator only:

- Each node has an Ed25519 key. An address is pinned to the first key it is seen with, and a different one later is refused and reported.
- `ROUTE`, `BEACON`, `BROADCAST` and `IDENT` are signed or dropped. `MSG` and `APP_DATA` are encrypted to their recipient, which also proves who sent them. They can be signed as well.
- A signature covers `LEN`, `SRC`, `DST`, `SEQ`, `TYPE` with bit 6 clear, and the payload. Not `NEXT`.
- Signed packets are accepted once: within a window of 256 numbers, or for messages, once in seven days.

**What is not protected:**

- **Who writes to whom, when and how much.** Only the contents are encrypted. `BROADCAST` and `GAME_*` are in the clear.
- **Old messages, if a key leaks.** Whoever recorded them can then read them.
- **A signed route can still be a lie.** It says who claims to know the way, not that there is one.
- **First contact.** Whoever is heard first under an address owns it on that device, until people compare fingerprints.
- **Flooding by the patient.** Strangers share one small allowance of other nodes' airtime, but a key that has been around for some three days gets its own.

---

Last updated: 2026 — REV 0.15
