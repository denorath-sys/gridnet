# GRIDNET — The Two Channels

**REV 0.6**

[`protocol.md`](protocol.md) ranks the channels: powerline first, Wi-Fi mesh
second, the mesh used when "line damaged or PLC failed". The README frames
the mesh the same way — a fallback.

That framing is wrong, and [`routing.md`](routing.md) is what exposed it. If
PLC stops at the distribution transformer, the mesh is not a backup for the
powerline; it is the only thing that joins anything the powerline cannot.

This document works out what each channel actually reaches, and what the
routing layer should do with two interfaces instead of a ranked pair.

REV 0.6 adds C6, a common clock, so that Terminals can sleep in an outage.

C3 to C5 are implemented in [`tools/protocol-sim`](../tools/protocol-sim/) and in
C in [`firmware/src`](../firmware/src/), which has not run on hardware. Running them showed that "a path that stops working simply
stops being advertised" is too slow by itself: a neighbour takes about 1000 s
to go stale. A failed delivery now drops the path at the first retry
([`routing.md`](routing.md) R8).

## Wi-Fi is doing two unrelated jobs

The README's diagram runs them together:

```
Normal mode:  [Terminal] ←WiFi→ [PLC Adapter] ←powerline→ [neighbor's adapter] ←WiFi→ [neighbor's Terminal]
```

Both arrows say "WiFi" and they are not the same thing.

**W1 — the tether.** A Terminal reaching its *own* Adapter. The Adapter is
an access point; the Terminal associates with it. This is a private
point-to-point link to the node's own modem, conceptually a cable that
happens to be radio. It carries no one else's traffic. Since REV 0.2 it is an
interface to the router all the same, because both ends are nodes (C5).

**W2 — the mesh.** A node reaching *other people's* nodes over ESP-NOW.
This is a genuine second routing interface, and it is the one the README
calls a fallback.

Conflating them is why the mesh reads as an emergency measure. W1 is
always in use, so "Wi-Fi" looks like it is already accounted for.

## What each channel actually reaches

**PLC reaches electrical neighbours. The mesh reaches physical neighbours.
These are not the same set, and neither contains the other.**

That is the whole point, and it is why one cannot be a fallback for the
other.

### PLC's boundaries

| Boundary | Effect |
|---|---|
| **MV/LV distribution transformer** | CENELEC-band signals are attenuated heavily crossing it. Treat a segment as isolated; this design fits no transformer coupler. |
| **Phase** | LV distribution is three-phase and households sit on one of L1/L2/L3. This Adapter couples L-to-N through a Schuko plug, so it transmits on one phase. Cross-phase coupling exists — through the transformer and through connected loads — but with substantial additional attenuation, commonly cited in the 20–40 dB range and highly variable. |

The second one matters more than the first for the use case this project
describes. A transformer district in a European city typically covers a
street or several buildings, so "my neighbourhood" is often within one
segment. But **within a single building, the three phases can partition the
network into up to three groups that barely hear each other** — and the
flats in those groups are interleaved, not separated.

### The mesh's boundary

Physical distance and walls. ESP32-C3 at 2.4 GHz with a ≤2.33 dBi antenna
reaches adjacent and vertically-stacked flats; it does not reach the far end
of a street.

### Why they compose well

The most common way PLC connectivity fails inside a building is **the
neighbour is on another phase** — and that is exactly the case where
physical adjacency holds and the mesh works. The mesh's reach is not a
weaker version of PLC's; it is orthogonal to it, and it covers PLC's
most likely gap.

## The energy argument points the same way

> Written while the Adapter could be fed from the Terminal by cable. Since REV 0.5 it cannot, and in an outage there is
> only the mesh. The comparison stays as the reason why little is lost by that.

During a grid outage the Adapter runs from the Terminal's battery, so both
channels draw from the same 24.8 Wh. Using [`plc-adapter-power.md`](plc-adapter-power.md)'s
own figures:

| | Power | Rate | Marginal energy per bit |
|---|---|---|---|
| PLC transmit, battery, reduced `TX_GAIN` | 2.7 W (0.5 W idle → 2.2 W marginal) | 2.4 kbps | ~0.92 mJ/bit |
| ESP32-C3 with traffic | ~0.4 W, **already being spent** | ESP-NOW, unmeasured | ≲0.004 mJ/bit |

Two to three orders of magnitude, and robust to pessimistic assumptions —
even charging the mesh its full 0.4 W and assuming only 100 kbps effective
throughput, it still comes out over 200× cheaper per bit.

The reason is that **the radio is already on**. W1 keeps the Adapter's
ESP32-C3 up as an access point at ~400 mW whether or not anyone meshes over
it, and that 400 mW is already the dominant term in the Adapter's 0.5 W
idle draw. Peering with neighbouring Adapters on the same radio adds
almost nothing.

So in an outage — the scenario this project exists for — the channel the
current design treats as an emergency fallback is the cheaper one to use,
and the expensive one is the default.

## Decisions

### C1 — With mains, the mesh is the Adapter's work

Both units have an ESP32-C3. While the Adapter has power, the mesh should run
on its one:

- **Its position is fixed and known.** It is in a wall socket. The Terminal is carried around, closed, and switched off.
- **Its radio is already an AP and already powered** for W1.
- **It is present when the Terminal is not**, which matters for a network whose store-and-forward relays traffic for seven days.

The Terminal reaches the mesh through its own Adapter over W1, so this costs
the Terminal nothing. **Without mains none of the three holds.** The Adapter has
no battery. REV 0.1 stopped here, and so everybody who had not plugged in a cable
was cut off, with a charged battery and a working radio in their hands. That is
C5.

### C2 — All Adapters use one fixed Wi-Fi channel

ESP-NOW peers must sit on the same Wi-Fi channel, and a device acting as an
AP has its channel fixed by that role. If every Adapter picks its own
channel, W1 and W2 cannot both work: two Adapters serving their Terminals on
channels 6 and 11 cannot peer with each other.

So the Adapter's AP channel is a network-wide constant, not a per-device
choice. **It is channel 6**: allowed everywhere, and not at the edge of the band, where
some countries want less power.

The cost is real and should be stated: in a dense building every GRIDNET
Adapter contends on one 2.4 GHz channel, alongside whatever else is there.
GRIDNET's own traffic is kilobits, so this is tolerable, but it is a
deliberate trade rather than a free choice.

### C3 — Two interfaces, one router — not a priority list

This replaces `protocol.md`'s Automatic Channel Selection table.

A node has two routing interfaces, `PLC` and `MESH`. Neighbours are
discovered independently on each — passively, per [`routing.md`](routing.md)
— and a neighbour may appear on one, the other, or both. Destination
selection is per destination, by metric. There is no global ranking, and no
"the wire is damaged" state to detect: a PLC path that stops working simply
stops being advertised, and the mesh path wins on its own.

This is also what makes [`routing.md`](routing.md)'s per-interface split
horizon meaningful — there are now genuinely two interfaces for it to apply
to.

### C4 — `hop_count` becomes a cost, in the same byte

A hop is not a hop. One PLC hop and one mesh hop differ by roughly two
orders of magnitude in both throughput and energy, so counting them equally
would make the router prefer a slow, expensive one-hop PLC path over a fast,
cheap two-hop mesh path.

`RouteEntry`'s existing 1-byte field is reinterpreted — no format change,
still 5 bytes per entry:

| | Cost |
|---|---|
| Mesh hop | 1 |
| PLC hop | 4 |
| Unreachable (poison) | 64 |

Valid costs are 0–63, which allows fifteen PLC hops or sixty-three mesh
hops before the loop-prevention cap bites. This supersedes
[`routing.md`](routing.md)'s hop cap of 15 and poison value of 16.

**The link between a Terminal and its Adapter costs 1 as well.**

**4:1 is deliberately conservative**, and not derived from the ~200×
throughput ratio. Metric ratios that large would send traffic down
arbitrarily long mesh chains, where each extra hop adds latency, another
relay that must be awake, and another chance to fail. 4:1 means "accept up
to three extra mesh hops to avoid one PLC hop", which is enough to prefer
the mesh in the case that actually matters — a neighbour on another phase,
one mesh hop away — without chasing it across a building. It should be
retuned once mesh reach and ESP-NOW throughput have been measured.

### C5 — The Terminal is a node of its own (REV 0.2)

**The Terminal has to carry on alone when the lights go out.** So everything that
belongs to a person is in the Terminal: the address, the private key, the
messages sent and received. The Adapter is a second, separate node, with an
address and a key of its own, that forwards for others and joins the wire to the
radio.

They must not share a key. Each would count its packets by itself, and a number
used twice gives away encrypted text ([`threat-model.md`](threat-model.md) D10).

| Interface | Adapter | Terminal, link up | Terminal, link down |
|---|---|---|---|
| `PLC` | yes | – | – |
| `MESH` | yes | off | **on** |
| `LINK`, to the other of the pair | yes | yes | – |

- **Link up: the Adapter works, the Terminal rests.** Its only neighbour is its Adapter, which advertises it on the wire and on the mesh like anything heard on another interface. The Terminal forwards nothing, and its radio can sleep between the access point's beacons.
- **Link down: the Terminal turns the mesh on** and forwards for others like an Adapter does. To the rest of the network a node has gone silent and another can be heard. There is nothing to hand over and nothing to agree on, because the Terminal was a whole node all along.
- **If mains fails, the Adapter says so.** A capacitor keeps it alive for some seconds more ([`plc-adapter-power.md`](plc-adapter-power.md)). It tells its Terminals, says goodbye on the mesh, and is gone.
- **The link comes back** with the mains: the Terminal says goodbye on the mesh ([`routing.md`](routing.md) R11) and turns it off again.
- **Away from home** is the same as an outage.

How the two get to know each other, and what keeps others off the link, is in
[`pairing.md`](pairing.md).

**What tells them apart** ([`link.c`](../firmware/src/unit/link.c)) is what the Adapter says before it goes, and otherwise whether it answers. The Terminal says two bytes to it every 5 s. The link
counts as up when it has worked for 3 s, and as down when it has not for 8 s. If the Wi-Fi association is lost, it stops at
once; an Adapter that stays associated but says nothing for 17 s has hung, and the Terminal leaves it alone for a
minute. An Adapter without mains says two other bytes, and the Terminal turns to the mesh at once and leaves that Adapter alone for 8 s. It looks for its Adapters every 10 s.

**On the link** a packet travels without its CRC, directly in an Ethernet frame of type 0x88B5. There is no IP. Terminals
that share an Adapter do not hear each other, so the Adapter passes what one of them sends to the others at once.
To the router that is what it takes for granted: that all on one interface hear each other.

**In the simulator**, with radio reaching only the flats beside, above and below:

| 36 flats, no mains | Delivered |
|---|---|
| The REV 0.1 design | nothing: the Terminals do not mesh |
| The same, if the Terminals had meshed | only to flats at most 2 away |
| C5, with [`routing.md`](routing.md) R10 | all 144 messages there a minute after the last was sent, also with 15% of receptions lost |

With 60 flats it was 180 of 180, and in seven hours the radio channel was in use
for one minute.

**What it costs.** A Terminal that is switched off receives nothing: the sender
keeps the message and tries for seven days. Until C6 the radio had to listen all
the time with the link down, and the battery was empty after two days. And the
mesh in an outage is as dense as there are Terminals switched on.

### C6 — The mesh listens together (REV 0.6)

No access point holds a frame back on the mesh, so whoever sleeps misses it. Therefore **all sleep and
wake up at the same time** ([`rhythm.c`](../firmware/src/unit/rhythm.h)). Every 2 s all listen for 100 ms, and 30 ms
before and after, because clocks differ. Packets go out only then, also those of Adapters, which listen all the time.

**The common clock.** A frame says the time: `GNT1`, one byte for how many hops are to stay awake (see below), and 8 bytes
of milliseconds, big-endian. That is not a packet of [`protocol.md`](protocol.md) and nobody passes it on.

- **Whoever hears a clock that is ahead sets its own to it.** So all follow the one that has run longest, without choosing anybody. A clock starts with 0 when the node starts.
- **In each window one of those in earshot says the time**, at a random moment. The others then keep quiet.
- **Two groups that wake at different times** find each other because everybody listens for a whole 2 s every two minutes. Whoever changes its clock also says the new time three times at the old moment, for those left behind.
- **Whoever has just been switched on** listens for 2.5 s before it sends anything.
- **Whoever hears nobody** listens for longer in each window, up to 100 ms before and after.

**A message does not wait 2 s at each hop.** Who has one to send, or three packets of any kind, or one that found no
room, sets the byte to 6. Whoever hears that listens until the end of the next window and says it again with one less. So the way is
awake before the message comes, and the rest of the mesh sleeps on.

**What strangers can do with it.** The frame is not signed: a signature would be five times as long as the frame, sent
every 2 s, and would not say whether the time is right. See [`threat-model.md`](threat-model.md).

**Pairing** does not wait for windows: both listen all the time then.

**In [`stress_rhythm.c`](../firmware/tests/stress_rhythm.c)**, the firmware for 36 flats as in C5, with clocks
that are wrong by up to 0.1 %, collisions, and 5 % of receptions lost:

| | Listening always | C6 |
|---|---|---|
| The radio listens | 100 % of the time | 10 % |
| A single message to anybody, there and back, half of them within | 1 to 1.5 s | 2 to 3.5 s |
| 144 messages at once: 95 % there and confirmed after | 45 to 70 s | 50 to 100 s |
| The same with 15 % lost | about 100 s | 70 to 130 s |
| Two houses with different clocks have one | – | 1 to 80 s after they can hear each other |

A few of many messages sent at once collide each time and wait for a later repetition, some for minutes. That is so
without C6 as well.

## What this does not settle

**Nothing here is measured.** Cross-phase attenuation, mesh reach through
real walls, and ESP-NOW's effective throughput for small frames are all
taken from general knowledge and datasheet-class reasoning. All three want
the same prototype survey that [`routing.md`](routing.md) already asks for.

**Wi-Fi weakens the threat model's physical anchor.**
[`threat-model.md`](threat-model.md) leans on the fact that transmitting
requires being plugged into the same conductor. Radio crosses walls and
reaches the street, so the mesh interface has a wider adversary set than the
PLC one. Per-neighbour quotas should be tighter on `MESH` than on `PLC`, and
that is unspecified.

**The README's premise needs rewording, not just its diagram.** "Communicate
over the power grid" is accurate for one transformer district and one phase
within it. Everything beyond that is radio.

---

Last updated: 2026 — REV 0.6
