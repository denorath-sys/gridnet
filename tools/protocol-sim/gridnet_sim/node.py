"""A single GRIDNET device: forwarding and store-and-forward
(docs/protocol.md). What the forwarding decisions are based on is in routing.py.
"""
from __future__ import annotations

import itertools
import random
import struct
from dataclasses import dataclass, replace
from typing import Dict, List, Optional, Set, Tuple

from .address import BROADCAST, Address
from .medium import Medium
from .packet import SIGNATURE_SIZE, MessageType, Packet, PacketError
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

# ROUTE, BEACON and BROADCAST are always signed (docs/threat-model.md D2). Nothing here
# computes a signature; the bytes are carried so the airtime is honest.
SIGNATURE_PLACEHOLDER = bytes(SIGNATURE_SIZE)


@dataclass(eq=False)
class OutboxEntry:
    packet: Packet
    added_at: float
    expire_at: float
    attempts: int = 0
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
    ) -> None:
        self.sim = sim
        self.address = address
        self.id = str(address)
        self.plc_medium = plc_medium
        self.wifi_medium = wifi_medium
        self.grid_on = True
        self.battery_pct = battery_pct
        self._rng = rng or random.Random()
        # Routing draws from its own stream, not self._rng: callers seed that
        # one, and sharing it would shift their draws. Seeded from the address
        # so a run is reproducible and no two nodes march in step.
        self.router = Router(
            sim, address, random.Random(int.from_bytes(address.to_bytes(), "big")), self._send_routing
        )

        self.outbox: List[OutboxEntry] = []
        self.inbox: List[Packet] = []  # application-delivered messages, for tests/inspection
        self.seen: Dict[tuple, float] = {}  # packets already acted on, so each is relayed once
        self._on_air: Dict[tuple, float] = {}  # (packet, medium name) -> last time it was there
        self._broadcasts: Set[tuple] = set()  # never expires: SEQ does not repeat
        self._equal_copies: Dict[tuple, int] = {}  # (packet, medium name) -> see BROADCAST_COPIES
        # Messages already shown to the user, and the route their ACK was
        # trusted to. A retry of one means that ACK never arrived.
        self._delivered: Dict[tuple, Optional[Tuple[Path, float]]] = {}
        self._seq = itertools.count(1)

        for medium in (self.plc_medium, self.wifi_medium):
            if medium is not None:
                self._attach(medium)

    def __repr__(self) -> str:
        return f"Node({self.address})"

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
        pkt = Packet(
            src=self.address, dst=BROADCAST, seq=next(self._seq), type=MessageType.BROADCAST,
            payload=payload, signature=SIGNATURE_PLACEHOLDER,
        )
        self.sim.log(f"{self.address}: broadcasting {pkt}")
        self._broadcasts.add(pkt.key())
        for medium in self._media():
            self._put_on(medium, replace(pkt, next_hop=self.router.audible_digest(medium)))
        return pkt

    def send_message(self, dst: Address, payload: bytes, msg_type: MessageType = MessageType.MSG) -> Packet:
        if dst == BROADCAST:
            raise ValueError("use broadcast(): there is nobody to acknowledge this")
        seq = next(self._seq)
        pkt = Packet(src=self.address, dst=dst, seq=seq, type=msg_type, payload=payload)
        entry = OutboxEntry(packet=pkt, added_at=self.sim.now, expire_at=self.sim.now + OUTBOX_EXPIRY)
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
        entry.attempts += 1
        self.sim.log(f"{self.address}: sending {entry.packet} (attempt {entry.attempts})")
        dst = entry.packet.dst
        path = None if entry.last_was_routed else self._send_routed(entry.packet)
        if path is not None:
            entry.last_was_routed = True
            entry.tried = (path, self.sim.now)
        else:
            # Either there is no route or the last attempt trusted one and got
            # no ACK. Flood: it does not depend on the table being right.
            entry.last_was_routed = False
            self._flood(entry.packet)
            if entry.attempts > 1 and self.router.path_to(dst) is None:
                # Not on the first attempt: a node that has just booted knows
                # nobody, and asking then would be noise.
                self.router.query(dst)
        self.sim.schedule(OUTBOX_RETRY_INTERVAL, lambda: self._attempt_delivery(entry))

    def _send_ack(self, original: Packet) -> None:
        ack = Packet(
            src=self.address, dst=original.src, seq=next(self._seq),
            type=MessageType.ACK, payload=struct.pack(">I", original.seq),
        )
        failed = self._delivered.get(original.key())
        if failed is not None:
            self.router.distrust(original.src, *failed)
            self._delivered[original.key()] = None
            self._flood(ack)
            return
        path = self._send_routed(ack)
        if path is not None:
            self._delivered[original.key()] = (path, self.sim.now)
            return
        self._flood(ack)
        # The sender will retry, and by then we may know the way back.
        self.router.query(original.src)

    def _on_ack(self, pkt: Packet) -> None:
        if len(pkt.payload) < 4:
            return
        (acked_seq,) = struct.unpack_from(">I", pkt.payload, 0)
        for entry in self.outbox:
            if entry.packet.dst == pkt.src and entry.packet.seq == acked_seq:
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
        self.seen[pkt.key()] = self.sim.now
        self._on_air[pkt.key(), medium.name] = self.sim.now
        self.router.on_transmit(medium)
        medium.transmit(self.sim, self.id, pkt.encode())

    def _send_routing(self, medium: Medium, msg_type: MessageType, payload: bytes) -> None:
        self._put_on(medium, Packet(
            src=self.address, dst=BROADCAST, seq=next(self._seq), type=msg_type,
            payload=payload, signature=SIGNATURE_PLACEHOLDER,
        ))

    def _on_receive_raw(self, frame: bytes, medium: Medium) -> None:
        try:
            pkt = Packet.decode(frame)
        except PacketError as exc:
            self.sim.log(f"{self.address}: dropped corrupt frame ({exc})")
            return
        self._handle_packet(pkt, medium)

    def _handle_packet(self, pkt: Packet, medium: Medium) -> None:
        if pkt.type == MessageType.BROADCAST:
            self._on_broadcast(pkt, medium)
            return
        key = pkt.key()
        self._on_air[key, medium.name] = self.sim.now
        if pkt.next_hop not in (self.address, BROADCAST) and pkt.dst != self.address:
            # Somebody else's to forward. Not marked as seen: if the route
            # turns out to pass through here too, it is not a duplicate.
            self.router.on_receive(pkt, medium)
            return
        is_dup = key in self.seen and (self.sim.now - self.seen[key]) < DEDUP_WINDOW
        self.router.on_receive(pkt, medium)
        if is_dup:
            return
        self.seen[key] = self.sim.now

        if pkt.type == MessageType.ROUTE:
            self.router.on_route(pkt, medium)
            return
        if pkt.type == MessageType.BEACON:
            return  # on_receive already took everything a beacon says

        if pkt.dst == self.address:
            if pkt.type == MessageType.MSG:
                if key not in self._delivered:
                    self._delivered[key] = None
                    self.sim.log(f"{self.address}: delivered {pkt}")
                    self.inbox.append(pkt)
                self._send_ack(pkt)
            elif pkt.type == MessageType.ACK:
                self._on_ack(pkt)
            else:
                self.sim.log(f"{self.address}: received {pkt}")
                self.inbox.append(pkt)

        elif pkt.next_hop == self.address:
            self._forward(pkt, arrived_via=medium)
        else:
            self._relay_flood(pkt, arrived_via=medium)

    def _on_broadcast(self, pkt: Packet, medium: Medium) -> None:
        self.router.on_receive(pkt, medium)
        key = pkt.key()
        if pkt.next_hop == self.router.audible_digest(medium):
            self._equal_copies[key, medium.name] = self._equal_copies.get((key, medium.name), 0) + 1
        if key in self._broadcasts:
            return
        self._broadcasts.add(key)
        self.sim.log(f"{self.address}: received {pkt}")
        self.inbox.append(pkt)
        # On every interface, the one it came from included: someone who hears
        # us may be deaf to whoever we heard.
        for out in self._media():
            self.sim.schedule(
                self.router.random_delay(BROADCAST_WINDOW),
                lambda out=out: out.transmit(
                    self.sim, self.id, pkt.as_relayed(self.router.audible_digest(out)).encode(),
                    still_wanted=lambda: self._equal_copies.get((key, out.name), 0) < BROADCAST_COPIES,
                ),
            )

    def _forward(self, pkt: Packet, arrived_via: Medium) -> None:
        """We were named as the next hop. The way on may well be the interface
        the packet came in on: that is how two stations deaf to each other
        talk through a third."""
        path = self.router.path_to(pkt.dst)
        if path is None:
            self.router.refuse(pkt.dst, arrived_via)
            self._relay_flood(pkt, arrived_via)
            return
        self.sim.log(f"{self.address}: forwarding {pkt} to {path.next_hop} on {path.medium.name}")
        self._on_air[pkt.key(), path.medium.name] = self.sim.now
        path.medium.transmit(self.sim, self.id, pkt.as_relayed(path.next_hop).encode())

    def _relay_flood(self, pkt: Packet, arrived_via: Medium) -> None:
        frame = pkt.as_relayed().encode()
        for medium in self._media():
            if medium is not arrived_via:
                self.sim.schedule(
                    self.router.random_delay(FLOOD_RELAY_WINDOW),
                    lambda medium=medium: medium.transmit(
                        self.sim, self.id, frame,
                        still_wanted=lambda: not self._was_on_air(pkt, medium),
                    ),
                )

    def _was_on_air(self, pkt: Packet, medium: Medium) -> bool:
        heard = self._on_air.get((pkt.key(), medium.name))
        return heard is not None and self.sim.now - heard < DEDUP_WINDOW
