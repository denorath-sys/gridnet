# GRIDNET — Routing

**REV 0.7**

`ROUTE` as specified through [`protocol.md`](protocol.md) REV 0.6 did not
scale. This document works out why, and redesigns it around a property of
the medium that the original design did not use.

Implemented in [`tools/protocol-sim`](../tools/protocol-sim/), and in C in
[`firmware/src/router`](../firmware/src/router/), which has not run on hardware
yet. Building it changed the design in three places, each marked below:
R3 as first written could not form a route at all, R7 is new, and the timers
needed jitter. It also corrected the numbers this document opened with.
REV 0.3 adds R8: until then the tables knew the way and no packet could follow
it. REV 0.4 adds R9, for emergency broadcasts.
REV 0.5 stops believing unsigned packets (R1, R2).
REV 0.6 puts a bound on everything a node remembers, see "Memory".
REV 0.7 adds R10, floods that cross the mesh hop by hop, and a third interface.

## The problem

Every device broadcasts its own full table every 60 seconds. A full-size
table is 255 bytes of payload — 276 bytes on air with preamble, header and
CRC — which at 2.4 kbps occupies the channel for **920 ms**. (These are the old
protocol's sizes. A packet that long does not fit the modem;
[`protocol.md`](protocol.md) has the limit that does.)

| Nodes on the segment | Isolated segment (measured) | Full tables (arithmetic) |
|---|---|---|
| 5 | 1.2% | 7.7% |
| 10 | 3.8% | 15.3% |
| 20 | **13.2%** | **30.7%** |
| 30 | 28.2% | 46.0% |

REV 0.1 gave only the right-hand column, and called it the cost of N nodes
on a segment. It is not: a table has one row per known destination, so
twenty nodes on an isolated segment carry twenty rows, not fifty-one. The
right-hand column is what they pay once the mesh has joined them to fifty or
more destinations, which is the network this project is trying to build. The
left-hand one is the old protocol running in the simulator, unsigned. It
grows with the square of the node count, because both the number of tables
and their length do.

An apartment building on one distribution segment reaches twenty nodes
easily. CSMA/CA does not degrade gracefully as offered load rises — it
collapses well before 100%, because every station that defers and backs off
is competing with every other one. Spending an eighth to a third of the
channel before anyone has said anything is not affordable.

Adding signatures (see [`threat-model.md`](threat-model.md)) takes 20 nodes
with full tables from 30.7% to 37.8%. **Signatures are not the problem.** A
full table broadcast every 60 seconds on a 2.4 kbps link is.

## The assumption nobody wrote down

`protocol.md` specifies a distance-vector mesh where "every device is both a
node and a repeater", but no document in this project states what the
network's topology actually *is*. That assumption is load-bearing and it was
never made explicit, so here it is.

**A CENELEC-band PLC segment is a broadcast domain.** Within one low-voltage
distribution segment — everything on the secondary side of the same MV/LV
transformer — a signal injected at any outlet reaches essentially every
other outlet. Attenuation varies with cable length, load impedance and
noise, but the default case is that all nodes hear each other **directly, at
one hop**.

**The distribution transformer is the boundary.** CENELEC-band signals are
attenuated heavily crossing an MV/LV transformer — enough that a segment
should be treated as isolated unless a coupler is fitted at the transformer,
and this design has no such coupler.

Two things follow, and the second one is uncomfortable.

1. **Within a segment, multi-hop is the exception, not the rule.** It arises
   only where attenuation is bad enough that some pairs cannot hear each
   other — long runs, heavy loads, noisy branches. A general distance-vector
   protocol is the wrong shape for a medium where the common case is "one
   hop to everyone".

2. **The powerline reach of this network is one distribution segment, and
   in practice one phase within it.** "Communicate with your neighbourhood
   over the power grid" is true inside the transformer's service area and not
   beyond it — and LV distribution being three-phase, a single building can
   partition into up to three groups that barely hear each other. Reaching
   any of those needs the Wi-Fi mesh, which the README frames as a fallback
   for damaged wire rather than as the thing that joins what the wire cannot.
   [`channels.md`](channels.md) takes that up: the two channels reach
   different sets of nodes, and neither set contains the other.

**This assumption is unvalidated.** No hardware exists, so nobody has
measured what fraction of a real segment actually hears each other. The
design below is built so that being wrong about it degrades gracefully
rather than failing — see "If the assumption is wrong".

## The redesign

### R1 — One-hop neighbours are learned passively, for free

Every transmission on the segment is heard by every node on the segment.
A node that receives any packet already knows the transmitter is one hop
away. **That information costs zero airtime, and the current design pays
920 ms per node per minute to re-derive it.**

So: any received packet marks its sender as a one-hop neighbour, with a
last-heard time. No routing traffic is involved.

**Any *signed* packet, since REV 0.5**, and not a replay
([`threat-model.md`](threat-model.md) D6). An unsigned one says whatever its
sender typed, and believing it would undo the point of signing beacons.

This requires distinguishing "the node that transmitted this frame" from
"the node the packet is from", because a relayed packet carries the
originator in `SRC`. Inferring one-hop reachability from a relayed packet's
`SRC` would be wrong.

**`TYPE` bit 6 solves it at zero cost.** The threat model already claims bit
7 as the signed flag, and type codes `0x01`–`0x12` need only six bits:

```
TYPE byte:  [7] SIGNED   [6] RELAYED   [5:0] type code (0x00-0x3F)
```

A node sets bit 6 when relaying. Passive discovery trusts only packets with
bit 6 clear. No new header field, no bytes spent.

**A signature must therefore be computed with bit 6 clear.** The threat
model signs over `TYPE`, and a relay changes `TYPE`; signed as transmitted,
every relayed `BROADCAST` would fail verification at the second hop.

### R2 — `BEACON`, and why it is rare

Passive discovery only finds nodes that transmit. A silent node still has to
be reachable, so it announces itself.

**`BEACON` 0x07** — header only, no payload. 25 bytes on air unsigned; 89
bytes signed, which is 297 ms.

It is signed because a forged beacon is a cheap denial attack: it makes
every node believe an absent address is present, so traffic is sent to it,
never acknowledged, and retried. The signature is 64 bytes on a 25-byte
packet — a terrible ratio, and affordable only because the interval is long.

**Interval: 300 s plus up to 10% random, suppressed if the node has
transmitted a signed packet of its own in that window** — on that interface: being
heard on the powerline says nothing to the mesh. In an active network beacons
approach zero; only genuinely silent nodes pay for them.

The random part is not cosmetic (REV 0.2). Two stations that cannot hear each
other are not separated by carrier sensing. If they once transmit together
they will do so on every fixed interval after that, and a node between them
never hears either. The simulator lost twenty node pairs out of 380 this way,
permanently, on a segment with bad attenuation. Neighbours are forgotten after
1000 s: three announcements missed, with each stretched as far as it can go.

On the mesh, all packets wait for the moment when everybody listens, up to 2 s ([`channels.md`](channels.md) C6). The frame that
says the time there is no substitute for a beacon: it is not signed and does not say whose it is.

Discovery of a *new* node does not wait 300 s. The threat model already has
a joining node broadcast `IDENT` immediately, which is an unrelayed packet
and therefore triggers passive discovery at once. Beacons maintain liveness;
`IDENT` handles arrival.

### R3 — `ROUTE` carries only what cannot be heard

On each interface, a node advertises **the destinations it can reach that are
not directly audible to it *on that interface***. On a segment where everyone
hears everyone, that set is empty and `ROUTE` is never transmitted at all.

What remains in the table is genuinely remote: nodes on another phase or
segment, reached across the mesh. Those tables are small.

**REV 0.1 left out "on that interface", and without it nothing works.** A
bridge between two phases hears nodes on both. Everything it hears is
directly audible to it, so under the original wording it would advertise none
of it, and neither side would ever learn the other exists. Every route starts
with somebody advertising a node it hears directly; the original rule
forbade exactly that step. In the simulator, two five-node phases joined by
one mesh link reached 42 of 90 node pairs with the original wording and sent
no `ROUTE` at all. With the corrected wording it is 90 of 90.

This still leaves one case that no advertising rule can cover: two nodes on
the *same* interface that cannot hear each other. That is R7.

### R4 — Triggered updates, with the periodic sync as a backstop

Instead of re-broadcasting a full table on a short timer:

- **On change:** advertise the changed entries only, after a random 1–5 s
  delay so simultaneous reactions to one event coalesce rather than collide.
  Minimum 30 s between triggered updates from one node, so a flapping link
  cannot turn into a broadcast storm.
- **Periodically:** full table every **600 s** plus up to 10%, as a safety
  net for nodes that missed a triggered update. If there is nothing to
  advertise, nothing is sent. A route not refreshed for 1990 s — three syncs —
  is dropped, and so is every route through a neighbour that has gone quiet.

### R5 — Split horizon and route poisoning

`protocol.md` states plainly that it has neither. Both are cheap here.

- **Split horizon**, per interface: routes learned on the PLC segment are
  not advertised back onto it. With one broadcast domain per interface this
  is simple — omit them — and it removes the classic two-node routing loop.
  There are genuinely two interfaces for this to apply to: see
  [`channels.md`](channels.md).
- **Route poisoning:** when a route dies, advertise it immediately at the
  infinity value rather than waiting for it to age out.

### R6 — The metric is a cost, not a hop count

A PLC hop and a mesh hop differ by roughly two orders of magnitude in both
throughput and energy, so counting them equally would make the router prefer
a slow, expensive one-hop PLC path over a fast, cheap two-hop mesh path.
`RouteEntry`'s existing byte is reinterpreted as an accumulated cost — no
format change, still 5 bytes per entry:

| | Cost |
|---|---|
| Mesh hop | 1 |
| PLC hop | 4 |
| Unreachable (poison) | 64 |

Valid costs are 0–63: fifteen PLC hops or sixty-three mesh hops before the
loop-prevention cap bites. The reasoning behind 4:1, and why it is
deliberately more conservative than the throughput ratio would suggest, is
in [`channels.md`](channels.md).

### Memory (new in REV 0.6)

The tables have a fixed size:

| | At most |
|---|---|
| Addresses known in any way | 256 |
| — of which routes | 192, and 96 through strangers |
| — of which strange neighbours | 64 per interface |
| Destinations we remember asking for, or refusing | 16 each |

One record per address holds everything about it, on all three interfaces, in 38
bytes: 10.0 KB in all. Strangers can fill at most 224 of the 256: only a Terminal
and its Adapter are on the third interface.

- **A lost destination stays in the table** while its poison is being repeated, up to 11 minutes. When the table is full, the one that would be forgotten soonest makes room, unless its loss has not been advertised yet. If there is none, the newcomer is not recorded, and packets for it are flooded.
- **A neighbour there is no room for cannot advertise routes either.** Every route goes through a neighbour in the table, so dropping a neighbour, for whatever reason, drops the routes through it.
- **A node asked for by several others answers once**, not once for each.

### R7 — Asking for a route (new in REV 0.2)

If A cannot hear C, and B hears both, B has no way of knowing it is needed. C
is audible to B, so R3 keeps B silent, and A never learns that C exists. REV
0.1 claimed the design degrades toward classical distance-vector as
audibility gets worse. It did not; inside a segment it degraded to nothing.

So A asks, and it needs no new packet type to do it. **A `ROUTE` entry at the
infinity cost already means "I cannot reach this". Read as a statement it is
a poison; read by someone with another way, it is a question.** This is the
same double use EIGRP makes of an infinite metric.

- **Asking.** A node holding a message it has already sent once without an
  `ACK`, for a destination it has no path to, sends `{destination, 64}` on
  each interface. At most once per 600 s per destination, because
  store-and-forward retries for seven days and the destination may simply be
  switched off.
- **Answering.** Any node that hears the destination directly, or reaches it
  through a different interface, advertises it after the usual 1–5 s delay —
  and stands down if somebody else gets there first at an equal or lower
  cost. A node whose own route goes back through the asking interface says
  nothing, which is what keeps this from forming loops.
- **Remembering.** The node that answered keeps that destination in its
  periodic syncs for as long as a route lives, so the question is not asked
  again every half hour.
- **Being asked for.** A node that hears *itself* asked for sends a beacon.

The same mechanism repairs failures: when a bridge poisons a route, any other
bridge that hears it answers at once instead of waiting for its next sync.

**Limits.** Inside one segment this finds paths of two hops, not three: B does
not pass the question on. Repeating it would mean every node on the segment
asking about every device that is merely switched off. Beyond two hops in one
segment, delivery is left to flooding.

### R8 — The packet names who should act on it (new in REV 0.3)

`SRC` and `DST` are the endpoints, and nothing in the header said who should
carry a packet between them. A node could know that C is behind B and have no
way to tell B to relay it, or the other eighteen not to. So the header gains
a 4-byte `NEXT`, rewritten at every hop:

| `NEXT` | Meaning |
|---|---|
| = `DST` | The destination is in earshot. Nobody relays. |
| a neighbour | That node forwards it, by its own table, and nobody else does. |
| `FF.FF.FF.FF` | Flood. |
| anything, on a `BROADCAST` | A digest, see R9. |

- **Sending.** By the cheapest known path, on whichever interface that path
  uses ([`channels.md`](channels.md) C3). With no path, flood on every
  interface. If a routed attempt gets no `ACK`, the next one floods, so a
  wrong table costs one retry and not the message.
- **Forwarding.** The named node sends it on, possibly out of the interface it
  came in on: that is how two nodes deaf to each other talk through a third.
  If it has no route after all, it says so with an entry at 64 and floods.
- **Flooding, once.** Every node on two interfaces is a candidate to carry a
  flood across, and a building can have twenty of them. Each waits a random
  part of 0.5 s and drops its copy if it hears the packet on the target
  interface first. No election, no state.
- **Distrusting a path.** If a routed attempt went unanswered and the flood
  after it was acknowledged, the path is at fault and not the destination, and
  it is forgotten — unless its next hop has been heard since, in which case the
  packet was merely lost. Without this, a dead mesh link costs every message a
  wasted attempt until the neighbour goes stale, a quarter of an hour later.
- **The `ACK` needs a route too.** If C cannot reach A it floods the `ACK` and
  asks for one (R7). A second copy of an already delivered message means the
  first `ACK` was lost, so its path is distrusted the same way.

`NEXT` cannot be signed, because relays change it. A hostile relay could
already drop a packet; rewriting `NEXT` gives it nothing more.

**Cost of finding a hidden node.** The first message between two nodes that
are deaf to each other takes one to four minutes to be acknowledged, because
each end discovers it needs a route by a retry failing, and retries are 30 s
apart. Later ones take under two seconds.

### R9 — Broadcasts reach everyone (new in REV 0.4)

An emergency broadcast has no destination to look up and nobody to
acknowledge it. Through REV 0.3 it crossed between interfaces but was never
repeated on the one it came in on, so whoever could not hear the sender got
nothing: half the segment, if two groups are joined by a single node.

Having everyone repeat it once is certain, and costs 10.7 s of channel for
twenty nodes. The usual economy is to stay quiet after hearing a few copies.
**That silences the wrong node.** The one joining two groups hears copies like
everybody else, goes quiet like everybody else, and the far group never hears
of the fire.

What a node needs to know is not how many copies there were, but whether they
reached its own neighbours. `NEXT` is unused on a broadcast, so the
transmitter puts there a **digest of who it can hear on that interface**: the
CRC-32 of the sorted addresses, its own included. If the digest equals the
receiver's own, that copy went exactly where the receiver's would have.

- On receiving a broadcast for the first time, schedule a repeat on *every*
  interface, the arrival one included, after a random 0–5 s.
- Drop it if three copies with one's own digest have been heard on that
  interface by then. Three and not one, because a copy can be lost.
- Never repeat the same `(SRC, SEQ)` again, and never retry: nothing will
  acknowledge it.

Every error is on the safe side. A neighbour one node has not noticed yet makes
the digests differ, and then both repeat.

| 20 nodes, 40-byte message, signed | Reached, REV 0.3 | Everyone repeats | "Heard three copies" | R9 |
|---|---|---|---|---|
| All audible to each other | 100% | 100%, 10.7 s | 100%, 1.8 s | 100%, **1.8 s** |
| Two groups joined by one node | **49%** | 100%, 10.7 s | **54%**, 1.7 s | **100%**, 3.8 s |
| Four groups of five in a chain | 58% | 100%, 10.7 s | 100%, 3.6 s | 100%, 6.5 s |
| Each node deaf to five others | 74% | 100%, 10.7 s | 100%, 3.9 s | 100%, 10.7 s |

Seconds are total channel time on the powerline. The last row is the limit:
when no two nodes hear the same set, everyone repeats. With 10% of receptions
lost, R9 still reached 98.7–100% in every shape tried; the lowest is a node that
only one other can hear.

**What it does not do.** A node that is switched off misses the broadcast and
nobody tells it later. A broadcast is also not repeated once its
sender's allowance is used up ([`threat-model.md`](threat-model.md) D9).

**Every Terminal sends one without a text about every three hours**, so that it is known
before it has to call for help (D9). On the powerline each copy takes some 0.2 s. With 60 Terminals on one
segment and the usual three or four copies that is 0.5% of the channel, and 7% in the worst case, when no
two nodes hear the same and everyone repeats.

### R10 — A flood crosses the mesh hop by hop (new in REV 0.7)

R7 finds a way through one station in the middle. Two in a row it does not:
whoever is behind them is known only through the interface the question came
from, and split horizon (R5) keeps that quiet. On the powerline this hardly
matters. On the mesh there is a hop between any two flats, and through REV 0.6 a
message got at most two flats far unless the wire helped. Nobody noticed because
in every test the wire did.

So a flood that arrives on the mesh is repeated on the mesh too, once by everyone
who hears it, after a random part of 0.5 s. On the other interfaces R8's rule
stays: one repetition is enough.

- **Why not routes.** A route over several hops of one interface needs protection from loops that this table does not have, and in an outage it is people carrying Terminals around who make up the mesh. A flood depends on nothing that can be out of date.
- **Why not R9's digest.** `NEXT` says "flood" here and has no room for it. It would save little: neighbours on the mesh rarely hear the same set.
- **What it costs.** One frame of a few milliseconds for each node, for the message and again for its `ACK`. For 60 flats and 180 messages that was a minute of channel time. The allowances of [`threat-model.md`](threat-model.md) D9 apply to each repetition.
- **Two hops still use a route** once R7 has found it, and with mains nearly everything does.

### R11 — Saying goodbye (new in REV 0.8)

A Terminal whose Adapter is back turns its mesh off. Through REV 0.7 it did so
without a word, and its neighbours went on believing for up to 1000 s that it
could be reached there, and others through it. After every outage the first
message over such a path was lost, sometimes two in a row, and each cost 30 s.

So **a node that turns off an interface itself first sends `ROUTE` with its own address
at 64** there. Nobody else can say that, because a `ROUTE` is signed. Whoever hears it forgets
the sender on that interface and every route through it, and ignores the rest
of the packet. If it is lost, the old way still works: R8 distrusts the path.

An Adapter that has lost mains says it on the mesh too, in the seconds that its capacitor gives it, so that nobody sends through it any more.

In the firmware's test street, twelve messages sent at once right after an outage were all there after 33 to
126 s before, and now take about 5 s, or 35 s if two of them collide on the powerline.

### An interface can go away (new in REV 0.7)

When a link is known to be gone, everyone heard on it is forgotten at once, with
every route through them, and the loss is advertised on the others. When it comes
back the node announces itself within a second. A Terminal does this whenever its
Adapter loses or regains power ([`channels.md`](channels.md) C5).

## What it costs

All figures at 2.4 kbps, from the simulator, with `ROUTE` and `BEACON`
carrying 64-byte signatures. **Every node is silent**, so every beacon is
actually transmitted; active nodes suppress theirs.

| Nodes, all audible to each other | Old protocol (unsigned) | Redesigned |
|---|---|---|
| 5 | 1.2% | 0.47% |
| 10 | 3.8% | 0.94% |
| 20 | **13.2%** | **1.89%** |
| 30 | 28.2% | 2.84% |

A **7× reduction** at twenty nodes on an isolated segment, and 16× against
the 30.7% that full tables would cost. The old protocol grows with the square
of the node count and this one grows linearly, so the gap widens with density.
(REV 0.1 claimed 16× without saying it was comparing against full tables.)

Less friendly shapes:

| | Beacons | `ROUTE` | Total |
|---|---|---|---|
| Two 5-node phases, one mesh link between them | 0.45% | 0.06% | 0.5% per phase |
| Three 7-node phases, every node also on the mesh | 0.5% | 0.59% | 1.1% per phase |
| 20 nodes, each deaf to 5 others, nobody asking | 1.9% | 0 | 1.9% |
| Same, everyone wants all 5 | 1.6% | 1.5% | **3.1%** |

Delivery, as channel time on the powerline per 40-byte message with its `ACK`,
over 300 messages between random pairs. "Before" already has R1–R7 and still
floods:

| | Before R8 | With R8 |
|---|---|---|
| 20 nodes, all audible to each other | 287 ms | 313 ms |
| Two 10-node phases, three bridges | 1104 ms | **363 ms** |
| Three 7-node phases, every node also on the mesh | 4109 ms | **0** — all of it on the mesh |
| 20 nodes, each deaf to 5 others | 8904 ms, 207 of 300 delivered | **755 ms, 300 of 300** |

The first row is the price: four bytes per packet, 9%, on a segment that never
needed them.

The simulator's carrier sensing is ideal, so these are channel occupancy, not
a prediction of how a real segment behaves under load.

## If the assumption is wrong

The dependence on "most nodes hear each other" is bounded, but not in the way
REV 0.1 said. Nodes that hear each other cost nothing. Nodes that do not cost
one question and one short table row each, and only if someone wants to talk
to them. As audibility gets worse the cost rises with the traffic that needs
the missing links, not with the square of the segment.

What degrades is reach: beyond two hops inside a single segment there is no
route, and a flood on the powerline is not repeated there (R10 is for the mesh). If a survey finds segments that need three, R7 has to
pass questions on, and the cost of asking about absent devices comes back.

**This needs a measurement, not an argument.** A conducted-emission sweep is
already required before any EN 50065-1 claim
([`electrical-safety.md`](electrical-safety.md)); a link-budget survey across
a real building should be run on the same prototype. Until then the numbers
above are arithmetic, not evidence.

## Consequences for the wire format

The format is not frozen, and these should land before it is:

| Change | Cost |
|---|---|
| `TYPE` bit 6 = RELAYED | 0 bytes |
| `TYPE` bit 7 = SIGNED (from the threat model) | 0 bytes |
| `NEXT`, the station meant to act on this hop (R8) | **+4 bytes**, 13 ms per packet |
| New type `BEACON` 0x07 | new code, no format change |
| `hop_count` byte becomes a cost, infinity = 64 | none, field is already a byte |
| `ROUTE` semantics: per interface, only what is not audible there | none |
| `ROUTE` entry at cost 64 is both poison and question (R7) | none |
| `ACK` payload is the 4-byte `SEQ` it acknowledges | +2 bytes |
| `ROUTE` payload is a bare `RouteEntry[]` | **−7 bytes** |
| `SEQ` 2B → 4B | +2 bytes |

`SEQ` and `NEXT` are the changes that cost anything. `SEQ` is settled
rather than open — see [`protocol.md`](protocol.md) "`SEQ` is 4 bytes". At
16 bits the counter wraps in 3.6 hours at the Forth app rate limit, while
store-and-forward retains messages for 7 days, so a stored message can
outlive the counter that identifies it. Every "redesigned" figure in this
document includes both.

Removing the `RoutePacket` wrapper gives most of it back: that struct
restated `type`, `src` and `seq` from the header, so a `ROUTE` packet pays
+2 for `SEQ`, +4 for `NEXT` and −7 for the wrapper, and comes out one byte
smaller than before.

## Open questions

1. **Does a segment really behave as one broadcast domain?** The whole design rests on it. Needs a link-budget survey on real hardware.
2. **Is 300 s the right beacon interval?** It sets worst-case liveness detection at about 1000 s (three missed beacons). Shorter costs airtime linearly; longer delays noticing a node that has gone away silently.
3. ~~**How do segments actually join?**~~ Settled in [`channels.md`](channels.md): two interfaces on one router, chosen per destination by cost, with no ranking and no "line damaged" state to detect. What remains open there is the measurement — cross-phase attenuation and real mesh reach.
4. ~~**Does relay election need to exist?**~~ Settled: R8 for floods crossing between interfaces, R9 for broadcasts. Neither elects anyone; each node decides from what it hears.
5. ~~**Nothing on the wire says who should forward a packet.**~~ Settled in R8.

---

Last updated: 2026 — REV 0.8
