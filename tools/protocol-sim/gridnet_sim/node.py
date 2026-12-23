"""A single GRIDNET device: forwarding and store-and-forward
(docs/protocol.md). What the forwarding decisions are based on is in routing.py;
whom to believe is in auth.py.
"""
from __future__ import annotations

import hashlib
import random
import struct
from dataclasses import dataclass, replace
from typing import Dict, List, Optional, Set, Tuple

from . import quota
from .address import BROADCAST, Address
from .auth import ACQUAINTANCE_TICK, SAVE_INTERVAL, SEQ_RESERVE, Authenticator, Freshness, Store, Trust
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
OUTBOX_EXPIRY = 7 * 24 * 3600.0  # 7 days, per docs/protocol.md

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
HOLD_PER_SOURCE = 4
HOLD_SOURCES = 32


@dataclass(eq=False)
class OutboxEntry:
    packet: Packet
    added_at: float
    expire_at: float
    attempts: int = 0
    signed: bool = False
    timer: int = 0  # the only pending retry that still counts
    last_was_routed: bool = False
    tried: Optional[Tuple[Path, float]] = None  # the last route trusted with this, and when


class Node:
    def __init__(
        self,
        sim,
        address: Address,
        plc_medium: Optional[Medium] = None,
        wifi_medium: Optional[Medium] = None,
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
        )

        self.outbox: List[OutboxEntry] = []
        self.inbox: List[Packet] = []  # application-delivered messages, for tests/inspection
        self.trust: Dict[tuple, Trust] = {}  # Packet.key() of each of those -> what to tell the user
        self.seen: Dict[tuple, float] = {}  # packets already acted on, so each is relayed once
        self._on_air: Dict[tuple, float] = {}  # (packet, medium name) -> last time it was there
        self._broadcasts: Set[tuple] = set()  # accepted, so later copies can be counted
        self._equal_copies: Dict[tuple, int] = {}  # (packet, medium name) -> see BROADCAST_COPIES
        # Messages already shown to the user, and the route their ACK was
        # trusted to. A retry of one means that ACK never arrived.
        self._delivered: Dict[tuple, Optional[Tuple[Path, float]]] = {}
        self._seq = self.store.seq_reserved
        self._announced: Set[str] = set()  # interfaces our key has gone out on
        self._held: Dict[Address, List[Tuple[float, Packet, Medium]]] = {}
        self._asked: Dict[Address, float] = {}  # last IDENT_REQ for this address, ours or not
        self._last_ident: Dict[tuple, float] = {}
        self._compared: Dict[Address, float] = {}
        self.sim.schedule(SAVE_INTERVAL, self._save)
        self.sim.schedule(ACQUAINTANCE_TICK, self._tick)

        for medium in (self.plc_medium, self.wifi_medium):
            if medium is not None:
                self._attach(medium)

    def __repr__(self) -> str:
        return f"Node({self.address})"

    def _next_seq(self) -> int:
        seq = self._seq
        self._seq += 1
        if self._seq > self.store.seq_reserved:
            self.store.seq_reserved = self._seq + SEQ_RESERVE
        return seq

    def _save(self) -> None:
        self.auth.save_counters()
        self.sim.schedule(SAVE_INTERVAL, self._save)

    def _tick(self) -> None:
        self.auth.tick()
        self.sim.schedule(ACQUAINTANCE_TICK, self._tick)

    def _will_carry(self, pkt: Packet, frame: bytes, medium: Medium, trust: Trust) -> bool:
        """May the sender of `pkt` still spend our airtime on `medium`?"""
        broadcast = pkt.type == MessageType.BROADCAST
        if trust is Trust.UNSIGNED:
            who, allowance = "unsigned", quota.RELAY_UNSIGNED
        elif trust is not Trust.UNKNOWN and self.auth.is_acquaintance(pkt.src):
            who, allowance = pkt.src, quota.BROADCAST_KNOWN if broadcast else quota.RELAY_KNOWN
        else:
            who, allowance = "strangers", quota.BROADCAST_STRANGERS if broadcast else quota.RELAY_STRANGERS
        account = (broadcast, medium.name, who)
        if self.quotas.spend(account, allowance, medium.airtime(frame), self.sim.now):
            return True
        self.sim.log(f"{self.address}: not carrying {pkt} on {medium.name}: allowance used up")
        return False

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
        not retried: getting it across is up to those who hear it."""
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
        pkt = Packet(src=self.address, dst=dst, seq=self._next_seq(), type=msg_type, payload=payload)
        entry = OutboxEntry(packet=pkt, added_at=self.sim.now, expire_at=self.sim.now + OUTBOX_EXPIRY, signed=signed)
        self.outbox.append(entry)
        self._attempt_delivery(entry)
        return pkt

    def _attempt_delivery(self, entry: OutboxEntry) -> None:
        if entry not in self.outbox:
            return  # already acked or expired
        if self.sim.now >= entry.expire_at:
            self.outbox.remove(entry)
            self.sim.log(f"{self.address}: {entry.packet} expired undelivered after {entry.attempts} attempt(s)")
            return
        entry.timer += 1
        timer = entry.timer
        self.sim.schedule(
            OUTBOX_RETRY_INTERVAL, lambda: self._attempt_delivery(entry) if entry.timer == timer else None
        )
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
                self.outbox.remove(entry)
                self.sim.log(f"{self.address}: {entry.packet} acknowledged by {pkt.src}")
                if entry.tried is not None and not entry.last_was_routed:
                    self.router.distrust(pkt.src, *entry.tried)
                return

    # ------------------------------------------------------------------ #
    # Transmission / reception plumbing
    # ------------------------------------------------------------------ #

    def _media(self) -> List[Medium]:
        return [m for m in (self.plc_medium, self.wifi_medium) if m is not None]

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

    def _put_on(self, medium: Medium, pkt: Packet) -> None:
        """Transmit a packet this node originated."""
        self._on_air[pkt.fingerprint(), medium.name] = self.sim.now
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
        self._on_air[name, medium.name] = self.sim.now
        self.router.on_overheard(pkt, medium)
        if pkt.type == MessageType.BROADCAST and name in self._broadcasts:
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
        if trust is Trust.UNKNOWN and (for_us or not pkt.relayed):
            self._ask_for_key(pkt, medium)
            if for_us:
                self._hold(pkt, medium)
                return

        fresh = Freshness.NEW
        if trust in (Trust.PINNED, Trust.FIRST_CONTACT) and (for_us or not pkt.relayed):
            fresh = self.auth.freshness(pkt)
            if fresh is Freshness.NEW:
                self.router.on_receive(pkt, medium)
            if for_us and pkt.type in (MessageType.MSG, MessageType.APP_DATA):
                fresh = self.auth.message_freshness(pkt, self.sim.now)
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
        if self.sim.now - self.seen.get(name, float("-inf")) < DEDUP_WINDOW:
            return
        self.seen[name] = self.sim.now

        if pkt.dst == self.address:
            self._accept(pkt, medium, trust, fresh)
        elif pkt.next_hop == self.address:
            self._forward(pkt, medium, trust)
        else:
            self._relay_flood(pkt, medium, trust)

    def _accept(self, pkt: Packet, medium: Medium, trust: Trust, fresh: Freshness) -> None:
        """A unicast packet has arrived."""
        if fresh is Freshness.OLD:
            self.sim.log(f"{self.address}: dropped old {pkt}")
        elif pkt.type == MessageType.ACK:
            self._on_ack(pkt, trust)
        elif pkt.type == MessageType.IDENT_REQ:
            self._send_ident(medium, None if not pkt.relayed else pkt.src)
        elif pkt.type in (MessageType.MSG, MessageType.APP_DATA):
            self._delivered.setdefault(pkt.fingerprint(), None)
            if fresh is Freshness.NEW:
                text = replace(pkt, payload=self.auth.open(pkt))
                self.sim.log(f"{self.address}: delivered {text} ({trust.value})")
                self.trust[pkt.key()] = trust
                self.inbox.append(text)
            self._send_ack(pkt, medium)
        elif pkt.type != MessageType.IDENT:
            self.sim.log(f"{self.address}: received {pkt}")
            self.trust[pkt.key()] = trust
            self.inbox.append(pkt)

    # ------------------------------------------------------------------ #
    # Broadcasts (docs/routing.md R9)
    # ------------------------------------------------------------------ #

    def _count_broadcast_copy(self, pkt: Packet, medium: Medium) -> None:
        if pkt.next_hop == self.router.audible_digest(medium):
            copies = pkt.fingerprint(), medium.name
            self._equal_copies[copies] = self._equal_copies.get(copies, 0) + 1

    def _accept_broadcast(self, pkt: Packet, medium: Medium, trust: Trust) -> None:
        name = pkt.fingerprint()
        self._broadcasts.add(name)
        self._count_broadcast_copy(pkt, medium)
        text = replace(pkt, payload=pkt.payload[KEY_SIZE:])
        self.sim.log(f"{self.address}: received {text} ({trust.value})")
        self.trust[pkt.key()] = trust
        self.inbox.append(text)
        def repeat(out: Medium) -> None:
            def still_wanted() -> bool:
                return self._equal_copies.get((name, out.name), 0) < BROADCAST_COPIES

            frame = pkt.as_relayed(self.router.audible_digest(out)).encode()
            if still_wanted() and self._will_carry(pkt, frame, out, trust):
                out.transmit(self.sim, self.id, frame, still_wanted=still_wanted)

        # On every interface, the one it came from included: someone who hears
        # us may be deaf to whoever we heard.
        for out in self._media():
            self.sim.schedule(self.router.random_delay(BROADCAST_WINDOW), lambda out=out: repeat(out))

    # ------------------------------------------------------------------ #
    # Learning keys (docs/threat-model.md D4)
    # ------------------------------------------------------------------ #

    def _send_ident(self, medium: Medium, to: Optional[Address] = None) -> None:
        """Our key, to everyone in earshot, or to someone further away."""
        whom = (to, medium.name if to is None else None)
        if self.sim.now - self._last_ident.get(whom, float("-inf")) < IDENT_MIN_INTERVAL:
            return
        allowance = quota.IDENT_ANSWERS if to is None else quota.IDENT_ANSWERS_REMOTE
        if not self.quotas.spend(("ident", whom[1]), allowance, 1, self.sim.now):
            return
        self._last_ident[whom] = self.sim.now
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
        for src in list(self._held):
            self._held[src] = [h for h in self._held[src] if now - h[0] < HOLD_TIME]
            if not self._held[src]:
                del self._held[src]
        if pkt.src not in self._held and len(self._held) >= HOLD_SOURCES:
            return
        waiting = self._held.setdefault(pkt.src, [])
        if len(waiting) < HOLD_PER_SOURCE:
            waiting.append((now, pkt, medium))

    def _compare_keys(self, pkt: Packet, medium: Medium) -> None:
        """Something sealed for us does not open. Either it is forged, or one
        of us has a new key and the other has not noticed, which looks like a
        neighbour who no longer answers. Exchanging keys tells: whoever is out
        of date gets a conflict to show to its user."""
        if self.sim.now - self._compared.get(pkt.src, float("-inf")) < COMPARE_INTERVAL:
            return
        self._compared[pkt.src] = self.sim.now
        self._send_ident(medium, pkt.src if pkt.relayed else None)
        self._ask_for_key(pkt, medium, even_if_pinned=True)

    def _on_new_key(self, src: Address) -> None:
        for entry in list(self.outbox):
            if entry.packet.dst == src and entry.packet.type in SEALED_TYPES:
                entry.last_was_routed = False  # asking for the key says nothing about the way
                entry.tried = None
                self._attempt_delivery(entry)
        for _, pkt, medium in self._held.pop(src, []):
            self._handle_packet(pkt, medium, just_met=True)

    def _ask_for_key(
        self, pkt: Packet, medium: Medium, attempt: int = 1, even_if_pinned: bool = False
    ) -> None:
        if attempt == 1 and self.sim.now - self._asked.get(pkt.src, float("-inf")) < IDENT_REQ_RETRY * IDENT_REQ_ATTEMPTS:
            return  # that is being seen to
        if attempt == 1:
            self._asked[pkt.src] = self.sim.now
        scheduled = self.sim.now

        def ask() -> None:
            if pkt.src in self.store.pins and not even_if_pinned:
                return
            if self._asked.get(pkt.src, 0) <= scheduled and self.quotas.spend(  # nobody else asked meanwhile
                "ident requests", quota.IDENT_REQUESTS, 1, self.sim.now
            ):
                self._asked[pkt.src] = self.sim.now
                request = Packet(
                    src=self.address, dst=pkt.src, seq=self._next_seq(),
                    type=MessageType.IDENT_REQ, next_hop=BROADCAST if pkt.relayed else pkt.src,
                )
                if not pkt.relayed:
                    self._put_on(medium, request)
                elif self._send_routed(request) is None:
                    self._flood(request)
            if attempt < IDENT_REQ_ATTEMPTS and not even_if_pinned:
                self.sim.schedule(IDENT_REQ_RETRY, lambda: self._ask_for_key(pkt, medium, attempt + 1))

        self.sim.schedule(self.router.random_delay(IDENT_REQ_DELAY), ask)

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
        if not self._will_carry(pkt, frame, path.medium, trust):
            return
        self.sim.log(f"{self.address}: forwarding {pkt} to {path.next_hop} on {path.medium.name}")
        self._on_air[pkt.fingerprint(), path.medium.name] = self.sim.now
        path.medium.transmit(self.sim, self.id, frame)

    def _relay_flood(self, pkt: Packet, arrived_via: Medium, trust: Trust) -> None:
        frame = pkt.as_relayed().encode()

        def relay(out: Medium) -> None:
            def still_wanted() -> bool:
                return not self._was_on_air(pkt, out)

            if still_wanted() and self._will_carry(pkt, frame, out, trust):
                out.transmit(self.sim, self.id, frame, still_wanted=still_wanted)

        for out in self._media():
            if out is not arrived_via:
                self.sim.schedule(self.router.random_delay(FLOOD_RELAY_WINDOW), lambda out=out: relay(out))

    def _was_on_air(self, pkt: Packet, medium: Medium) -> bool:
        heard = self._on_air.get((pkt.fingerprint(), medium.name))
        return heard is not None and self.sim.now - heard < DEDUP_WINDOW
