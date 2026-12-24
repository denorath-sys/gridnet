# GRIDNET Protocol Simulator

A pure-Python, hardware-independent reference implementation of
[`docs/protocol.md`](../../docs/protocol.md). It exists to validate the mesh
routing and store-and-forward logic *before* the hardware prototype exists — the firmware architecture doc lists the protocol
stack as "✅ Complete," but until now that meant "specified in prose,"
not "specified and exercised by running code."

No dependencies beyond the Python 3 standard library. If the `cryptography`
package is installed, the cryptography uses it for speed; otherwise built-in
implementations take over, checked against the same RFC vectors.

## What it implements

- **Packet framing** (`gridnet_sim/packet.py`) — the exact wire format from
  `docs/protocol.md`: preamble/sync/len/src/dst/next/seq/type/payload/CRC16, with
  encode/decode and CRC validation.
- **Hierarchical addressing** (`gridnet_sim/address.py`) — the 4-byte
  `CITY.DISTRICT.BUILDING.UNIT` scheme, including the broadcast address.
- **A discrete-event simulator** (`gridnet_sim/simulator.py`) — simulated
  time, not wall-clock time, so a "7-day" store-and-forward expiry costs
  nothing extra to run.
- **A shared-medium / CSMA-CA model** (`gridnet_sim/medium.py`) — one
  `Medium` per PLC segment or per WiFi mesh: carrier sensing, random backoff,
  and collisions between overlapping transmissions. Simplified (no PHY-level
  bit errors, no capture effect) — it's here to exercise the *link-layer
  contention* the protocol assumes, not to model CENELEC OFDM/FSK.
- **Forwarding + store-and-forward** (`gridnet_sim/node.py`) — a `Node` that
  sends by the cheapest known path on either interface, floods when it has none
  or the path failed, and retries undelivered messages until ACKed or expired.
- **Routing** (`gridnet_sim/routing.py`) — [`docs/routing.md`](../../docs/routing.md)
  REV 0.5: neighbours learned by listening, beacons only from silent nodes,
  `ROUTE` only for what cannot be heard, triggered updates, split horizon,
  poisoning, per-interface costs, and asking for a route nobody offered.

- **Authentication** (`gridnet_sim/auth.py`, `gridnet_sim/ed25519.py`) —
  [`docs/threat-model.md`](../../docs/threat-model.md) REV 0.7: keys pinned on
  first use, conflicts, tiered signing, replay protection across reboots.
- **Limits on strangers** (`gridnet_sim/quota.py`) — the same document's D9.
- **Encryption** (`gridnet_sim/sealing.py`) — D10: messages, app data and their
  acknowledgements are sealed to their recipient.
- **Pairing** (`gridnet_sim/pairing.py`) — [`docs/pairing.md`](../../docs/pairing.md):
  how a Terminal and its Adapter get to know each other.

What it does **not** do, so its results are not read as more than they are:

- **Model contention realistically.** Carrier sensing is instantaneous, so
  airtime figures are channel occupancy, not throughput under load.

## Running it

```bash
cd tools/protocol-sim
python3 run_demo.py --list
python3 run_demo.py routing
python3 -m unittest discover -s tests -v
```

Eight scenarios are in `gridnet_sim/scenarios.py`: `basic-exchange`,
`multihop-flood`, `routing`, `hidden-node`, `broadcast`, `store-and-forward`,
`channel-choice`, `outage`. 185 unit tests in `tests/` cover packet framing, flooding
loop-prevention, store-and-forward, forwarding, attacks, quotas, encryption, pairing and routing, including random topologies
with a node dying and coming back. All are deterministic (seeded RNGs) and
run in a few seconds.

## Findings — and the fixes applied for them (REV 0.5)

Building and extending this surfaced three things about the *documented*
protocol (two REV 0.4 behavioral gaps, one packet type named but never
defined) and two bugs in the simulator's own code, one found while fixing
the other. All five were fixed.

> **Note on #1–3.** These concern the inverter master election protocol,
> which has since been **removed from GRIDNET entirely** — the PLC Adapter
> turned out to have no power source during a grid outage, so it could never
> have run an inverter, and the 24V injection the protocol arbitrated sat
> well outside EN 50065-1's limits. See
> [`docs/plc-adapter-power.md`](../../docs/plc-adapter-power.md). The
> corresponding code, tests and scenarios are gone from this simulator. The
> writeups are kept because the reasoning — about jitter, listen windows and
> shared RNG state — is worth having on the record, and because #5 in
> particular is a general lesson that outlived the feature that exposed it.

### 1. FIXED — Simultaneous grid loss reliably triggered split-brain, not just as an edge case

REV 0.4's initial listen delay was a flat 2 seconds with no jitter. The most
common real-world trigger — an entire building or block losing grid power at
once — meant every device on the segment hit that 2-second timeout at the
*same instant* and every one of them tried to become master simultaneously,
every run. Split-brain detection resolved it correctly (lower address wins),
but that made split-brain the *primary* path for the most common outage
pattern, not a rare fallback — working against the doc's own rationale for
avoiding simultaneous injection ("voltage conflict... signal corruption...
excess current").

**Fix**: `grid_lost()` now uses `LISTEN_DELAY + random(0, LISTEN_JITTER)`
(2s + up to 500ms). Whichever device draws the shortest delay usually
asserts first and the others just hear it — no split-brain needed for the
common case. `scenario_master_election` demonstrates the fixed convergence;
`scenario_master_election_worst_case` / `test_split_brain_still_resolves_ties`
force an exact jitter tie to prove split-brain still works as the residual
safety net, same as REV 0.4.

### 2. FIXED — A new device could steal mastership from a stable, already-elected master

REV 0.4 stated: *"A new device always listens first. If it hears
MASTER_ALIVE, it becomes a slave."* But it used the same 2s window for
joining as for a fresh grid failure — much shorter than the 10s
MASTER_ALIVE interval, so a device joining at an arbitrary moment only had
roughly a 20% chance of its listen window actually overlapping a heartbeat.
The other ~80% of the time, it heard nothing, timed out, and declared itself
master. If its address happened to be lower than the existing master's, it
won the resulting split-brain and forced an already up-and-running master to
step down and resign — a real service interruption caused purely by unlucky
join timing, not any actual fault.

**Fix**: joining is no longer routed through the same short delay as a
self-witnessed grid failure. New method `cold_join()` — for a device
powering on or rejoining while the grid is already off, which can't assume
no master exists — uses `JOIN_LISTEN_DELAY + jitter` (12s, i.e.
`MASTER_ALIVE_INTERVAL + 2s` margin), reliably spanning a full heartbeat
cycle. `scenario_cold_join` and
`TestColdJoin.test_reliably_hears_existing_master_regardless_of_join_timing`
(swept across four join offsets spanning the heartbeat cycle) demonstrate
it now converges every time.
`test_grid_lost_is_the_wrong_call_for_joining_an_existing_segment` is kept
as a regression guard on the API distinction: calling `grid_lost()` instead
of `cold_join()` for a join still reproduces the old bug, which is correct —
that method's short delay is only safe for the scenario it's meant for.

### 3. FIXED (simulator bug, not a protocol issue) — a float-rounding edge case could permanently skip failover

While stress-testing fix #1 across many runs, `_check_master_timeout`
occasionally never triggered failover at all, even 30+ seconds after the
master went silent. Cause: it recomputed `sim.now - last_master_alive_heard
>= MASTER_TIMEOUT`, and floating-point rounding could land that a hair under
30 (observed: `29.999999999999996`), even though the callback is only ever
scheduled for exactly `last_heard + MASTER_TIMEOUT`. Since nothing else ever
rechecked it, the node just stayed `INV_SLAVE` forever, pointing at a master
that was gone. The check was redundant anyway — a matching `_inv_epoch` (the
staleness guard already used everywhere else in this file) already
guarantees no newer heartbeat arrived — so it's removed rather than patched
with an epsilon. Confirmed via a 300-run stress loop with unseeded jitter
after the fix (0 failures, previously ~35% failure rate).

### 4. FIXED (protocol gap) — ROUTE (0x04) was named but never defined

> Superseded: the scheme described here did not scale and was replaced, see
> #6. `Node._advertise_routes` and `Node._on_route` no longer exist.

`docs/protocol.md`'s message-type table listed `ROUTE 0x04 — Routing table
update` alongside the (then-present) MASTER_ALIVE and MASTER_RESIGN types,
but unlike those two — which had full C structs — ROUTE had zero payload
definition anywhere — and "Mesh Routing" claimed every device maintains "a
neighbor table (address, hop count, last seen)" with no mechanism specified
for how a hop count beyond 1 would ever be learned. The simulator's own
flooding logic only ever produced 1-hop `known_nodes` entries
(deliberately segment-scoped) — there was no path to actual
multi-hop reachability info anywhere in this codebase either.

**Fix**: `docs/protocol.md` REV 0.5 now defines ROUTE as a distance-vector
advertisement — `{address:4B, hop_count:1B}` entries, periodic (60s, chosen
for airtime reasons — see the doc), never flooded (each device re-advertises
its own table, RIP-style propagation), with a 15-hop cap and 3-interval
staleness window. Implemented in `Node._advertise_routes` /
`Node._on_route`; `scenario_routing` and `tests/test_routing.py` demonstrate
a 4-node/3-hop chain converging to correct hop counts and next-hops in both
directions.

### 5. FIXED (simulator bug, not a protocol issue) — a shared RNG silently broke already-seeded tests

Wiring up ROUTE's periodic advertisement needed a randomized startup stagger
(so devices booting together don't broadcast in lockstep forever). The first
version drew it from `self._rng` — the same RNG `grid_lost()`/`cold_join()`
use for listen-delay jitter, and the one tests seed for reproducibility. That
extra draw at construction time shifted every subsequent draw from that
stream, silently changing the jitter values the already-passing
then-present inverter-master tests depended on — `test_simultaneous_grid_loss_no_longer_reliably_collides`
started intermittently failing (split-brain rate crept from comfortably under
20% to 23%) with no change to that code at all. Fixed by
giving the ROUTE stagger its own independent `self._route_rng` — sharing a
stateful RNG across unrelated concerns is exactly the kind of coupling that's
invisible until something downstream reads the stream differently.

### 6. FIXED (design) — the routing redesign could not form a route as written

`docs/routing.md` REV 0.1 had a node advertise only "destinations it can reach
that are not directly audible to it". Every route starts with somebody
advertising a node it hears directly, so no route ever started: two phases
joined by one mesh link reached 42 of 90 node pairs. Audibility has to be
judged per interface (90 of 90). `test_bridge_advertises_what_it_hears_on_the_other_interface`.

### 7. FIXED (design) — nodes on one segment that cannot hear each other never found out

The node between them hears both and has no reason to say so. A `ROUTE` entry
at infinite cost now doubles as a question (R7). `scenario_hidden_node`,
`TestAskingForRoutes`.

### 8. FIXED (design) — fixed beacon intervals made one collision permanent

Two stations deaf to each other that once beaconed together did so every 300 s
from then on, and whoever sat between them never heard either. Beacon and sync
intervals now stretch by up to 10% at random. That in turn made "stale after 3
intervals" mean two missed announcements rather than three, which showed up as
routes dropping out on a 10%-loss medium, so the timeouts now allow for it.

### 9. FIXED (design) — nothing on the wire said who should forward

Tables knew the next hop and the header could not carry it. It now has `NEXT`
(`docs/routing.md` R8). `tests/test_forwarding.py`.

### 10. FIXED (design) — a dead link kept being used for a quarter of an hour

`docs/channels.md` C3 has no "line damaged" state and relies on a dead path
no longer being advertised, which takes ~1000 s. Meanwhile every message wasted
its first attempt, and an `ACK` sent over the dead link never arrived at all. A
path is now dropped once flooding has proved the destination is alive.
`TestBrokenLink`.

### 11. FIXED (design) — a broadcast missed whoever was deaf to its sender

Up to half a segment. The usual cure, staying quiet after a few copies, failed
almost as badly (54%) where one node joins two groups. Repeaters now compare
whom they can hear (`docs/routing.md` R9). `TestBroadcast`.

### 12. FIXED (simulator bug) — broadcasts were retried for seven days

A broadcast went into the store-and-forward outbox to wait for an `ACK` that no
broadcast gets, and was flooded again every 30 seconds until it expired.

### 13. FIXED (design) — authentication contradicted itself in four places

Found by reading the design as an attacker and then running one
(`tests/test_auth.py`). Details are in `docs/threat-model.md`:

- Beacons were signed, but any unsigned packet also created a neighbour (D6).
- `ACK`s were never signed, so one forged packet marked a signed call for help as delivered (D2).
- One replay window for everything refused messages that store-and-forward had held for days (D7).
- Duplicates were recognised by number alone, so junk sent under a node's next number got the real packet dropped (D8).

### 14. FIXED (design) — one stranger could make twenty nodes fill the channel

Keys are free, and every new one got its broadcasts repeated by everybody. A
modified node using 4.7% of the channel for itself cost the others 97% where
nodes are deaf to each other. `docs/threat-model.md` D9 has the limits. The
first version of them was itself wrong: it rationed a node's answers to
`IDENT_REQ` as if one served every asker, and signed messages between distant
nodes went undelivered. Random topologies found that; the unit tests had not.

### 15. FIXED (design) — a relay could decide who may be heard

A relay that had pinned a different key for the sender dropped that sender's
signed packets, including those between two others. Encryption brought it to
light: when a distant node's module was replaced, the bridge in between
withheld the new key from exactly those who needed to be told. Relays now carry
such packets as a stranger's and leave the judgement to the recipient.

### 16. FIXED (design) — the longest packets did not fit the modem

The specification allowed 256 bytes of payload, up to 341 bytes for the modem to
carry with header, signature and CRC. The ST7580 delivers at most
251. Nothing here noticed, because the simulated medium takes any length. It
came up when the format was written in C. Payloads are now at most 230 bytes, 166 if signed.

### 17. FIXED (design) — the router could remember without limit

Neighbours and routes were bounded, and what is left of them was not. Every
route a neighbour announces and takes back leaves a poison to repeat for 11
minutes, every unsigned packet left the name it carried, every question the
destination asked for. A PC does not notice; a microcontroller with 32 KB has to
say how much. All of it now fits 256 addresses, see
[`docs/routing.md`](../../docs/routing.md), "Memory".

Two smaller things came up in the same work: giving up on a neighbour kept the
routes through it, and a node that several others asked for at once sent as many
beacons.

### 18. FIXED (design) — undeliverable messages took the channel with them

A message was retried every 30 seconds for seven days. Twenty of them for a
neighbour who had gone away filled 14.6% of a 2.4 kbps segment the whole time;
now it is 1.0%. Retries slow down to one per 16 minutes, and hearing from the
destination, or of a route to it, starts them again. The first version doubled
the wait from the first retry on, and getting around a dead path, which can take
four attempts, became much slower. So the first four are still 30 s apart.
`TestRetries`.

Two more things came up in writing the node in C. Waiting messages were lost in
a reboot, and most of what a node remembers about packets had no limit.

### 19. FIXED (design) — a recorded message was news again after a reboot

The numbers of delivered messages were kept in RAM only. A message recorded a
hundred days earlier was ignored by a node that had been running, and shown as
new by the same node after a restart. They are in flash now (`docs/threat-model.md` D7). Found in writing this part in C,
as were three smaller ones: those numbers were limited per sender, not in all;
key conflicts were not limited; and the hours that make an acquaintance passed
to whoever got the address next.
`TestReplay`, `TestAcquaintance`.

### 20. FIXED (design) — a power cut could lose a message that was acknowledged

The first fix for 19 wrote a message's number down before the message was stored.
If the power failed in between, the message was acknowledged when its sender tried
again, as one already delivered, and nobody ever saw it. Now it is stored, then
its number, then acknowledged. A receiver that cannot store it stays silent, and
the sender keeps trying. Also new: limits on how many messages are taken, because
each one wears out the flash. `TestReplay`, `TestMessages`.

### 21. FIXED (design) — without mains only the next two flats could be reached

The Adapter was the node, and it has no battery. Letting the Terminal be one as
well ([`docs/channels.md`](../../docs/channels.md) C5) was not enough: with radio
between adjacent flats only, a row of six delivered every message to the next
flat, those to the second after a while, and none further than that, ever. A route
learned on the mesh is never advertised on the mesh, and floods were repeated only
on the *other* interface. With mains the powerline had hidden this. Now everyone
repeats a flood once on the mesh (R10); `tests/test_outage.py` turns the mains off
and on again.

## Assumptions made where the docs didn't specify a value

- **Dedup / relay window**: 15 seconds — how long a node remembers a
  `(src, seq)` it has already relayed, so it doesn't repeat itself. Not
  specified in `docs/protocol.md`; chosen shorter than the retry interval so
  a legitimate retry isn't mistaken for a duplicate and silently dropped by
  intermediate relays.
- **Store-and-forward retry interval**: 30 seconds at first, 16 minutes in the
  end; see finding 18.
- **First announcement**: within 30 seconds of boot.
- **ACK payload**: the 4-byte `SEQ` being acknowledged.

## Repository layout

```
tools/protocol-sim/
├── README.md              (this file)
├── run_demo.py             CLI entry point
├── gridnet_sim/
│   ├── address.py          4-byte hierarchical addressing
│   ├── auth.py             key pinning, verdicts, replay protection
│   ├── ed25519.py          RFC 8032 signatures
│   ├── quota.py            how much airtime others may cost us
│   ├── crc16.py             CRC16/CCITT-FALSE
│   ├── packet.py             wire framing, encode/decode
│   ├── pairing.py          a Terminal and its Adapter meet
│   ├── medium.py              shared broadcast channel, CSMA/CA, collisions
│   ├── inbox.py                received messages, until the Terminal fetches them
│   ├── node.py                 forwarding, flooding, store-and-forward
│   ├── sealing.py          X25519 and ChaCha20-Poly1305
│   ├── routing.py              neighbours, beacons, ROUTE
│   ├── scenarios.py             seven runnable demonstrations
│   └── simulator.py              discrete-event core
└── tests/
    ├── test_auth.py
    ├── test_inbox.py
    ├── test_ed25519.py
    ├── test_quota.py
    ├── test_sealing.py
    ├── test_outage.py
    ├── test_packet.py
    ├── test_pairing.py
    ├── test_flooding.py
    ├── test_forwarding.py
    ├── test_routing.py
    └── test_store_and_forward.py
```
