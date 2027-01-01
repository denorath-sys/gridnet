# SPDX-License-Identifier: GPL-3.0-only
"""Routing control plane (docs/routing.md): passive neighbour discovery,
beacons, and a distance-vector table that only talks about what cannot be
heard.

A Router owns no transmitter. The Node hands it every frame that arrives and
every fact about what the node itself transmitted; it hands back ROUTE and
BEACON payloads through the `send` callback.
"""

from __future__ import annotations

import random
import struct
import zlib
from dataclasses import dataclass, field
from typing import Callable, Dict, Iterable, Iterator, List, Optional, Set, Tuple

from .address import Address
from .medium import Medium
from .packet import MAX_SIGNED_PAYLOAD, MessageType, Packet

# Added to every beacon and sync interval, as a fraction of it. Without it, two
# stations that cannot hear each other and once transmitted together would do
# so on every interval after, and whoever sits between them would never
# receive either: carrier sensing cannot separate hidden terminals.
TIMER_JITTER = 0.1

# Bounds on what strangers can put in our tables (docs/threat-model.md D9).
MAX_STRANGE_NEIGHBOURS = 64  # per interface
MAX_ROUTES = 192
MAX_STRANGE_ROUTES = 96  # of those, through neighbours that are strangers

# Every address we remember anything about, on any interface: neighbours,
# routes, and lost destinations whose poison is still being repeated. The
# firmware keeps one 38-byte record for each. Strangers can take up at most
# 2 x 64 + 96 of them.
MAX_DESTINATIONS = 256
MAX_ASKED = 16  # destinations we remember asking for, or refusing, lately


def _stale_after(interval: float) -> float:
    """Long enough that three announcements in a row have to go missing, even
    if jitter stretched all three. 3 x interval flat allows only two."""
    return 3 * interval * (1 + TIMER_JITTER) + 10.0


# --- Liveness (R2) ---
BEACON_INTERVAL = 300.0
NEIGHBOUR_STALE = _stale_after(BEACON_INTERVAL)
# The first announcement, an IDENT if nobody has met this node yet, comes soon
# after boot so that arrival does not wait 300s.
BOOT_BEACON_WINDOW = 30.0

# --- ROUTE timing (R4) ---
SYNC_INTERVAL = 600.0
ROUTE_STALE = _stale_after(SYNC_INTERVAL)
TRIGGER_DELAY_MIN = 1.0
TRIGGER_DELAY_MAX = 5.0
TRIGGER_MIN_INTERVAL = 30.0

# --- Metric (R6) ---
COST_INFINITY = 64

# --- Asking for a route (R7) ---
QUERY_INTERVAL = 600.0  # per destination: a node that does not exist gets asked for at most this often
WANTED_LIFETIME = ROUTE_STALE

SWEEP_INTERVAL = 60.0  # local housekeeping, costs no airtime

ROUTE_ENTRY_SIZE = 5  # 4-byte address + 1-byte cost
MAX_ROUTE_ENTRIES = MAX_SIGNED_PAYLOAD // ROUTE_ENTRY_SIZE

_NEVER = float("-inf")
_EPSILON = 1e-6


def pack_route_entries(entries: Iterable[Tuple[Address, int]]) -> bytes:
    return b"".join(addr.to_bytes() + struct.pack("B", cost) for addr, cost in entries)


def unpack_route_entries(payload: bytes) -> Iterator[Tuple[Address, int]]:
    usable = len(payload) - (len(payload) % ROUTE_ENTRY_SIZE)
    for offset in range(0, usable, ROUTE_ENTRY_SIZE):
        yield Address.from_bytes(payload[offset : offset + 4]), payload[offset + 4]


@dataclass(eq=False)
class Interface:
    """Everything the router knows about one medium it is attached to."""

    medium: Medium
    neighbours: Dict[Address, float] = field(default_factory=dict)  # directly audible -> last heard, proven
    overheard: Dict[Address, float] = field(default_factory=dict)  # of those: last heard, signed or not
    advertised: Dict[Address, int] = field(default_factory=dict)  # what we last told this medium
    withdrawn: Dict[Address, float] = field(default_factory=dict)  # poisoned -> repeat in syncs until
    wanted: Dict[Address, float] = field(default_factory=dict)  # audible to us, but someone asked -> until
    pending: Set[Address] = field(default_factory=set)  # changed since last advertised
    answers: Set[Address] = field(default_factory=set)  # owed to someone who asked, changed or not
    up: bool = True
    flush_scheduled: bool = False
    announce_scheduled: bool = False
    last_triggered: float = _NEVER
    last_transmit: float = _NEVER  # our last own, signed transmission: what a beacon would only repeat


@dataclass(eq=False)
class RouteEntry:
    cost: int
    next_hop: Address
    interface: Interface
    last_seen: float


@dataclass(frozen=True)
class Path:
    cost: int
    next_hop: Address
    medium: Medium


class Router:
    def __init__(
        self,
        sim,
        address: Address,
        rng: random.Random,
        send: Callable[[Medium, MessageType, bytes], None],
        is_acquaintance: Callable[[Address], bool] = lambda addr: False,
        may_refuse: Callable[[], bool] = lambda: True,
        on_new_route: Callable[[Address], None] = lambda addr: None,
    ) -> None:
        self.sim = sim
        self.address = address
        self.interfaces: List[Interface] = []
        self.table: Dict[Address, RouteEntry] = {}  # remote destinations; neighbours are not in here
        self._rng = rng
        self._send = send
        self._is_acquaintance = is_acquaintance
        self._may_refuse = may_refuse
        self._on_new_route = on_new_route
        self._last_query: Dict[Address, float] = {}
        self._last_refusal: Dict[Address, float] = {}
        sim.schedule(SWEEP_INTERVAL, self._sweep)

    def attach(self, medium: Medium) -> None:
        iface = Interface(medium)
        self.interfaces.append(iface)
        self.sim.schedule(self._rng.uniform(0, BOOT_BEACON_WINDOW), lambda: self._beacon(iface))
        # Staggered over a full interval so nodes that boot together do not
        # sync in lockstep forever after.
        self.sim.schedule(self._rng.uniform(0, SYNC_INTERVAL), lambda: self._sync(iface))

    def switch(self, medium: Medium, up: bool) -> None:
        """The link is gone, or back (docs/channels.md C5). Nobody is heard on
        one that is gone, and nothing is said there."""
        iface = self._interface(medium)
        if up == iface.up:
            return
        iface.up = up
        if up:
            for addr in set(self.table).union(*(i.neighbours for i in self.interfaces)):
                iface.pending.add(addr)
            self._schedule_flush(iface)
            if not iface.announce_scheduled:
                iface.announce_scheduled = True
                self.sim.schedule(self._rng.uniform(0, TRIGGER_DELAY_MIN), lambda: self._answer_for_ourselves(iface))
            return
        for addr in list(iface.neighbours):
            self._forget_neighbour(addr, iface)
        for memory in (iface.advertised, iface.withdrawn, iface.wanted, iface.pending, iface.answers):
            memory.clear()

    def leave(self, medium: Medium) -> None:
        """We switch it off ourselves, so we can say so (R11). Otherwise the
        others would go on sending there until we are stale."""
        if self._interface(medium).up:
            self._send(medium, MessageType.ROUTE, pack_route_entries([(self.address, COST_INFINITY)]))
            self.switch(medium, False)

    # ------------------------------------------------------------------ #
    # What is reachable
    # ------------------------------------------------------------------ #

    def hears(self, addr: Address, medium: Medium) -> bool:
        return self._audible(addr, self._interface(medium))

    def audible_digest(self, medium: Medium) -> Address:
        """CRC-32 over the sorted addresses of everyone in earshot on
        `medium`, this node included (R9). Two stations with the same digest
        reach exactly the same stations. An Address only because it travels in
        the header's NEXT field."""
        iface = self._interface(medium)
        group = {self.address} | {a for a in iface.neighbours if self._audible(a, iface)}
        crc = zlib.crc32(b"".join(a.to_bytes() for a in sorted(group)))
        return Address.from_bytes(struct.pack(">I", crc))

    def path_to(self, addr: Address) -> Optional[Path]:
        """Cheapest known way to `addr`, directly or through a neighbour."""
        paths = [Path(i.medium.hop_cost, addr, i.medium) for i in self.interfaces if self._audible(addr, i)]
        entry = self.table.get(addr)
        if entry is not None:
            paths.append(Path(entry.cost, entry.next_hop, entry.interface.medium))
        return min(paths, key=lambda p: p.cost, default=None)

    def _interface(self, medium: Medium) -> Interface:
        return next(i for i in self.interfaces if i.medium is medium)

    def _audible(self, addr: Address, iface: Interface) -> bool:
        return self.sim.now - iface.neighbours.get(addr, _NEVER) <= NEIGHBOUR_STALE

    def _offer(self, addr: Address, iface: Interface) -> Optional[int]:
        """The cost we would advertise for `addr` on `iface`, or None to stay
        silent about it.

        Silent if it is audible *on that interface* — whoever hears us most
        likely hears it too (R3) — unless someone there has said otherwise
        (R7). Silent if we only know it through that interface (R5, split
        horizon). Being audible to us on some *other* interface is the reason
        to advertise it, not a reason not to: nobody else can.
        """
        costs = [o.medium.hop_cost for o in self.interfaces if o is not iface and self._audible(addr, o)]
        entry = self.table.get(addr)
        if entry is not None and entry.interface is not iface:
            costs.append(entry.cost)
        if self._audible(addr, iface):
            if self.sim.now >= iface.wanted.get(addr, _NEVER):
                return None
            costs.append(iface.medium.hop_cost)
        return min(costs, default=None)

    # ------------------------------------------------------------------ #
    # Listening
    # ------------------------------------------------------------------ #

    def on_transmit(self, medium: Medium) -> None:
        """This node put a signed packet of its own on `medium`."""
        self._interface(medium).last_transmit = self.sim.now

    def on_overheard(self, pkt: Packet, medium: Medium) -> None:
        """Somebody using the name pkt.src is in earshot. Enough to excuse a
        lost packet (see distrust), not to believe in a neighbour."""
        iface = self._interface(medium)
        if not pkt.relayed and pkt.src in iface.neighbours:
            iface.overheard[pkt.src] = self.sim.now

    def on_receive(self, pkt: Packet, medium: Medium) -> None:
        """Passive discovery (R1): whoever transmitted this is one hop away.
        A relayed packet names its originator, not its transmitter, so it says
        nothing about who is in earshot. Only for packets with a verified
        signature that are not replays: otherwise anyone could conjure up
        neighbours, and signing beacons would achieve nothing."""
        iface = self._interface(medium)
        if pkt.relayed or not iface.up:
            return
        new = not self._audible(pkt.src, iface)
        if new and not self._is_acquaintance(pkt.src):
            strangers = sum(not self._is_acquaintance(a) for a in iface.neighbours)
            if strangers >= MAX_STRANGE_NEIGHBOURS:
                return
        if new and not self._make_room_for(pkt.src):
            return
        iface.neighbours[pkt.src] = iface.overheard[pkt.src] = self.sim.now
        if new:
            self.sim.log(f"{self.address}: hears {pkt.src} on {medium.name}")
            entry = self.table.get(pkt.src)
            if entry is not None and entry.cost >= medium.hop_cost:
                del self.table[pkt.src]
            self._changed(pkt.src)

    def on_route(self, pkt: Packet, medium: Medium) -> None:
        iface = self._interface(medium)
        if not self._audible(pkt.src, iface):
            return  # no room for this neighbour, so none for what it knows
        for addr, cost in unpack_route_entries(pkt.payload):
            if addr == self.address:
                recently = self.sim.now - iface.last_transmit < TRIGGER_MIN_INTERVAL
                if cost >= COST_INFINITY and not recently and not iface.announce_scheduled:
                    iface.announce_scheduled = True
                    self.sim.schedule(self._rng.uniform(0, TRIGGER_DELAY_MIN), lambda: self._answer_for_ourselves(iface))
                continue
            if addr == pkt.src and cost >= COST_INFINITY:  # it says goodbye (R11)
                self._forget_neighbour(addr, iface)
                return
            self._stand_down(addr, cost, iface)
            total = cost + medium.hop_cost
            if total < COST_INFINITY:
                self._learn(addr, total, pkt.src, iface)
            else:
                self._unlearn(addr, pkt.src, iface)
                if cost >= COST_INFINITY:
                    self._answer(addr, iface)

    def _learn(self, addr: Address, cost: int, via: Address, iface: Interface) -> None:
        entry = self.table.get(addr)
        ours = entry is not None and entry.next_hop == via and entry.interface is iface
        if any(self._audible(addr, i) and i.medium.hop_cost <= cost for i in self.interfaces):
            if ours:
                self._unlearn(addr, via, iface)
            return
        if entry is not None and not ours and cost >= entry.cost:
            return
        if entry is None and not (self._room_for_route_via(via) and self._make_room_for(addr)):
            return
        self.table[addr] = RouteEntry(cost=cost, next_hop=via, interface=iface, last_seen=self.sim.now)
        if entry is None or entry.cost != cost or not ours:
            self.sim.log(f"{self.address}: route to {addr} via {via} on {iface.medium.name}, cost {cost}")
            self._changed(addr)
        if entry is None:
            self._on_new_route(addr)

    def _room_for_route_via(self, neighbour: Address) -> bool:
        if len(self.table) >= MAX_ROUTES:
            return False
        if self._is_acquaintance(neighbour):
            return True
        return sum(not self._is_acquaintance(e.next_hop) for e in self.table.values()) < MAX_STRANGE_ROUTES

    def _make_room_for(self, addr: Address) -> bool:
        """May we start remembering `addr`? If we are full, the lost
        destination that would be forgotten soonest makes room, unless its
        loss has yet to be advertised."""
        known = set(self.table)
        for i in self.interfaces:
            known.update(i.neighbours, i.advertised, i.withdrawn, i.wanted, i.pending, i.answers)
        if addr in known or len(known) < MAX_DESTINATIONS:
            return True
        lost = known.difference(self.table, *(i.neighbours for i in self.interfaces), *(i.pending for i in self.interfaces))
        if not lost:
            return False

        def until(a: Address) -> float:
            return max(max(i.withdrawn.get(a, _NEVER), i.wanted.get(a, _NEVER)) for i in self.interfaces)

        victim = min(lost, key=lambda a: (until(a), a))
        for i in self.interfaces:
            for memory in (i.advertised, i.withdrawn, i.wanted):
                memory.pop(victim, None)
            i.answers.discard(victim)
        return True

    def _forget_neighbour(self, addr: Address, iface: Interface) -> None:
        """And everything routed through it."""
        del iface.neighbours[addr]
        del iface.overheard[addr]
        for dest, entry in list(self.table.items()):
            if entry.next_hop == addr and entry.interface is iface:
                self._unlearn(dest, addr, iface)
        self._changed(addr)

    def _unlearn(self, addr: Address, via: Address, iface: Interface) -> None:
        entry = self.table.get(addr)
        if entry is not None and entry.next_hop == via and entry.interface is iface:
            del self.table[addr]
            self.sim.log(f"{self.address}: lost route to {addr} via {via}")
            self._changed(addr)

    # ------------------------------------------------------------------ #
    # Asking and answering (R7)
    # ------------------------------------------------------------------ #

    def query(self, addr: Address) -> None:
        """Say on every interface that we cannot reach `addr`. An entry at
        infinity is a poison and a question at once: anyone routing through us
        must stop, and anyone with another way should speak up."""
        if self.sim.now - self._last_query.get(addr, _NEVER) < QUERY_INTERVAL:
            return
        self._note(self._last_query, addr)
        self.sim.log(f"{self.address}: asking for a route to {addr}")
        for iface in self.interfaces:
            if iface.up:
                self._send(iface.medium, MessageType.ROUTE, pack_route_entries([(addr, COST_INFINITY)]))

    def refuse(self, addr: Address, medium: Medium) -> None:
        """Someone on `medium` handed us a packet for a place we cannot reach:
        they missed the poison. Say it again."""
        if not self._interface(medium).up:
            return
        if self.sim.now - self._last_refusal.get(addr, _NEVER) < TRIGGER_MIN_INTERVAL or not self._may_refuse():
            return
        self._note(self._last_refusal, addr)
        self._send(medium, MessageType.ROUTE, pack_route_entries([(addr, COST_INFINITY)]))

    def _note(self, asked: Dict[Address, float], addr: Address) -> None:
        if addr not in asked and len(asked) >= MAX_ASKED:
            del asked[min(asked, key=lambda a: (asked[a], a))]
        asked[addr] = self.sim.now

    def distrust(self, addr: Address, path: Path, since: float) -> None:
        """A packet sent to `addr` along `path` at time `since` got no answer,
        and flooding then did: the destination is fine and the path is not.
        Waiting for it to go stale would cost every message a failed attempt
        for up to NEIGHBOUR_STALE. Hearing the next hop again undoes this."""
        iface = self._interface(path.medium)
        if iface.overheard.get(path.next_hop, _NEVER) > since:
            return  # still there; the packet was just lost
        self.sim.log(f"{self.address}: gives up on {path.next_hop} on {path.medium.name}")
        if path.next_hop == addr:
            if addr in iface.neighbours:
                self._forget_neighbour(addr, iface)
        else:
            self._unlearn(addr, path.next_hop, iface)

    def _answer(self, addr: Address, iface: Interface) -> None:
        if self._audible(addr, iface):
            iface.wanted[addr] = self.sim.now + WANTED_LIFETIME
        if self._offer(addr, iface) is not None:
            iface.answers.add(addr)
            self._schedule_flush(iface)

    def _stand_down(self, addr: Address, cost: int, iface: Interface) -> None:
        """Someone on `iface` just offered `addr`. If we were about to answer
        the same question no better, do not."""
        if addr in iface.answers and cost <= (self._offer(addr, iface) or 0):
            iface.answers.discard(addr)
            if addr not in iface.advertised:
                iface.wanted.pop(addr, None)

    # ------------------------------------------------------------------ #
    # Talking
    # ------------------------------------------------------------------ #

    def _changed(self, addr: Address) -> None:
        for iface in self.interfaces:
            if iface.up:
                iface.pending.add(addr)
                self._schedule_flush(iface)

    def _schedule_flush(self, iface: Interface) -> None:
        if iface.flush_scheduled:
            return
        iface.flush_scheduled = True
        now = self.sim.now
        at = max(
            now + self._rng.uniform(TRIGGER_DELAY_MIN, TRIGGER_DELAY_MAX),
            iface.last_triggered + TRIGGER_MIN_INTERVAL,
        )
        self.sim.schedule(at - now, lambda: self._flush(iface))

    def _flush(self, iface: Interface) -> None:
        """Triggered update (R4): only what actually changed for this medium."""
        iface.flush_scheduled = False
        if not iface.up:
            return
        entries = self._entries(iface, iface.pending | iface.answers, force=iface.answers)
        iface.pending, iface.answers = set(), set()
        if entries:
            iface.last_triggered = self.sim.now
            self._advertise(iface, entries)

    def _sync(self, iface: Interface) -> None:
        """Full table (R4), for whoever missed a triggered update. Nothing to
        say means nothing sent, which on an ordinary segment is every time."""
        now = self.sim.now
        self.sim.schedule(self._jittered(SYNC_INTERVAL), lambda: self._sync(iface))
        if not iface.up:
            return
        known = set(self.table).union(*(i.neighbours for i in self.interfaces))
        entries = self._entries(iface, known | set(iface.advertised), force=known)
        for addr, until in list(iface.withdrawn.items()):
            if now >= until:
                del iface.withdrawn[addr]
            else:
                entries.setdefault(addr, COST_INFINITY)
        iface.pending.clear()
        self._advertise(iface, entries)

    def _entries(self, iface: Interface, addrs: Iterable[Address], force: Set[Address]) -> Dict[Address, int]:
        """Entries to send for `addrs`, updating what we have told this medium.
        Unchanged ones are skipped unless forced; lost ones are poisoned (R5)."""
        entries: Dict[Address, int] = {}
        for addr in addrs:
            offer, told = self._offer(addr, iface), iface.advertised.get(addr)
            if offer is not None:
                if offer != told or addr in force:
                    entries[addr] = offer
                iface.advertised[addr] = offer
                iface.withdrawn.pop(addr, None)
            elif told is not None:
                del iface.advertised[addr]
                if not self._audible(addr, iface):
                    entries[addr] = COST_INFINITY
                    iface.withdrawn[addr] = self.sim.now + SYNC_INTERVAL * (1 + TIMER_JITTER) + _EPSILON
        return entries

    def _advertise(self, iface: Interface, entries: Dict[Address, int]) -> None:
        ordered = sorted(entries.items(), key=lambda e: (e[1], e[0]))
        for start in range(0, len(ordered), MAX_ROUTE_ENTRIES):
            payload = pack_route_entries(ordered[start : start + MAX_ROUTE_ENTRIES])
            self._send(iface.medium, MessageType.ROUTE, payload)

    def _announce(self, iface: Interface) -> None:
        self._send(iface.medium, MessageType.BEACON, b"")

    def _answer_for_ourselves(self, iface: Interface) -> None:
        iface.announce_scheduled = False
        if iface.up:
            self._announce(iface)

    def _beacon(self, iface: Interface) -> None:
        """R2: only a node that has said nothing of its own for a whole
        interval has to announce itself."""
        if iface.up and self.sim.now - iface.last_transmit >= BEACON_INTERVAL:
            self._announce(iface)
        due = (iface.last_transmit if iface.up else self.sim.now) + self._jittered(BEACON_INTERVAL)
        self.sim.schedule(due - self.sim.now, lambda: self._beacon(iface))

    def random_delay(self, window: float) -> float:
        return self._rng.uniform(0, window)

    def _jittered(self, interval: float) -> float:
        return interval + self._rng.uniform(0, interval * TIMER_JITTER)

    def _sweep(self) -> None:
        """Forget neighbours gone quiet, everything routed through them, and
        routes nobody has refreshed."""
        now = self.sim.now
        for iface in self.interfaces:
            for addr, heard in list(iface.neighbours.items()):
                if now - heard > NEIGHBOUR_STALE:
                    self.sim.log(f"{self.address}: no longer hears {addr} on {iface.medium.name}")
                    self._forget_neighbour(addr, iface)
            for addr in [a for a, until in iface.wanted.items() if now >= until]:
                del iface.wanted[addr]
        for addr, entry in list(self.table.items()):
            if now - entry.last_seen > ROUTE_STALE:
                self._unlearn(addr, entry.next_hop, entry.interface)
        self.sim.schedule(SWEEP_INTERVAL, self._sweep)
