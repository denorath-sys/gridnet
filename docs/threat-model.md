# GRIDNET — Threat Model

**REV 0.12**

This document says who GRIDNET defends against, who it does not, and why.
It exists because the protocol had no authentication of any kind and no
statement of what that cost.

D1–D4 and D6–D10 are implemented in
[`tools/protocol-sim`](../tools/protocol-sim/), with real Ed25519 and an
attacker on the wire in `tests/test_auth.py`, and in C in
[`firmware/src`](../firmware/src/), which has not run on the hardware D5 is
about. Building it added D6–D8 and changed D2–D4; what changed is
marked REV 0.2. REV 0.3 adds D9, limits on strangers. REV
0.4 adds D10, encryption, which also changes D2. REV 0.5 comes from writing it
in C: D7 now holds across a reboot, and D9 has a limit on what was missing one.
REV 0.6 comes from storing it: in D7 a message is safe before it counts as
delivered, and D9 limits how many are taken.
REV 0.7 adds to D9 how many messages may wait to be read.
REV 0.8 puts the user's key in the Terminal instead of the Adapter (D5).
REV 0.9 adds how the two are paired (D11).
REV 0.10 adds what an unsigned common clock of the mesh costs.
REV 0.11 adds the Bluetooth keyboard (D12).
REV 0.12 changes D9 after a review: Terminals make themselves known in advance, a call under a new
key is carried, and radio can no longer fill the powerline.

## Scope

**In scope: a hostile neighbour on the same wire.** Someone in the building
or the street who modifies their own device — flashes their own firmware,
transmits arbitrary frames, lies in the protocol. This is the realistic
adversary for a neighbourhood network and the one whose attacks are most
concrete.

**Out of scope, deliberately:**

| Not defended | Consequence, stated plainly |
|---|---|
| Device theft / physical access | The private key sits in flash. Whoever holds the device can impersonate it. There is no PIN, no at-rest encryption, no revocation. |
| A resourceful targeted adversary | A utility, law enforcement or an organised actor doing traffic analysis, long-term capture or supply-chain work. An open-hardware hobby project cannot honestly claim defence here. |
| Who talks to whom | Message contents are encrypted (D10). Sender, recipient, time and length are not. |
| Traffic analysis | Who talks to whom, when, and how much is visible to anyone on the wire, signed or not. |
| Jamming | Anyone can inject noise onto the conductor. There is no defence at this layer and no plan for one. |

These are choices, not oversights. Widening the scope to device theft
would pull in revocation, key rotation and an unlock step — and an unlock
step on a device whose purpose is to work during an earthquake is a
usability decision, not just a security one.

## The trust anchor is physical, not cryptographic

GRIDNET has a property most networks don't: **to send a packet you must be
physically connected to the conductor.** Not a subscription, not an IP
address — a plug in a socket on the same low-voltage segment, behind the
same distribution transformer.

This bounds the adversary set to people who are physically present, and it
is what makes Sybil attacks expensive here. Minting a thousand identities
is free — an Ed25519 keypair costs nothing — but a thousand identities
transmitting from one flat is still one wire, one CSMA/CA participant, one
physical location. Counting per identity therefore limits nobody. Earlier
revisions wanted quotas per neighbour, but no packet says which neighbour put it
on the wire; D9 is what is done instead.

Wi-Fi mesh fallback weakens this: RF crosses walls and reaches the street.
Anything relying on the physical anchor is weaker in fallback mode, and the
fallback path should be treated as the more exposed one.

## Assets

1. **Message integrity and attribution** — that a message from `01.03.07.12` was written by whoever holds `01.03.07.12`.
2. **Routing correctness** — that traffic reaches its destination rather than an interceptor.
3. **Availability of the channel** — 4.8 kbps is scarce; airtime and queue space are exhaustible.
4. **Integrity of distributed code** — Forth applications move peer-to-peer and execute on arrival.

## Attacks

Each of these was reachable with a modified node and no special equipment
when this was written. A1 for signed packets, A3, A5 and A6 are now closed in
the simulator, within the limits below; A2 is attributable; A7 is detected; A4
is bounded by D9.

### A1 — Source spoofing

`SRC` is a plaintext field verified by nothing. Any node transmits as any
address. Everything below builds on this.

### A2 — ROUTE poisoning

The routing layer is distance-vector and believed anyone. A node
advertises cost 0 for an address it does not own and pulls that traffic to
itself, or advertises 64 and makes its neighbours drop a good route.

### A3 — Forged emergency broadcast

`BROADCAST 0x03` floods the whole mesh and is signed by nothing. In the
disaster scenario this system exists for, a forged "gas leak, evacuate" is
the highest-consequence attack in this list.

### A4 — Store-and-forward exhaustion

Every node holds messages for up to 7 days on behalf of senders it cannot
identify. Filling neighbours' queues costs the attacker only airtime.

In the simulator only the sender stores a message, and relays keep nothing, so
there is no queue of other people's messages to fill. The C code does the same. What remains is airtime
and tables. If firmware ever stores on others' behalf, it needs a quota for it.

### A5 — Unverified code distribution

`APP_DATA 0x10` moves executable Forth between peers whose identity is not
established. The VM sandbox bounds what the code can do once running; it
says nothing about where the code came from.

The same goes for what applications send each other. The name in front of a message
says for which application it is, not that this application wrote it: anybody can
send any text under any name. An application has to treat it like something a person
has typed. What the VM guarantees is that no text can do more than be a wrong text
([`firmware-arch.md`](firmware-arch.md), "Forth VM").

### A6 — Replay

`SEQ` is a sequence number for ordering and duplicate suppression, not a
nonce. A captured packet can be retransmitted. Widening it to 4 bytes
removes the obstacle — at 2 bytes it wrapped in 3.6 hours at the Forth app
rate limit, faster than the 7-day store-and-forward window — and D7 checks it
on receipt.

### A7 — Duplicate address

Addresses are self-assigned with no registry and no duplicate detection
(see [`protocol.md`](protocol.md)). Two nodes claiming `01.03.07.12` both
answer for it, and the distance-vector table oscillates. This is reachable
by accident as well as on purpose.

## Decisions

### D1 — Identity is an Ed25519 key, bound to an address by trust-on-first-use

The hierarchical address stays exactly as it is: human-readable,
self-assigned, `01.03.07.12`. It is a *name*, not a credential.

Each node generates an Ed25519 keypair on first boot. The first time a node
sees an address, it pins the key that came with it. If a different key later
claims the same address, the user is shown a conflict rather than one
silently winning:

```
!! 01.03.07.12 is presenting a different key
   expected  9f3a...c1   (first seen 12 March)
   received  d802...7a
   [accept]  [reject]  [verify in person]
```

This is SSH's model. It needs no registry, no authority and no coordination
— which matters for a network whose entire premise is that infrastructure
has failed.

**Its weakness is first contact**, and it is a real one: an attacker who
gets there first owns the address on that device. There is no fix within
TOFU. What mitigates it in practice is that neighbours can compare
fingerprints face to face, and that A7 above means duplicate-address
conflicts must surface to the user anyway.

Both ends notice a duplicate address. The newcomer's `IDENT` reaches the node
that already has it, which answers with its own, and each finds its address
signed for by somebody else. Accepting a new key starts that address's replay
counter over. It accepts the key the user was shown: if a third one has turned up
meanwhile, that is a new question.

Cryptographic addresses (address derived from the key) would close first
contact completely and were rejected: they would delete the readable
hierarchy, the CITY/DISTRICT/BUILDING/UNIT structure and the geographic
routing that depends on it.

### D2 — Signing is tiered

| Packet | Signed | Why |
|---|---|---|
| `ROUTE` 0x04 | Always | A2 — highest-value target, and rare since [`routing.md`](routing.md) REV 0.2 |
| `BEACON` 0x07 | Always | A forged one makes an absent address look present; one per silent node per 300s |
| `BROADCAST` 0x03 | Always, and carries its key | A3 — highest consequence, and rare. See D4 |
| `APP_DATA` 0x10 | Optional, always sealed (REV 0.4) | A5 — executable code. Sealing proves the sender to the only node that will run it |
| `IDENT` (new) | Always, self-signed | Identity records must carry their own proof |
| `MSG` 0x01 | Optional, always sealed (REV 0.4) | Airtime. Sealing proves the sender to the recipient, a signature to everyone |
| `ACK` 0x02 | Sealed and signed if what it acknowledges was (REV 0.4) | A forged one makes "help" look delivered |
| `IDENT_REQ` 0x06, `GAME_*` | Unsigned | Low value; and whoever needs a key may be unknown too |

The airtime argument, at 2.4 kbps (3.33 ms/byte, worst case):

| Packet | Now | With a 64-byte signature |
|---|---|---|
| Short message, 40B payload | 65B → 217ms | 129B → 430ms (**+98%**) |
| Full-size `ROUTE`, 165B payload | 190B → 633ms | 254B → 847ms (+34%) |

Signing every packet costs a short message about double its airtime, in
a band where airtime is the scarcest resource and is scarcest exactly when
everyone needs it at once. Signing the types above costs far less and
covers every attack in the list that authentication can address at all.

REV 0.1 left every `ACK` unsigned as "low value". It is worth exactly as much
as the message it confirms: with a neighbour's radio off and one forged `ACK`,
a signed call for help was marked delivered. So an `ACK` for a sealed message
counts only if it is sealed too.

A packet of an always-signed type without a signature is dropped, and so is a
`MSG` or `APP_DATA` its recipient cannot open. **There are no unverified
messages any more**, which closes A1 for everything except `GAME_*`. What a
signature still adds is that relays can tell who sent the packet, which matters
once unsigned traffic has used up its allowance (D9).

### D3 — The signed flag is free

`TYPE` is one byte carrying codes `0x01`–`0x12`. Bit 7 is unused. `TYPE |
0x80` means "a 64-byte Ed25519 signature follows the payload". No new
header field, no bytes spent on negotiation.

The signature covers `LEN ‖ SRC ‖ DST ‖ SEQ ‖ TYPE ‖ PAYLOAD`, **with `TYPE`
bit 6 (`RELAYED`) taken as zero**: relays set that bit, and a signature over
the byte as transmitted would fail at the second hop. The bit itself is
therefore unauthenticated, and clearing it in a replayed packet makes a
distant node look adjacent. `NEXT` is left out for the same reason; a relay
that rewrites it badly achieves no more than one that drops the packet. On a
`BROADCAST` it carries a digest that can silence repeaters ([`routing.md`](routing.md)
R9), so forging three copies near one node can stop that node repeating. `LEN` does not count the signature. `CRC16` is
computed over everything including the signature — it is there for bit
errors, not for security, and this ordering keeps it that way.

### D4 — Two new packet types for key distribution

- **`IDENT` 0x05** — a node's public key, signed by that key. The payload is the 32-byte key and nothing else: the address is already in the header, and the header is signed. 121 bytes, 403 ms on air.
- **`IDENT_REQ` 0x06** — asks the node in `DST` for its key. No payload, unsigned, 25 bytes.

A node that nobody has met broadcasts `IDENT` instead of its first beacon, so
twenty nodes switched on together learn each other's keys in 8.1 s of channel
time without a single request. After a reboot the pins are still in flash, and
it sends an ordinary beacon.

Keys are not carried in ordinary packets. Whoever receives a signed packet
from an unpinned address holds on to it, asks for the key once and processes
it when the key arrives. The bounds matter, because strangers decide how often
this happens:

- Up to four packets, two from any one source, are held for 60 s. Whoever finds no room is heard at the next retry or beacon.
- Requests wait a random 0–2 s and are dropped if somebody else has asked, since the answer is broadcast. Three attempts.
- A node answers at most every 5 s. The answer is five times the size of the question.

A newcomer joining twenty nodes costs 10 s of channel time, spread over the
five minutes in which it hears their beacons.

**`BROADCAST` is the exception and carries its sender's key** (REV 0.2), 32
bytes in front of the text, leaving 134. An emergency reaches many nodes that
have never heard of its sender. If each had to ask first, the busiest moment
on the channel would start with a storm of requests, and nobody could check
the packet before repeating it.

### D5 — Crypto runs on the ESP32-C3, and that moves the private key

Ed25519 verification on the GD32VF103 (RV32IMAC, 108MHz, no accelerator) is
roughly 10M cycles ≈ 93ms — about 1.5% CPU at ten neighbours advertising
once a minute, which is affordable. **Its working set is not.** Ed25519
needs 1–2KB of stack, and routing with the keys does not fit its 32 KB either
([`firmware-arch.md`](firmware-arch.md)).

The ESP32-C3 is the better home regardless: 160MHz, and some 400 KB of RAM.
Its SHA accelerator does not help. It has no SHA-512, which is what Ed25519
uses, and most of the time goes into curve arithmetic anyway (REV 0.5; this
section used to claim the opposite).

Counted with the code in [`firmware/src/auth`](../firmware/src/auth/), built for
size and run on an emulated RV32IMAC. The times are the least it can take at
160MHz, one cycle for each instruction; the real chip will need more.

| 100-byte packet | Instructions | At least | Stack |
|---|---|---|---|
| Sign | 1.19 M | 7.4 ms | 1.7 KB |
| Verify | 3.47 M | 22 ms | 2.5 KB |
| Seal or open, first for this peer | 2.67 M | 17 ms | 1.8 KB |
| Seal or open, key known | 0.013 M | 0.1 ms | 0.6 KB |

The keys shared with the last eight peers are kept.

The consequence is architectural, not just a code-placement choice. **The
keypair should be generated on the ESP32-C3 and never leave it** — the
GD32VF103 hands over the text of a message, and the ESP32-C3 does the rest
([`console.md`](console.md)). Passing the private key across the
UART instead would put it in two places and on a wire, for no benefit.

**It is the Terminal's ESP32-C3 that has the user's key** (REV 0.8). The Adapter
has a key of its own ([`channels.md`](channels.md) C5). Whoever takes an Adapter
out of a wall socket gets neither the user's identity nor any messages: what it
forwards is encrypted. The two must never share a key, because both would count
their packets from the same number.

This means the identity belongs to the ESP32-C3 module, so replacing that
module changes the node's identity. That is a real consequence and should
be documented for users, not discovered by one.

### D6 — An unsigned packet is not evidence of a neighbour (REV 0.2)

[`routing.md`](routing.md) learned neighbours from *any* packet heard
directly, and signed beacons so that nobody could forge one. Together those
make no sense: an unsigned `MSG` with a made-up `SRC` conjures the same
phantom neighbour a forged beacon would. Only a packet with a verified
signature that is not a replay counts now.

Consequently only a node's *signed* transmissions excuse it from beaconing. One
that sends nothing but unsigned messages still beacons, which costs no more
than the silent case the airtime figures already assume.

### D7 — Replay: two rules, because there are two kinds of late (REV 0.2)

One sliding window for everything is what REV 0.1 proposed, and it contradicts
store-and-forward. A message kept for six days arrives with a number thousands
behind its sender's latest, and any window small enough to keep in RAM calls
that a replay.

- **What is about the present** — `ROUTE`, `BEACON`, `BROADCAST`, and whether anyone is in earshot — must be new within a window of 256 numbers, a 32-byte bitmap per known node.
- **Messages** (`MSG`, `APP_DATA`) may be any age up to seven days, but are delivered once. The receiver remembers the numbers it has delivered. What keeps that finite is the sender: it gives up after seven days, so anything numbered at or below what had already been seen a week ago is refused, and those memories are dropped. The week is one of the receiver's uptime, looked at once a week, so a number is remembered for one to two weeks.

Numbers are only recorded once the signature has been checked. Otherwise one
forged packet with `SEQ` 2³²−1 would silence a node for good.

**Across a reboot,** pins survive in flash, and since REV 0.5 the numbers of
delivered messages do too. Until then
they were only in RAM, and a message recorded a hundred days earlier, which a
running node ignored, was shown as new after a restart. That matters on a
device that restarts with every power cut.

The order matters (REV 0.6): the message is stored first, then its number, and
only then is it acknowledged. With the number first, a power cut between the two
left a message that was acknowledged when it came again, and that nobody ever saw.
Now it is shown twice in that case. A message for which there is no room is not
acknowledged either, and its sender keeps it.

Highest-seen numbers are saved every hour rather than on every packet, for the
sake of the flash. A `ROUTE`, `BEACON` or `BROADCAST` captured since the last
save can therefore be replayed once to a node that has just restarted, until the
real sender is heard again.

### D8 — Duplicates are recognised by content, not by number (REV 0.2)

Duplicate suppression used `(SRC, SEQ)`. Sequence numbers are predictable, so
anyone could send junk under a neighbour's next number and have the real packet
discarded as a copy. The contents are now part of the comparison.

### D9 — Strangers share one allowance (REV 0.3)

An attacker's own airtime is theirs to spend. What needs a limit is what they
can make *others* spend, and measured on twenty nodes at 2.4 kbps that was a lot:

| Attacker sends, each time under a new name | Attacker | Others, before | Others, after |
|---|---|---|---|
| Emergency broadcasts, all in earshot | 4.7% | 17.7% | 7.0% |
| Emergency broadcasts, each node deaf to five | 4.7% | **97.4%** | 9.3% |
| `IDENT_REQ` | 8.3% | 33.9% | 4.6% |
| Packets for unknown destinations | 8.3% | 31.6% | 4.1% |

Percentages are of the channel, over half an hour. "Others" includes about 2–3%
of ordinary traffic.

**An address is an acquaintance once its key has been heard in 24 separate
hours.** They are hours of the receiver's uptime, since the ESP32-C3 has no
clock, and they are kept in flash. Each acquaintance has an allowance of its
own. All strangers share one, so a thousand identities are worth one.

**A Terminal makes itself known in advance** (REV 0.12). Beacons go one hop, so an
Adapter never heard the Terminal behind another one until it wrote something. Everybody
who rarely writes was a stranger in an emergency, and one radio with ever new names
kept their calls from getting beyond their own house. Now every Terminal sends a `BROADCAST`
without a text: one to eleven minutes after it starts, then about every three hours, or every twelve while
it is without an Adapter, to spare the batteries. It is
relayed like any other but nobody is shown it, and it is paid from the allowance for forwarding, not from the
one for emergencies. After about three days of uptime everybody in reach is an acquaintance.

| Allowance, per interface | Burst | Then |
|---|---|---|
| Repeating one acquaintance's broadcasts | 3 s airtime | 0.2% of the channel |
| Repeating all strangers' broadcasts | 3 s | 0.2% |
| Forwarding one acquaintance's signed packets | 10 s | 2% |
| Forwarding all strangers' signed packets | 30 s | 10% |
| Forwarding all unsigned packets that came in by one interface | 30 s | 20% |
| From the mesh to the powerline, all unsigned packets | 30 s | 1% |
| From the mesh to the powerline, all strangers' signed packets, not broadcasts | 30 s | 1% |
| `IDENT` to everyone in earshot | 4 | one per 5 min |
| `IDENT` to somebody further away (not per interface) | 32 | one per 2 min |
| `IDENT_REQ` (not per interface) | 32 | one per min |
| Saying "no route" (not per interface) | 5 | one per 5 min |

- **Unsigned packets share one allowance whatever name they carry.** Otherwise borrowing twenty names is worth twenty allowances. The way out for somebody being crowded out is to sign.
- **Airtime is what is counted**, so on the mesh the same allowance goes a hundred times further.
- **From the mesh to the powerline the limit is lower** (REV 0.12). A packet costs a hundred times more there than its sender has spent, and every Adapter in reach of a radio has an allowance to give: with 20% each, five of them filled the powerline.
- **Our own Terminal's unsigned packets are not in one pot with a neighbour's** (REV 0.12), since they come in over the link.
- **A broadcast over the limit is still shown** by whoever hears it. It is just not repeated.
- **Tables are bounded too:** 256 keys, of which an acquaintance's is never dropped to make room, and the last 64 are only for those who have something to say; 64 strange neighbours per interface; 192 routes, at most 96 of them through strangers; 256 addresses in all ([`routing.md`](routing.md), "Memory").
- **1024 delivered message numbers, of all senders together** (REV 0.5; it was 1024 for each of 256). When they run out, strangers lose theirs first, then whoever has the most. Losing the oldest number means that everything from that sender up to it is refused, never that it could be replayed.
- **Messages taken** (REV 0.6), since each wears out the flash: 500 at once and 120 an hour from each acquaintance, 300 at once and 240 an hour from all strangers together. Whoever has more is put off, not refused: without an `ACK` the sender tries again.
- **Messages waiting to be read** (REV 0.7): 96, at most 24 from one sender and 48 from strangers; and 32 broadcasts, at most 4 and 16. Strangers cannot keep acquaintances out, but two strangers can keep out all other strangers. A message that has been acknowledged is never dropped to make room ([`firmware-arch.md`](firmware-arch.md), "Received messages").
- **Eight key conflicts** waiting for the user (REV 0.5). The oldest makes room, and returns when that key is heard again.
- **So is what is remembered about packets and people:** the last 64 packets seen, six waiting to be repeated, 16 questions about keys, and the allowances of 32 acquaintances. If a seventh packet is to be repeated, a flood is dropped, an emergency takes the place of a flood, and an acquaintance's takes that of a stranger's (REV 0.12). When a 33rd acquaintance needs an allowance, the one that has used the least of its own is forgotten.

The numbers are judgement, not measurement. They are in
`gridnet_sim/quota.py`.

### D10 — Messages are sealed to their recipient (REV 0.4)

Once each side has pinned the other's key, two nodes can derive a common secret
without exchanging anything. Each converts the Ed25519 keys to X25519 and
combines its own with the other's. `MSG`, `APP_DATA` and their `ACK`s are
encrypted under it with ChaCha20-Poly1305.

- **Key:** the first 32 bytes of the SHA-512 (REV 0.5; it was SHA-256, which the firmware would need for nothing else) of `"gridnet sealing v1"`, the X25519 result, and both Ed25519 public keys, the smaller first. An all-zero X25519 result is refused.
- **Nonce:** `SRC ‖ SEQ ‖ 0000`. A node must never use a `SEQ` twice under one key, which is what persisting the counter ahead of itself is for. Restoring an old flash image would break that; a replacement device needs a new key.
- **Also covered:** `DST` and `TYPE`, with `RELAYED` clear and `SIGNED` as sent, so a packet cannot be redirected, relabelled or stripped of its signature.
- **On the wire** the payload grows by a 16-byte tag, leaving 214 bytes, or 150 with a signature. There is no flag for it. Those types are always sealed, so nobody can offer the clear version instead.

| 40-byte message and its `ACK` | Airtime | Recipient knows who sent it | Others can read it |
|---|---|---|---|
| Before, unsigned | 313 ms | no | yes |
| Before, signed | 740 ms | yes | yes |
| **Sealed** | **419 ms** | **yes** | **no** |
| Sealed and signed | 846 ms | yes, and so do relays | no |

Sealing is the default because the tag does for the recipient what a signature
did, in a quarter of the bytes.

**A message to somebody whose key is unknown is never sent in the clear.** The
sender asks for the key first, as persistently as it would send the message. The
recipient then has to ask for the sender's. Between neighbours that takes a few
seconds and about one second of airtime, once per pair. Between nodes that need
a third to reach each other and have no route yet, it took two to three minutes.

**Relays do not judge other people's keys.** A relay that had pinned another key
for the sender used to drop the packet, which let any relay decide who may be
heard. It now carries it on the strangers' allowance, and the recipient decides.
Since REV 0.12 that goes for broadcasts, too.

**When something does not open,** either it is forged or one side has a new key
that the other missed, as happens when a distant neighbour's module is
replaced. The recipient sends its own key and asks for the sender's, at most
every ten minutes. Whoever is out of date then has a conflict to show its user.

Considered and left out: a fresh key per message, sent along with it, would
protect past messages if the *sender's* key leaks later. It costs 32 bytes on
each and does nothing for a leaked recipient key.

### D11 — Pairing takes someone who can see the Adapter (REV 0.9)

A Terminal and its Adapter get each other's keys, and a Wi-Fi passphrase, by a
short code that the Adapter's light flashes and the user types in. The code goes
into CPace, so a recording of the whole exchange is no help in finding it, and
guessing live gets 5 tries in 1,296 each time the Adapter gets power. Afterwards
both are acquaintances (D9), and neither had to trust a first contact (D1).

Somebody who gets in uses the Adapter's airtime and can lock its owner out until
they pair again. The user's key and messages are in the Terminal (D5).
[`pairing.md`](pairing.md) has the protocol and what was considered instead.

### D12 — A Bluetooth keyboard needs a code and Secure Connections (REV 0.11)

Whoever can read a wireless keyboard reads every letter before it is encrypted, and whoever can pretend to be one writes in the
user's name. So the Terminal listens to a keyboard only if

- it was **paired with six digits** that the Terminal showed and the user typed on it. Pairing without a code would accept whoever is in between;
- with **LE Secure Connections**. With the older pairing, somebody who records it can work out the digits, and then read everything;
- the connection is encrypted with the full key of 16 bytes, and with the keys of that pairing.

Many cheap keyboards offer less, and do not work. That is the price. The code for the older pairing is not in the firmware.

**What stays:** the built-in keyboard has no radio and is the safer one. While Bluetooth is on, it is one more piece of somebody else's software
that hears strangers, on the chip that holds the private key; so it is off unless a keyboard is paired or being looked for. That
somebody types, and how fast, can be seen from outside. And a stolen keyboard can type until `F` forgets it.

## What this does not fix

Three things stay broken after all of the above, and stating them is the
point of writing a threat model at all.

**Signing proves authorship, not truth.** A signed `ROUTE` packet proves
who advertised a route. It does not prove the route exists. A node can
honestly sign a claim that it has a 1-hop path to an address it cannot
reach, absorb the traffic and drop it. Authentication converts an anonymous
attack into an attributable one — the liar can be identified, pinned and
blocked — but it does not make distance-vector routing trustworthy.
Actually detecting the blackhole needs end-to-end evidence, such as whether
traffic routed via a neighbour ever produces an ACK. That is unspecified
work.

**A replay can still be news to someone.** The window only protects a node
that has heard something newer. A `BROADCAST` captured yesterday is accepted as
fresh by a node that was off, or that has heard nothing from its sender since.
Clocks cannot help: the Terminal has one that its user sets, the Adapter has none at all,
and a disaster network cannot assume time sync.

**Someone on two segments can make them look like one.** A beacon captured on
one and retransmitted on the other at once, with `RELAYED` clear, is new,
validly signed, and a lie about who is in earshot. The cost to the victim is a
wasted first attempt per message, after which it floods.

**A genuine node with a new key goes unheard until a person decides.** If a
neighbour's ESP32-C3 has been replaced, everyone who pinned the old key is shown
the conflict instead of its emergency broadcasts.
The alternative is that anyone can raise a false alarm in a trusted name. But each
decides only for themselves: the broadcasts are carried on (REV 0.12). Adapters have no user to
ask, so until then such a Terminal was cut off from everybody for good. They still count it as a
stranger.

**In its first three days a network is all strangers.** Everyone shares the one
allowance, so a spammer can use up the repeats a genuine emergency needs. In the
measurements above 47 of 57 deliveries still arrived with nodes deaf to each
other and 62 of 72 across a bridge. Later, all of them did. A newcomer to
an old network is in the same position at first.

**Patience defeats it.** Someone who keeps a hundred keys alive for some days has a
hundred allowances, and two hundred and fifty fill a key table for good, after
which newcomers are refused. Whether to let people vouch for each other, or
prune acquaintances that have gone silent, is undecided.

**An acquaintance in a real emergency can run out.** After about five short
broadcasts in a row, or two long ones, repeats drop to one every few minutes.

**Availability is not addressed.** Signing does nothing about jamming, and
nothing here stops an attacker from filling the channel with their own
transmissions. Nor is the time spent verifying signatures limited; on the mesh
that could matter on an ESP32-C3.

**A leaked key opens the past.** Both keys of a pair are permanent, so whoever
recorded the wire and later gets either private key can read everything the two
ever wrote. They can also write to its owner in anybody's name. Ratcheting
protocols solve this with a dialogue, which store-and-forward does not have.

**A relay can sit in the middle of a first contact.** Neighbours hear each
other's keys directly, but distant nodes learn them through relays. One that is
there from the start can hand each side its own key and read along. Comparing
fingerprints in person is the only defence.

**The common clock of the mesh is not signed** ([`channels.md`](channels.md) C6, REV 0.10). Somebody near can say a wrong
time and so keep neighbours from waking up together. That is no worse than jamming, which nothing here prevents, and lasts no
longer: two minutes after it ends they find each other again. They can also keep neighbours awake. But a node lets others do
so for a tenth of the time at most, and ten minutes at once. In the test its radio then listens 16 % of
the time instead of 10, which costs days of standby and not the battery. Once the ten minutes are used up, messages
get no further than a hop or so in each window until some have been saved up again. The time also shows that somebody is there, every 2 s, and roughly how
long the oldest node has been running. Without it a beacon showed the first every five minutes.

**Encryption hides the text and nothing else.** Everyone on the segment sees who
writes to whom, when, and how much, and `BROADCAST`, `GAME_*` and all routing
are in the clear.

## A finding that came out of this analysis

`ROUTE` does not scale, independently of anything security-related.

**Since fixed — see [`routing.md`](routing.md).** The table below assumes
every node advertises a full 51-row table; twenty nodes on an isolated
segment measured 13.2%, not 30.7%. The conclusion held either way.

A full-size advertisement occupies the channel for ~920ms. At the then-specified
60s interval:

| Neighbours | Channel used by routing | With signatures |
|---|---|---|
| 10 | 15.3% | 18.9% |
| 20 | 30.7% | 37.8% |

An apartment building on one distribution segment can easily reach twenty
nodes. Signatures add 23% relative — they are not the problem. The 60s
interval against a 255-byte table on a 2.4 kbps link is the problem, and it
needs revisiting on its own terms: a longer interval, incremental rather
than full-table advertisements, or a smaller table.

## Open questions

1. **First-contact hardening.** Is there a practical out-of-band step — a fingerprint shown on screen, compared at the door — that fits the disaster use case rather than assuming calm conditions? What to compare exists: 24 digits for each address and key ([`console.md`](console.md)).
2. **Blackhole detection.** Is end-to-end ACK evidence worth its complexity at this scale, or is attributability enough?
3. ~~**`SEQ` width.**~~ Settled: 4 bytes, see [`protocol.md`](protocol.md) "`SEQ` is 4 bytes". Two bytes wrapped in 3.6 hours at the Forth app rate limit against a 7-day store-and-forward window, which broke ordering before it broke anti-replay. The receiving side is D7.
4. ~~**Encryption.**~~ Settled: D10.

---

Last updated: 2027 — REV 0.11
