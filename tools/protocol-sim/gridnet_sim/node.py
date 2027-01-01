# SPDX-License-Identifier: GPL-3.0-only
"""A single GRIDNET device: forwarding and store-and-forward
(docs/protocol.md). What the forwarding decisions are based on is in routing.py;
whom to believe is in auth.py.
"""
from __future__ import annotations

import hashlib
import random
import struct
from collections import OrderedDict
from dataclasses import dataclass, field, replace
from typing import Dict, List, Optional, Set, Tuple

from . import quota
from .address import BROADCAST, Address
from .auth import (
    ACQUAINTANCE_TICK,
    AGE_LOST,
    SAVE_FIRST,
    SAVE_INTERVAL,
    SEQ_RESERVE,
    Authenticator,
    Freshness,
    Store,
    StoredMessage,
    Trust,
)
from .inbox import Inbox
from .medium import Medium
from .packet import KEY_SIZE, MAX_PAYLOAD, MAX_SIGNED_PAYLOAD, SEALED_TYPES, TAG_SIZE, MessageType, Packet, PacketError
from .quota import Quotas
from .routing import Path, Router

# --- Mesh routing timing — not specified in docs/protocol.md, chosen to be
# small relative to the 7-day retention so retries actually happen, and large
# enough relative to DEDUP_WINDOW that a retried packet isn't suppressed as a
# duplicate by nodes that already saw (and forgot) the earlier attempt. ---
DEDUP_WINDOW = 15.0
OUTBOX_RETRY_INTERVAL = 30.0
OUTBOX_RETRY_MAX = 960.0
# Getting around a dead path can take four attempts: routed and flooded, each
# once until the message arrives and once until its ACK does. After that each
# wait is twice the last. Hearing from the destination starts over.
OUTBOX_QUICK_RETRIES = 4
OUTBOX_RETRY_JITTER = 0.1  # of the wait, so that senders deaf to each other do not collide at every retry
OUTBOX_WAKE_WINDOW = 5.0  # random, because several may have been waiting for the same node
OUTBOX_EXPIRY = 7 * 24 * 3600.0  # 7 days, per docs/protocol.md
MAX_OUTBOX = 32

# A relay waits a random part of this before repeating a flooded packet onto
# another interface, and gives up if it hears the packet there first. Every
# station on two interfaces is a potential relay; one is enough.
FLOOD_RELAY_WINDOW = 0.5

# Broadcasts (docs/routing.md R9). Everyone repeats one, after a random part of
# the window, unless this many copies have already come from stations that
# reach exactly whom we reach. More than one because a copy can be lost.
BROADCAST_COPIES = 3
BROADCAST_WINDOW = 5.0  # wide, because carrier sensing cannot separate repeaters deaf to each other

# Learning keys (docs/threat-model.md D4).
IDENT_REQ_DELAY = 2.0  # random, so that one of many who need the same key asks
IDENT_REQ_RETRY = 15.0
IDENT_REQ_ATTEMPTS = 3
IDENT_MIN_INTERVAL = 5.0  # an IDENT_REQ is 25 bytes and its answer 121: do not be an amplifier
COMPARE_INTERVAL = 600.0  # a sender retries for a week, and its user may take days to look
HOLD_TIME = 60.0  # packets waiting for their sender's key
HOLD_PER_SOURCE = 2
MAX_HELD = 4  # each takes the RAM of a whole packet

# What a node remembers about packets and people. The oldest makes room.
MAX_RECENT = 64  # packets
MAX_DELIVERED = 16  # messages whose ACK may have been lost
MAX_NOTED = 16  # addresses whose key was asked for, or that asked for ours
MAX_QUESTIONS = 16  # keys we are asking for
MAX_RELAYS = 6  # packets waiting for their turn to be repeated


class Recall(OrderedDict):
    """A dict with room for `size` entries. A new one replaces the one that was
    added first."""

    def __init__(self, size: int) -> None:
        super().__init__()
        self._size = size

    def __setitem__(self, key, value) -> None:
        if key not in self and len(self) >= self._size:
            self.popitem(last=False)
        super().__setitem__(key, value)


@dataclass(eq=False)
class Recent:
    """A packet that was on the air lately."""

    acted_on: float = float("-inf")  # so that each is relayed once
    on_air: Dict[str, float] = field(default_factory=dict)  # medium name -> last time it was there
    broadcast: bool = False  # accepted, so later copies can be counted
    equal_copies: Dict[str, int] = field(default_factory=dict)  # medium name -> see BROADCAST_COPIES


@dataclass(eq=False)
class Relay:
    packet: Packet
    trust: Trust
    due: Dict[str, float]  # medium name -> when to repeat it there
    arrived_via: Medium
    rank: int


@dataclass(eq=False)
class Question:
    """An IDENT_REQ to send, unless somebody else asks first."""

    whom: Address
    relayed: bool  # they are further away
    medium: Medium
    compare: bool  # we have a key, but it does not fit
    since: float
    attempt: int = 1


@dataclass(eq=False)
class OutboxEntry:
    packet: Packet
    added_at: float
    expire_at: float
    attempts: int = 0
    signed: bool = False
    timer: int = 0  # the only pending retry that still counts
    retry_at: float = 0.0
    tries: int = 0  # since we last heard from the destination
    last_attempt: float = float("-inf")
    last_was_routed: bool = False
    tried: Optional[Tuple[Path, float]] = None  # the last route trusted with this, and when


class Node:
    def __init__(
        self,
        sim,
        address: Address,
        plc_medium: Optional[Medium] = None,
        wifi_medium: Optional[Medium] = None,
        link_medium: Optional[Medium] = None,
        battery_pct: int = 100,
        rng: Optional[random.Random] = None,
        store: Optional[Store] = None,
        station: Optional[str] = None,
    ) -> None:
        """`store` carries a node's flash across a reboot; without one the node
        is factory-new, with a key derived from its address so that runs are
        reproducible. `station` tells apart two nodes claiming one address."""
        self.sim = sim
        self.address = address
        self.id = station or str(address)
        self.store = store or Store(secret=hashlib.sha256(f"gridnet-sim {self.id}".encode()).digest())
        self.auth = Authenticator(address, self.store)
        self.quotas = Quotas()
        self.plc_medium = plc_medium
        self.wifi_medium = wifi_medium
        self.link_medium = link_medium  # between a Terminal and its own Adapter
        self._down: Set[str] = set()  # names of media
        self.grid_on = True
        self.battery_pct = battery_pct
        self._rng = rng or random.Random()
        # Routing draws from its own stream, not self._rng: callers seed that
        # one, and sharing it would shift their draws. Seeded from the address
        # so a run is reproducible and no two nodes march in step.
        self.router = Router(
            sim, address, random.Random(int.from_bytes(address.to_bytes(), "big")), self._send_routing,
            is_acquaintance=self.auth.is_acquaintance,
            may_refuse=lambda: self.quotas.spend("refusals", quota.REFUSALS, 1, sim.now),
            on_new_route=self._wake,
        )

        self.outbox: List[OutboxEntry] = []
        self.inbox: List[Packet] = []  # what the Terminal has fetched
        self.terminal = True  # is one there to fetch it?
        self.waiting: Inbox = self.store.inbox  # what it has not
        self.trust: Dict[tuple, Trust] = {}  # Packet.key() of each of those -> what to tell the user
        self._recent: Dict[tuple, Recent] = Recall(MAX_RECENT)
        self._relays: List[Relay] = []
        # Messages already shown to the user, and the route their ACK was
        # trusted to. A retry of one means that ACK never arrived.
        self._delivered: Dict[tuple, Optional[Tuple[Path, float]]] = Recall(MAX_DELIVERED)
        self._seq = self.store.seq_reserved
        self._announced: Set[str] = set()  # interfaces our key has gone out on
        self._held: List[Tuple[float, Packet, Medium]] = []
        self._questions: List[Question] = []
        self._asked: Dict[Address, float] = Recall(MAX_NOTED)  # last IDENT_REQ for this address, ours or not
        self._last_ident: Dict[str, float] = {}  # by medium name
        self._last_ident_to: Dict[Address, float] = Recall(MAX_NOTED)
        self._compared: Dict[Address, float] = Recall(MAX_NOTED)
        self.sim.schedule(SAVE_FIRST, self._save)
        self.sim.schedule(ACQUAINTANCE_TICK, self._tick)

        for medium in (self.plc_medium, self.wifi_medium, self.link_medium):
            if medium is not None:
                self._attach(medium)
        for stored in self.store.outbox.values():
            entry = OutboxEntry(
                packet=stored.packet, added_at=sim.now - stored.age - AGE_LOST,
                expire_at=sim.now - stored.age - AGE_LOST + OUTBOX_EXPIRY,
                signed=stored.signed,
            )
            self.outbox.append(entry)
            self._retry_at(entry, sim.now + self.router.random_delay(OUTBOX_RETRY_INTERVAL))

    def __repr__(self) -> str:
        return f"Node({self.address})"

    def _next_seq(self) -> int:
        seq = self._seq
        self._seq += 1
        if self._seq > self.store.seq_reserved:
            self.store.seq_reserved = self._seq + SEQ_RESERVE
        return seq

    def _save(self) -> None:
        for entry in self.outbox:
            self.store.outbox[entry.packet.seq].age = self.sim.now - entry.added_at
        self.sim.schedule(SAVE_INTERVAL, self._save)

    def _tick(self) -> None:
        self.auth.tick()
        self.waiting.hours += 1
        self.sim.schedule(ACQUAINTANCE_TICK, self._tick)

    def _will_carry(self, pkt: Packet, frame: bytes, medium: Medium, trust: Trust, came_by: Medium) -> bool:
        """May the sender of `pkt` still spend our airtime on `medium`?"""
        broadcast = pkt.type == MessageType.BROADCAST and not pkt.is_presence
        from_air = came_by is self.wifi_medium and medium is self.plc_medium
        if trust is Trust.UNSIGNED:
            who = f"unsigned from {came_by.name}"
            allowance = quota.RELAY_FROM_AIR if from_air else quota.RELAY_UNSIGNED
        elif trust is not Trust.UNKNOWN and self.auth.is_acquaintance(pkt.src):
            who, allowance = pkt.src, quota.BROADCAST_KNOWN if broadcast else quota.RELAY_KNOWN
        elif from_air and not broadcast:
            who, allowance = "strangers from the air", quota.RELAY_FROM_AIR
        else:
            who, allowance = "strangers", quota.BROADCAST_STRANGERS if broadcast else quota.RELAY_STRANGERS
        account = (broadcast, medium.name, who)
        if self.quotas.spend(account, allowance, medium.airtime(frame), self.sim.now):
            return True
        self.sim.log(f"{self.address}: not carrying {pkt} on {medium.name}: allowance used up")
        return False

    def switch(self, medium: Medium, up: bool) -> None:
        """The link is gone, or back."""
        (self._down.discard if up else self._down.add)(medium.name)
        self.router.switch(medium, up)

    def leave(self, medium: Medium) -> None:
        """We switch it off ourselves, and tell those who are there."""
        self.router.leave(medium)
        self._down.add(medium.name)

    def attach_wifi(self, medium: Medium) -> None:
        """Attach a WiFi mesh medium after construction — used by scenarios
        that build the PLC segment first and add the mesh afterwards."""
        self.wifi_medium = medium
        self._attach(medium)

    def _attach(self, medium: Medium) -> None:
        medium.attach(self.id, lambda frame: self._on_receive_raw(frame, medium))
        self.router.attach(medium)

    # ------------------------------------------------------------------ #
    # Application-level messaging
    # ------------------------------------------------------------------ #

    def broadcast(self, payload: bytes) -> Packet:
        """Emergency broadcast. Nobody acknowledges one, so it is not kept and
        not retried: getting it across is up to those who hear it.

        Without a text it only says that we are here (docs/threat-model.md D9).
        Every Terminal does so every few hours, and is an acquaintance of all
        others long before it has to call for help."""
        pkt = self.auth.sign(Packet(
            src=self.address, dst=BROADCAST, seq=self._next_seq(), type=MessageType.BROADCAST,
            payload=self.auth.public_key + payload,
        ))
        self.sim.log(f"{self.address}: broadcasting {pkt}")
        for medium in self._media():
            self._put_on(medium, replace(pkt, next_hop=self.router.audible_digest(medium)))
        return pkt

    def send_message(
        self, dst: Address, payload: bytes, msg_type: MessageType = MessageType.MSG, signed: bool = False
    ) -> Packet:
        """A MSG or APP_DATA is encrypted, which also proves to its recipient
        who sent it. A signature proves that to everybody else: it costs 213 ms
        more, twice, and gets a message past nodes that are short of airtime
        for packets they cannot attribute."""
        if dst == BROADCAST:
            raise ValueError("use broadcast(): there is nobody to acknowledge this")
        limit = MAX_SIGNED_PAYLOAD if signed else MAX_PAYLOAD
        if len(payload) > limit - (TAG_SIZE if msg_type in SEALED_TYPES else 0):
            raise ValueError("payload too long")
        if len(self.outbox) >= MAX_OUTBOX:
            raise ValueError("too many messages are waiting to be delivered")
        pkt = Packet(src=self.address, dst=dst, seq=self._next_seq(), type=msg_type, payload=payload)
        self.store.outbox[pkt.seq] = StoredMessage(pkt, signed)
        entry = OutboxEntry(packet=pkt, added_at=self.sim.now, expire_at=self.sim.now + OUTBOX_EXPIRY, signed=signed)
        self.outbox.append(entry)
        self._attempt_delivery(entry)
        return pkt

    def _retry_at(self, entry: OutboxEntry, at: float) -> None:
        entry.timer += 1
        timer, entry.retry_at = entry.timer, at
        self.sim.schedule(at - self.sim.now, lambda: self._attempt_delivery(entry) if entry.timer == timer else None)

    def _wake(self, dst: Address) -> None:
        """`dst` is there, or there is a way to it: what waits for it need not
        wait any longer."""
        for entry in self.outbox:
            if entry.packet.dst == dst:
                at = max(self.sim.now, entry.last_attempt + OUTBOX_RETRY_INTERVAL)
                at += self.router.random_delay(OUTBOX_WAKE_WINDOW)
                entry.tries = 0
                if at < entry.retry_at:
                    self._retry_at(entry, at)

    def _forget(self, entry: OutboxEntry) -> None:
        self.outbox.remove(entry)
        del self.store.outbox[entry.packet.seq]

    def _attempt_delivery(self, entry: OutboxEntry) -> None:
        if entry not in self.outbox:
            return  # already acked or expired
        if self.sim.now >= entry.expire_at:
            self._forget(entry)
            self.sim.log(f"{self.address}: {entry.packet} expired undelivered after {entry.attempts} attempt(s)")
            return
        entry.last_attempt = self.sim.now
        entry.tries += 1
        wait = min(OUTBOX_RETRY_INTERVAL * 2 ** max(0, entry.tries - OUTBOX_QUICK_RETRIES), OUTBOX_RETRY_MAX)
        wait += self.router.random_delay(wait * OUTBOX_RETRY_JITTER)
        self._retry_at(entry, min(self.sim.now + wait, entry.expire_at))
        dst = entry.packet.dst
        pkt = self._on_the_wire(entry)
        if pkt is None:
            # Never in the clear instead. Ask for the key, by the same means
            # and as persistently as we would send the message itself.
            if next(e for e in self.outbox if e.packet.dst == dst) is not entry:
                return  # an earlier message is already asking
            pkt = Packet(src=self.address, dst=dst, seq=self._next_seq(), type=MessageType.IDENT_REQ)
        entry.attempts += 1
        self.sim.log(f"{self.address}: sending {pkt} (attempt {entry.attempts})")
        path = None if entry.last_was_routed else self._send_routed(pkt)
        if path is not None:
            entry.last_was_routed = True
            entry.tried = (path, self.sim.now)
        else:
            # Either there is no route or the last attempt trusted one and got
            # no ACK. Flood: it does not depend on the table being right.
            entry.last_was_routed = False
            self._flood(pkt)
            if entry.attempts > 1 and self.router.path_to(dst) is None:
                # Not on the first attempt: a node that has just booted knows
                # nobody, and asking then would be noise.
                self.router.query(dst)

    def _on_the_wire(self, entry: OutboxEntry) -> Optional[Packet]:
        """Sealed at each attempt, not once: the key may have changed since."""
        if entry.packet.type in SEALED_TYPES:
            return self.auth.seal(entry.packet, signed=entry.signed)
        return self.auth.sign(entry.packet) if entry.signed else entry.packet

    def _send_ack(self, original: Packet, medium: Medium) -> None:
        ack = Packet(
            src=self.address, dst=original.src, seq=self._next_seq(),
            type=MessageType.ACK, payload=struct.pack(">I", original.seq),
        )
        if original.is_sealed:
            ack = self.auth.seal(ack, signed=bool(original.signature))
        elif original.signature:
            ack = self.auth.sign(ack)
        name = original.fingerprint()
        failed = self._delivered.get(name)
        if failed is not None:
            self.router.distrust(original.src, *failed)
            self._delivered[name] = None
            self._flood(ack)
            return
        path = self._send_routed(ack)
        if path is not None:
            self._delivered[name] = (path, self.sim.now)
        elif not original.relayed:
            # It came straight from its sender, so an answer goes straight
            # back. If that fails there will be a retry, and we flood.
            path = Path(medium.hop_cost, original.src, medium)
            self._put_on(medium, replace(ack, next_hop=original.src))
            self._delivered[name] = (path, self.sim.now)
        else:
            self._flood(ack)
            # The sender will retry, and by then we may know the way back.
            self.router.query(original.src)

    def _on_ack(self, pkt: Packet, trust: Trust) -> None:
        payload = self.auth.open(pkt) if pkt.is_sealed else pkt.payload
        if payload is None or len(payload) != 4:
            return
        (acked_seq,) = struct.unpack(">I", payload)
        for entry in self.outbox:
            if entry.packet.dst == pkt.src and entry.packet.seq == acked_seq:
                if trust is Trust.UNSIGNED and (entry.signed or entry.packet.type in SEALED_TYPES):
                    self.sim.log(f"{self.address}: ignoring an ACK for {entry.packet} that anyone could have sent")
                    return
                self._forget(entry)
                self.sim.log(f"{self.address}: {entry.packet} acknowledged by {pkt.src}")
                if entry.tried is not None and not entry.last_was_routed:
                    self.router.distrust(pkt.src, *entry.tried)
                self._wake(pkt.src)
                return

    # ------------------------------------------------------------------ #
    # Transmission / reception plumbing
    # ------------------------------------------------------------------ #

    def _media(self) -> List[Medium]:
        return [m for m in (self.plc_medium, self.wifi_medium, self.link_medium)
                if m is not None and m.name not in self._down]

    def _send_routed(self, pkt: Packet) -> Optional[Path]:
        """Send by the cheapest known path, whichever interface that is on.
        Returns the path used, or None if there is none and nothing was sent."""
        path = self.router.path_to(pkt.dst)
        if path is not None:
            self._put_on(path.medium, replace(pkt, next_hop=path.next_hop))
        return path

    def _flood(self, pkt: Packet) -> None:
        for medium in self._media():
            self._put_on(medium, pkt)

    def _recall(self, name: tuple) -> Recent:
        if name not in self._recent:
            self._recent[name] = Recent()
        return self._recent[name]

    def _put_on(self, medium: Medium, pkt: Packet) -> None:
        """Transmit a packet this node originated."""
        if medium.name in self._down:
            return
        self._recall(pkt.fingerprint()).on_air[medium.name] = self.sim.now
        if pkt.signature:
            self.router.on_transmit(medium)
        medium.transmit(self.sim, self.id, pkt.encode())

    def _send_routing(self, medium: Medium, msg_type: MessageType, payload: bytes) -> None:
        if msg_type == MessageType.BEACON and not self.store.introduced:
            # Nobody has met us: say who we are, not just that we are here.
            # After a reboot they have, and whoever has not can ask.
            if medium.name not in self._announced:
                self._announced.add(medium.name)
                self._send_ident(medium)
                return
            self.store.introduced = True
        self._put_on(medium, self.auth.sign(Packet(
            src=self.address, dst=BROADCAST, seq=self._next_seq(), type=msg_type, payload=payload,
        )))

    def _on_receive_raw(self, frame: bytes, medium: Medium) -> None:
        if medium.name in self._down:
            return
        try:
            pkt = Packet.decode(frame)
        except PacketError as exc:
            self.sim.log(f"{self.address}: dropped corrupt frame ({exc})")
            return
        self._handle_packet(pkt, medium)

    def _handle_packet(self, pkt: Packet, medium: Medium, just_met: bool = False) -> None:
        if pkt.src == self.address:
            # Our own packet coming back from a relay, or a second us.
            if self.auth.impersonates_us(pkt):
                self.sim.log(f"{self.address}: ANOTHER NODE IS USING THIS ADDRESS")
                self._send_ident(medium)  # so that it finds out as well
            return

        name = pkt.fingerprint()
        recent = self._recall(name)
        recent.on_air[medium.name] = self.sim.now
        self.router.on_overheard(pkt, medium)
        if recent.broadcast:
            self._count_broadcast_copy(pkt, medium)
            return

        trust = self.auth.judge(pkt)
        if trust is None:
            if pkt.src in self.auth.conflicts:
                self.sim.log(f"{self.address}: {pkt.src} IS PRESENTING A DIFFERENT KEY, dropped {pkt}")
            else:
                self.sim.log(f"{self.address}: dropped {pkt}: not from whom it says")
                if pkt.is_sealed and pkt.dst == self.address:
                    self._compare_keys(pkt, medium)
            return
        if just_met:
            trust = Trust.FIRST_CONTACT  # judged by a key that arrived after it did
        for_us = pkt.dst in (self.address, BROADCAST)
        if trust is Trust.UNKNOWN and pkt.type == MessageType.BROADCAST and pkt.dst == BROADCAST:
            # It comes with its key, which is not the one we know for this
            # address. Our user decides whom to believe, but not for others.
            recent.broadcast = True
            self._count_broadcast_copy(pkt, medium)
            self._relay_later(pkt, trust, self._media(), BROADCAST_WINDOW, medium)
            return
        if trust is Trust.UNKNOWN and (for_us or not pkt.relayed):
            self._ask_for_key(pkt.src, pkt.relayed, medium)
            if for_us:
                self._hold(pkt, medium)
                return

        fresh = Freshness.NEW
        if trust in (Trust.PINNED, Trust.FIRST_CONTACT) and (for_us or not pkt.relayed):
            fresh = self.auth.freshness(pkt)
            if fresh is Freshness.NEW:
                self.router.on_receive(pkt, medium)
                self._wake(pkt.src)
            if for_us and pkt.type in (MessageType.MSG, MessageType.APP_DATA):
                fresh = self.auth.message_freshness(pkt)
        if trust is Trust.FIRST_CONTACT and not just_met:
            self.sim.log(f"{self.address}: pinned the key of {pkt.src}")
            self.sim.schedule(0, lambda: self._on_new_key(pkt.src))

        if pkt.dst == BROADCAST:
            if fresh is not Freshness.NEW:
                self.sim.log(f"{self.address}: dropped {fresh.value} {pkt}")
            elif pkt.type == MessageType.ROUTE:
                self.router.on_route(pkt, medium)
            elif pkt.type == MessageType.BROADCAST:
                self._accept_broadcast(pkt, medium, trust)
            return  # a BEACON or IDENT has already said everything it has to say

        if pkt.type == MessageType.IDENT_REQ:
            self._asked[pkt.dst] = self.sim.now
        if pkt.next_hop not in (self.address, BROADCAST) and pkt.dst != self.address:
            # Somebody else's to forward. Not marked as seen: if the route
            # turns out to pass through here too, it is not a duplicate.
            return
        if self.sim.now - recent.acted_on < DEDUP_WINDOW:
            return
        recent.acted_on = self.sim.now

        if pkt.dst == self.address:
            self._accept(pkt, medium, trust, fresh)
        elif pkt.next_hop == self.address:
            self._forward(pkt, medium, trust)
        else:
            self._relay_flood(pkt, medium, trust)

    def _accept(self, pkt: Packet, medium: Medium, trust: Trust, fresh: Freshness) -> None:
        """A unicast packet has arrived."""
        if fresh in (Freshness.OLD, Freshness.LATER):
            self.sim.log(f"{self.address}: dropped {fresh.value} {pkt}")
        elif pkt.type == MessageType.ACK:
            self._on_ack(pkt, trust)
        elif pkt.type == MessageType.IDENT_REQ:
            self._send_ident(medium, None if not pkt.relayed else pkt.src)
        elif pkt.type in (MessageType.MSG, MessageType.APP_DATA):
            if fresh is Freshness.NEW:
                text = replace(pkt, payload=self.auth.open(pkt))
                if not self.keep(text, trust):
                    return  # no ACK, so it will be back
                self.auth.message_kept(pkt)
                self.sim.log(f"{self.address}: delivered {text} ({trust.value})")
            self._delivered.setdefault(pkt.fingerprint(), None)
            self._send_ack(pkt, medium)
        elif pkt.type in (MessageType.GAME_STATE, MessageType.GAME_ACTION):
            self.sim.log(f"{self.address}: received {pkt}")
            self.keep(pkt, trust)

    def keep(self, pkt: Packet, trust: Trust) -> bool:
        """Put it where the user will find it, power cut or not. False if there
        is no room."""
        if pkt.type in (MessageType.GAME_STATE, MessageType.GAME_ACTION):
            self._show(pkt, trust)  # nobody wants the move of an hour ago
            return True
        known = self.auth.is_acquaintance(pkt.src)
        if not self.waiting.has(pkt):
            replaces = self.waiting.room_for(pkt, known)
            if replaces is None or pkt.type == MessageType.BROADCAST and not self.auth.take_broadcast(pkt.src):
                self.sim.log(f"{self.address}: no room for {pkt}")
                if pkt.type == MessageType.BROADCAST:
                    self._show(pkt, trust)  # it does not come again
                return False
            self.waiting.add(pkt, trust, known, replaces)
        if self.terminal:
            self.fetch()
        return True

    def _show(self, pkt: Packet, trust: Trust) -> None:
        if self.terminal:
            self.trust[pkt.key()] = trust
            self.inbox.append(pkt)

    def fetch(self) -> None:
        for number, kept in list(self.waiting.kept.items()):
            self._show(kept.packet, kept.trust)
            self.waiting.remove(number)

    # ------------------------------------------------------------------ #
    # Broadcasts (docs/routing.md R9)
    # ------------------------------------------------------------------ #

    def _count_broadcast_copy(self, pkt: Packet, medium: Medium) -> None:
        if pkt.next_hop == self.router.audible_digest(medium):
            copies = self._recall(pkt.fingerprint()).equal_copies
            copies[medium.name] = copies.get(medium.name, 0) + 1

    def _accept_broadcast(self, pkt: Packet, medium: Medium, trust: Trust) -> None:
        self._recall(pkt.fingerprint()).broadcast = True
        self._count_broadcast_copy(pkt, medium)
        text = replace(pkt, payload=pkt.payload[KEY_SIZE:])
        self.sim.log(f"{self.address}: received {text} ({trust.value})")
        if not pkt.is_presence:
            self.keep(text, trust)
        # On every interface, the one it came from included: someone who hears
        # us may be deaf to whoever we heard.
        self._relay_later(pkt, trust, self._media(), BROADCAST_WINDOW, medium)

    # ------------------------------------------------------------------ #
    # Learning keys (docs/threat-model.md D4)
    # ------------------------------------------------------------------ #

    def _send_ident(self, medium: Medium, to: Optional[Address] = None) -> None:
        """Our key, to everyone in earshot, or to someone further away."""
        last, whom = (self._last_ident, medium.name) if to is None else (self._last_ident_to, to)
        if self.sim.now - last.get(whom, float("-inf")) < IDENT_MIN_INTERVAL:
            return
        allowance = quota.IDENT_ANSWERS if to is None else quota.IDENT_ANSWERS_REMOTE
        if not self.quotas.spend(f"ident {medium.name if to is None else 'remote'}", allowance, 1, self.sim.now):
            return
        last[whom] = self.sim.now
        pkt = self.auth.sign(Packet(
            src=self.address, dst=to or BROADCAST, seq=self._next_seq(),
            type=MessageType.IDENT, payload=self.auth.public_key,
        ))
        if to is None:
            self._put_on(medium, pkt)
        elif self._send_routed(pkt) is None:
            self._flood(pkt)
            self.router.query(to)  # they will ask again; know the way by then

    def _hold(self, pkt: Packet, medium: Medium) -> None:
        """Keep a packet until we can tell who signed it. Bounded: strangers
        decide how many of these there are."""
        now = self.sim.now
        self._held = [h for h in self._held if now - h[0] < HOLD_TIME]
        if len(self._held) < MAX_HELD and sum(h[1].src == pkt.src for h in self._held) < HOLD_PER_SOURCE:
            self._held.append((now, pkt, medium))

    def _compare_keys(self, pkt: Packet, medium: Medium) -> None:
        """Something sealed for us does not open. Either it is forged, or one
        of us has a new key and the other has not noticed, which looks like a
        neighbour who no longer answers. Exchanging keys tells: whoever is out
        of date gets a conflict to show to its user."""
        if self.sim.now - self._compared.get(pkt.src, float("-inf")) < COMPARE_INTERVAL:
            return
        self._compared[pkt.src] = self.sim.now
        self._send_ident(medium, pkt.src if pkt.relayed else None)
        self._ask_for_key(pkt.src, pkt.relayed, medium, compare=True)

    def _on_new_key(self, src: Address) -> None:
        for entry in list(self.outbox):
            if entry.packet.dst == src and entry.packet.type in SEALED_TYPES:
                entry.last_was_routed = False  # asking for the key says nothing about the way
                entry.tried = None
                self._attempt_delivery(entry)
        waiting = [h for h in self._held if h[1].src == src]
        self._held = [h for h in self._held if h[1].src != src]
        for _, pkt, medium in waiting:
            self._handle_packet(pkt, medium, just_met=True)

    def _ask_for_key(self, whom: Address, relayed: bool, medium: Medium, compare: bool = False) -> None:
        now = self.sim.now
        if now - self._asked.get(whom, float("-inf")) < IDENT_REQ_RETRY * IDENT_REQ_ATTEMPTS:
            return  # that is being seen to
        if len(self._questions) >= MAX_QUESTIONS:
            return
        self._asked[whom] = now
        self._ask_later(Question(whom, relayed, medium, compare, since=now))

    def _ask_later(self, question: Question) -> None:
        self._questions.append(question)
        at = question.since + self.router.random_delay(IDENT_REQ_DELAY)
        self.sim.schedule(at - self.sim.now, lambda: self._ask(question))

    def _ask(self, question: Question) -> None:
        self._questions.remove(question)
        whom = question.whom
        if whom in self.store.pins and not question.compare:
            return
        if self._asked.get(whom, 0) <= question.since and self.quotas.spend(  # nobody else asked meanwhile
            "ident requests", quota.IDENT_REQUESTS, 1, self.sim.now
        ):
            self._asked[whom] = self.sim.now
            request = Packet(
                src=self.address, dst=whom, seq=self._next_seq(),
                type=MessageType.IDENT_REQ, next_hop=BROADCAST if question.relayed else whom,
            )
            if not question.relayed:
                self._put_on(question.medium, request)
            elif self._send_routed(request) is None:
                self._flood(request)
        if question.attempt < IDENT_REQ_ATTEMPTS and not question.compare:
            question.attempt += 1
            question.since = self.sim.now + IDENT_REQ_RETRY
            self._ask_later(question)

    def _forward(self, pkt: Packet, arrived_via: Medium, trust: Trust) -> None:
        """We were named as the next hop. The way on may well be the interface
        the packet came in on: that is how two stations deaf to each other
        talk through a third."""
        path = self.router.path_to(pkt.dst)
        if path is None:
            self.router.refuse(pkt.dst, arrived_via)
            self._relay_flood(pkt, arrived_via, trust)
            return
        frame = pkt.as_relayed(path.next_hop).encode()
        if not self._will_carry(pkt, frame, path.medium, trust, arrived_via):
            return
        self.sim.log(f"{self.address}: forwarding {pkt} to {path.next_hop} on {path.medium.name}")
        self._recall(pkt.fingerprint()).on_air[path.medium.name] = self.sim.now
        path.medium.transmit(self.sim, self.id, frame)

    def _relay_flood(self, pkt: Packet, arrived_via: Medium, trust: Trust) -> None:
        """On the mesh also where it came from: there is a hop between any two
        flats, and no table that knows the way through them (R10)."""
        media = [m for m in self._media() if m is not arrived_via or m is self.wifi_medium]
        if media:
            self._relay_later(pkt, trust, media, FLOOD_RELAY_WINDOW, arrived_via)

    def _relay_later(self, pkt: Packet, trust: Trust, media: List[Medium], window: float, arrived_via: Medium) -> None:
        rank = 0
        if pkt.type == MessageType.BROADCAST and not pkt.is_presence:
            rank = 2 if trust is not Trust.UNKNOWN and self.auth.is_acquaintance(pkt.src) else 1
        if len(self._relays) >= MAX_RELAYS:
            # Somebody else will repeat a flood. An emergency takes its place,
            # and one of an acquaintance that of a stranger's: of those that
            # matter least, the one that has longest to wait.
            least = min(self._relays, key=lambda r: (r.rank, -max(r.due.values())))
            if rank <= least.rank:
                self.sim.log(f"{self.address}: not repeating {pkt}: too many are waiting")
                return
            self._relays.remove(least)
        relay = Relay(pkt, trust, {}, arrived_via, rank)
        self._relays.append(relay)
        for medium in media:
            delay = self.router.random_delay(window)
            relay.due[medium.name] = self.sim.now + delay
            self.sim.schedule(delay, lambda medium=medium: self._repeat(relay, medium))

    def _repeat(self, relay: Relay, medium: Medium) -> None:
        if relay not in self._relays:
            return
        del relay.due[medium.name]
        if not relay.due:
            self._relays.remove(relay)
        if medium.name in self._down:
            return
        pkt = relay.packet
        broadcast = pkt.type == MessageType.BROADCAST
        name = pkt.fingerprint()
        frame = pkt.as_relayed(self.router.audible_digest(medium) if broadcast else BROADCAST).encode()

        def still_wanted() -> bool:
            recent = self._recent.get(name)
            if recent is None:
                return True
            if broadcast:
                return recent.equal_copies.get(medium.name, 0) < BROADCAST_COPIES
            if medium is relay.arrived_via:
                return True
            return self.sim.now - recent.on_air.get(medium.name, float("-inf")) >= DEDUP_WINDOW

        if still_wanted() and self._will_carry(pkt, frame, medium, relay.trust, relay.arrived_via):
            medium.transmit(self.sim, self.id, frame, still_wanted=still_wanted)
