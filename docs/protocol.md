# GRIDNET — Communication Protocol Stack

## Overview

GRIDNET uses a custom lightweight protocol designed for low-bandwidth, high-latency powerline communication. Every device is both a node and a repeater.

## Physical Layer

| Parameter | Value |
|---|---|
| Technology | PLC (Powerline Communication) |
| Chip | ST7580 (STMicroelectronics) |
| Standard | CENELEC EN50065, bands B+C (A-band is utility-only, see [`electrical-safety.md`](electrical-safety.md)) |
| Frequency | 95–140 kHz — the ST7580 covers 9–148 kHz, but Board 1's coupling network is tuned for B+C and changing that means changing four component values ([`plc-coupling.md`](plc-coupling.md)) |
| Modulation | OFDM / FSK |
| Typical data rate | 2.4–9.6 kbps |
| Second interface | ESP32-C3 Wi-Fi 2.4GHz mesh — not a fallback, see [`channels.md`](channels.md) |

## Packet Format

```
[AA AA AA] [55] [LEN 2B] [SRC 4B] [DST 4B] [NEXT 4B] [SEQ 4B] [TYPE 1B] [PAYLOAD] [CRC16 2B]
 preamble   sync   len    source    dest    next hop    seq      type       data      checksum
```

- Header and CRC: 21 bytes, 25 on air with preamble and sync
- Maximum payload: 256 bytes
- Broadcast address: `FF.FF.FF.FF`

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

There is no authentication field. `SRC` is set by the sender and verified by
nothing — see "Security — What Is Not Protected" below before relying on it.

## Addressing

Hierarchical 4-byte address — no central registry required:

```
[CITY 1B] [DISTRICT 1B] [BUILDING 1B] [UNIT 1B]
   01           03            07           12      →  01.03.07.12
```

Addresses are self-assigned. **Duplicate addresses are not currently
detected.** Earlier revisions of this document attributed collision detection
to CSMA/CA; that is a media-access mechanism, which detects a busy channel and
has no view of addressing at all. Two nodes that both claim `01.03.07.12` will
each answer for it, and the distance-vector table below will oscillate between
them. A duplicate-address probe (claim-on-join, defend-on-conflict, in the
manner of ARP announcement or DHCP `ARPCHECK`) is unspecified work.

## Message Types

| Type | Code | Description |
|---|---|---|
| MSG | `0x01` | Standard message |
| ACK | `0x02` | Delivery acknowledgement |
| BROADCAST | `0x03` | Emergency broadcast, all nodes. Never acknowledged, never retried |
| ROUTE | `0x04` | Routing table update, always signed |
| BEACON | `0x07` | "I am here" from a node with nothing else to say; no payload, always signed |
| APP_DATA | `0x10` | Forth application data |
| GAME_STATE | `0x11` | Game state packet |
| GAME_ACTION | `0x12` | Game action packet |

## Mesh Routing

- One-hop neighbours are learned per interface by listening: any packet with `RELAYED` clear came from the station that sent it. A node silent for 300 s sends a `BEACON`
- Remote destinations are learned from `ROUTE`, see below
- Known destination: sent by the cheapest path, naming the next hop in `NEXT`; only that node forwards it
- Unknown destination, or a routed attempt that got no `ACK`: flooded on every interface. A node on two interfaces carries a flood across after a random delay of up to 0.5 s, unless it hears another node do it first
- Broadcast: every node repeats it once on each interface after a random delay of up to 5 s, unless it has by then heard three copies there from nodes that hear exactly whom it hears
- Store-and-forward: if destination is unreachable, message is stored for up to 7 days
- Every device forwards for others automatically. A message received twice is acknowledged twice and shown once
- CSMA/CA collision avoidance: listen before transmit, back off if channel busy

### ROUTE Packet (since REV 0.7)

A distance-vector advertisement, broadcast to one hop and never relayed. The
reasoning behind every rule is in [`routing.md`](routing.md); this is what an
implementation has to do. The reference is
[`tools/protocol-sim`](../tools/protocol-sim/), and no firmware exists.

```c
// The payload of a ROUTE packet is a bare array of these — nothing else.
typedef struct {
    uint8_t  address[4];    // Destination address
    uint8_t  cost;          // From the advertiser to it: 0-63, or 64 = unreachable
} RouteEntry;               // 5 bytes per entry — 51 entries fit in one 256-byte payload
```

- **Cost** accumulates: a PLC hop adds 4, a mesh hop adds 1, and 64 is infinity ([`channels.md`](channels.md) C4). The receiver adds the cost of the interface it heard the packet on.
- **What to advertise**, separately on each interface: every destination reachable through *another* interface, unless it is directly audible on this one. Nothing learned on an interface is advertised back onto it. With nothing to say, nothing is sent.
- **When:** changed entries 1–5 s (random) after the change, at most once per 30 s per interface; everything every 600 s plus up to 10% random.
- **On receipt:** take a cheaper route from anyone, and any cost, better or worse, from the current next hop. Ignore entries for this device's own address and for anything directly audible at no greater cost.
- **Losing a destination:** advertise it once at 64, and again in the next periodic update.
- **Hearing 64:** drop the route if the sender was its next hop. A node that hears the destination directly, or reaches it through another interface, answers with its own cost after the usual delay, unless someone answers first at equal or lower cost. It then keeps that destination in its periodic updates for 1990 s.
- **Asking:** a node with an undelivered message, or an `ACK` to send, and no path sends the destination at 64, at most once per 600 s per destination.
- **Expiry:** a neighbour after 1000 s of silence, with every route through it; a route after 1990 s without refresh.

On an ordinary segment, where every node hears every other, no `ROUTE` packet
is ever sent. Twenty silent nodes spend 1.9% of a 2.4 kbps channel, against
13.2% for the REV 0.5 scheme that re-broadcast full tables every 60 s.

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

So there is no ranking and no "line damaged" state to detect. A node has two
routing interfaces, `PLC` and `MESH`, discovers neighbours independently on
each ([`routing.md`](routing.md)), and chooses per destination by metric. A
PLC path that stops working simply stops being advertised, and the mesh path
wins on its own.

During a grid outage the adapter keeps using both; what changes is where it gets its power. See [`plc-adapter-power.md`](plc-adapter-power.md) — and note that on battery the mesh is between two and three orders of magnitude cheaper per bit than PLC, because its radio is already powered for the Terminal link.

## Operation During a Grid Outage

The wire remains a conductor whether or not the grid energises it, so PLC signalling continues to work. What stops is the adapter's own power supply, which runs from mains. During an outage each adapter is powered by its Terminal's battery over a USB-C cable the user connects; a supercapacitor holds the adapter up long enough to tell the Terminal that mains has gone.

Nothing is injected onto the wire and no arbitration between adapters is needed — every node transmits under CSMA/CA exactly as it does when the grid is up.

Earlier revisions specified a 24V "inverter mode" and an inverter master election protocol here. Both were removed: the adapter had no power source during an outage and so could never have run an inverter, and a 24V injection sits 5-24x outside EN 50065-1's signal limits. See [`plc-adapter-power.md`](plc-adapter-power.md) for the analysis and [`electrical-safety.md`](electrical-safety.md) REV 0.6 for the compliance correction.

## Electrical Safety

- **Signal level:** bounded by EN 50065-1. The ST7580's PA delivers 14 V p-p (4.95 Vrms); the adapter adds a hardware current limit as a backstop, set to 500 mA rms by a 270R resistor on `CL`.
- **Nothing is injected onto the wire** — GRIDNET signals, it does not energise.
- **Frequency:** consumer electronics naturally filter the CENELEC band.
- **Band allocation:** A-band (9–95 kHz) is for electricity suppliers; general equipment belongs in 95–148.5 kHz. GRIDNET uses B (95–125 kHz) and C (125–140 kHz) — C requires an access protocol, which is the CSMA/CA above. D (140–148.5 kHz) is reserved for alarm and security systems and is not used. The hardware now commits to this: see [`plc-coupling.md`](plc-coupling.md). What remains open is the measurement — harmonic suppression is inherently tighter in B+C than in the A band, and no EN 50065-1 conformance claim is justified before a conducted-emission sweep on a prototype.
- **Galvanic isolation:** the ST7580 reaches the line only through the coupling transformer, and the Terminal's USB-C cable sits on the isolated secondary.

## Forth Application Protocol

Forth applications communicate using TYPE `0x10` packets:

```c
typedef struct {
    uint8_t  app_id[8];     // Application identifier
    uint8_t  msg_type;      // Application-defined message type
    uint8_t  payload[247];  // Application data
} AppPacket;
```

Security constraints enforced by the VM sandbox:

- Source address locked — an app cannot spoof the sender **of its own device**
- Rate limit: 5 packets/second per application
- Max message size: 256 bytes
- Broadcast requires an explicit permission flag
- Filesystem isolation: each app can only access its own directory

## Security — What Is Not Protected

The constraints above are sandbox rules. They bound what a Forth application
can do on the device running it, and they are not a network security model.
At the protocol level:

- **No authentication.** Nothing binds a packet to its claimed `SRC`. A
  modified node — not an app, the node itself — can transmit as any address.
- **No encryption.** Payloads are plaintext on the wire, and plaintext in the
  7-day store-and-forward queue of every device that relays them.
- **No replay protection.** `SEQ` is now 4 bytes and wide enough to be the
  basis of one (see "`SEQ` is 4 bytes" above), but nothing checks it yet:
  the receiving side needs a highest-seen value and a sliding bitmap per
  source, and neither is specified. Until then a captured packet can be
  retransmitted.
- **Unauthenticated routing.** Any node can advertise `cost` 0 for an
  address it does not own and attract that traffic, or advertise 64 and make
  its neighbours drop a good route (see "ROUTE Packet"). `ROUTE` and `BEACON`
  reserve room for a signature; nothing computes or checks one yet.
- **Unverified application distribution.** `APP_DATA` moves executable Forth
  code between peers whose identity is not established.

By contrast, firmware updates *are* authenticated: Ed25519, verified by the
bootloader before flashing (see [`firmware-arch.md`](firmware-arch.md)). The
asymmetry is not deliberate — the network layer simply has no equivalent yet.

A threat model now exists — see [`threat-model.md`](threat-model.md), which
scopes the adversary (a hostile neighbour on the same wire), records the
decisions that follow (Ed25519 identity bound to an address by
trust-on-first-use, tiered signing, `TYPE` bit 7 as the signed flag, new
`IDENT`/`IDENT_REQ` packet types), and is explicit about what stays broken
afterwards. None of it is implemented, and this document still specifies the
unauthenticated wire format above. Writing the authenticated format is the
next step.

---

Last updated: 2026 — REV 0.9
