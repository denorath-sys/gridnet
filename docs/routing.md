# GRIDNET — Routing

**REV 0.2**

`ROUTE` as specified through [`protocol.md`](protocol.md) REV 0.6 did not
scale. This document works out why, and redesigns it around a property of
the medium that the original design did not use.

Implemented in [`tools/protocol-sim`](../tools/protocol-sim/), not in
firmware. Building it changed the design in three places, each marked below:
R3 as first written could not form a route at all, R7 is new, and the timers
needed jitter. It also corrected the numbers this document opened with.

## The problem

Every device broadcasts its own full table every 60 seconds. A full-size
table is 255 bytes of payload — 276 bytes on air with preamble, header and
CRC — which at 2.4 kbps occupies the channel for **920 ms**.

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

**`BEACON` 0x07** — header only, no payload. 21 bytes on air unsigned; 85
bytes signed, which is 283 ms.

It is signed because a forged beacon is a cheap denial attack: it makes
every node believe an absent address is present, so traffic is sent to it,
never acknowledged, and retried. The signature is 64 bytes on a 21-byte
packet — a terrible ratio, and affordable only because the interval is long.

**Interval: 300 s plus up to 10% random, suppressed if the node has
transmitted any unrelayed packet in that window** — on that interface: being
heard on the powerline says nothing to the mesh. In an active network beacons
approach zero; only genuinely silent nodes pay for them.

The random part is not cosmetic (REV 0.2). Two stations that cannot hear each
other are not separated by carrier sensing. If they once transmit together
they will do so on every fixed interval after that, and a node between them
never hears either. The simulator lost twenty node pairs out of 380 this way,
permanently, on a segment with bad attenuation. Neighbours are forgotten after
1000 s: three announcements missed, with each stretched as far as it can go.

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

## What it costs

All figures at 2.4 kbps, from the simulator, with `ROUTE` and `BEACON`
carrying 64-byte signatures. **Every node is silent**, so every beacon is
actually transmitted; active nodes suppress theirs.

| Nodes, all audible to each other | Old protocol (unsigned) | Redesigned |
|---|---|---|
| 5 | 1.2% | 0.45% |
| 10 | 3.8% | 0.90% |
| 20 | **13.2%** | **1.80%** |
| 30 | 28.2% | 2.71% |

A **7× reduction** at twenty nodes on an isolated segment, and 17× against
the 30.7% that full tables would cost. The old protocol grows with the square
of the node count and this one grows linearly, so the gap widens with density.
(REV 0.1 claimed 16× by comparing against full tables without saying so.)

Less friendly shapes:

| | Beacons | `ROUTE` | Total |
|---|---|---|---|
| Two 5-node phases, one mesh link between them | 0.43% | 0.06% | 0.5% per phase |
| Three 7-node phases, every node also on the mesh | 0.5% | 0.57% | 1.1% per phase |
| 20 nodes, each deaf to 5 others, nobody asking | 1.8% | 0 | 1.8% |
| Same, everyone wants all 5 | 1.5% | 1.5% | **3.0%** |

The simulator's carrier sensing is ideal, so these are channel occupancy, not
a prediction of how a real segment behaves under load.

## If the assumption is wrong

The dependence on "most nodes hear each other" is bounded, but not in the way
REV 0.1 said. Nodes that hear each other cost nothing. Nodes that do not cost
one question and one short table row each, and only if someone wants to talk
to them. As audibility gets worse the cost rises with the traffic that needs
the missing links, not with the square of the segment.

What degrades is reach: beyond two hops inside a single segment there is no
route, only flooding. If a survey finds segments that need three, R7 has to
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
| New type `BEACON` 0x07 | new code, no format change |
| `hop_count` byte becomes a cost, infinity = 64 | none, field is already a byte |
| `ROUTE` semantics: per interface, only what is not audible there | none |
| `ROUTE` entry at cost 64 is both poison and question (R7) | none |
| `ACK` payload is the 4-byte `SEQ` it acknowledges | +2 bytes |
| `ROUTE` payload is a bare `RouteEntry[]` | **−7 bytes** |
| `SEQ` 2B → 4B | +2 bytes |

The `SEQ` widening is the one change that costs anything, and it is settled
rather than open — see [`protocol.md`](protocol.md) "`SEQ` is 4 bytes". At
16 bits the counter wraps in 3.6 hours at the Forth app rate limit, while
store-and-forward retains messages for 7 days, so a stored message can
outlive the counter that identifies it. Every figure in this document
already includes the wider header.

Removing the `RoutePacket` wrapper gives most of it back: that struct
restated `type`, `src` and `seq` from the header, so a `ROUTE` packet pays
+2 for `SEQ` and −7 for the wrapper, and comes out 5 bytes smaller than
before.

## Open questions

1. **Does a segment really behave as one broadcast domain?** The whole design rests on it. Needs a link-budget survey on real hardware.
2. **Is 300 s the right beacon interval?** It sets worst-case liveness detection at about 1000 s (three missed beacons). Shorter costs airtime linearly; longer delays noticing a node that has gone away silently.
3. ~~**How do segments actually join?**~~ Settled in [`channels.md`](channels.md): two interfaces on one router, chosen per destination by cost, with no ranking and no "line damaged" state to detect. What remains open there is the measurement — cross-phase attenuation and real mesh reach.
4. **Does relay election need to exist?** On a broadcast domain where all nodes hear a flood, "each device repeats once" means twenty simultaneous retransmissions of one packet. That is a separate scaling problem in `protocol.md`'s flooding rule, not addressed here. The simulator does not repeat onto the interface a packet arrived on, so it neither shows this cost nor delivers between two nodes that are deaf to each other, even when R7 has found the route.
5. **Nothing on the wire says who should forward a packet.** Every routing table here has a next hop, and the header has no field for it: `SRC` and `DST` are the endpoints. A node that knows C is behind B cannot tell B to relay, or tell the other eighteen not to. Today a table can tell a node *whether* a destination is reachable, at what cost and on which interface, and forwarding is still flooding. Closing this needs either a next-hop address in the header (4 bytes, 13 ms on every packet) or a rule by which receivers elect a relay, and it should be settled together with question 4. **Until it is, this redesign saves airtime on routing but not on delivery.**

---

Last updated: 2026 — REV 0.2
