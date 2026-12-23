"""A single GRIDNET device: flooding and store-and-forward (docs/protocol.md).
The routing control plane is in routing.py.
"""
from __future__ import annotations

import itertools
import random
import struct
from dataclasses import dataclass
from typing import Dict, List, Optional

from .address import BROADCAST, Address
from .medium import Medium
from .packet import SIGNATURE_SIZE, MessageType, Packet, PacketError
from .routing import Router

# --- Mesh routing timing — not specified in docs/protocol.md, chosen to be
# small relative to the 7-day retention so retries actually happen, and large
# enough relative to DEDUP_WINDOW that a retried packet isn't suppressed as a
# duplicate by nodes that already saw (and forgot) the earlier attempt. ---
DEDUP_WINDOW = 15.0
OUTBOX_RETRY_INTERVAL = 30.0
OUTBOX_EXPIRY = 7 * 24 * 3600.0  # 7 days, per docs/protocol.md

# ROUTE and BEACON are always signed (docs/threat-model.md D2). Nothing here
# computes a signature; the bytes are carried so the airtime is honest.
SIGNATURE_PLACEHOLDER = bytes(SIGNATURE_SIZE)


@dataclass(eq=False)
class OutboxEntry:
    packet: Packet
    added_at: float
    expire_at: float
    attempts: int = 0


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
        self.line_intact = True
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
        self.seen: Dict[tuple, float] = {}
        self._seq = itertools.count(1)

        for medium in (self.plc_medium, self.wifi_medium):
            if medium is not None:
                self._attach(medium)

    def __repr__(self) -> str:
        return f"Node({self.address})"

    def attach_wifi(self, medium: Medium) -> None:
        """Attach a WiFi mesh medium after construction — used by scenarios
        that build the PLC segment first and add WiFi fallback capability
        afterwards."""
        self.wifi_medium = medium
        self._attach(medium)

    def _attach(self, medium: Medium) -> None:
        medium.attach(self.id, lambda frame: self._on_receive_raw(frame, medium))
        self.router.attach(medium)

    # ------------------------------------------------------------------ #
    # Application-level messaging
    # ------------------------------------------------------------------ #

    def send_message(self, dst: Address, payload: bytes, msg_type: MessageType = MessageType.MSG) -> Packet:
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
        dst = entry.packet.dst
        if entry.attempts > 1 and dst != BROADCAST and self.router.path_to(dst) is None:
            # Flooding alone did not get an ACK and nobody has mentioned this
            # destination. Not on the first attempt: a node that has just
            # booted knows nobody, and asking then would be noise.
            self.router.query(dst)
        self.sim.log(f"{self.address}: sending {entry.packet} (attempt {entry.attempts})")
        self._transmit(entry.packet)
        self.sim.schedule(OUTBOX_RETRY_INTERVAL, lambda: self._attempt_delivery(entry))

    def _send_control(self, dst: Address, msg_type: MessageType, payload: bytes = b"") -> Packet:
        seq = next(self._seq)
        pkt = Packet(src=self.address, dst=dst, seq=seq, type=msg_type, payload=payload)
        self._transmit(pkt)
        return pkt

    def _send_ack(self, original: Packet) -> None:
        self._send_control(original.src, MessageType.ACK, struct.pack(">I", original.seq))

    def _on_ack(self, pkt: Packet) -> None:
        if len(pkt.payload) < 4:
            return
        (acked_seq,) = struct.unpack_from(">I", pkt.payload, 0)
        for entry in self.outbox:
            if entry.packet.dst == pkt.src and entry.packet.seq == acked_seq:
                self.outbox.remove(entry)
                self.sim.log(f"{self.address}: {entry.packet} acknowledged by {pkt.src}")
                return

    # ------------------------------------------------------------------ #
    # Transmission / reception plumbing
    # ------------------------------------------------------------------ #

    def _active_medium(self) -> Optional[Medium]:
        if self.line_intact and self.plc_medium is not None:
            return self.plc_medium
        return self.wifi_medium

    def _transmit(self, pkt: Packet) -> None:
        medium = self._active_medium()
        if medium is None:
            return
        self._put_on(medium, pkt)

    def _put_on(self, medium: Medium, pkt: Packet) -> None:
        self.seen[pkt.key()] = self.sim.now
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
        key = pkt.key()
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

        deliver_to_app = pkt.dst == self.address or pkt.dst == BROADCAST
        if deliver_to_app:
            if pkt.type == MessageType.MSG:
                self.sim.log(f"{self.address}: delivered {pkt}")
                self.inbox.append(pkt)
                if pkt.dst != BROADCAST:
                    self._send_ack(pkt)
            elif pkt.type == MessageType.ACK:
                self._on_ack(pkt)
            else:
                self.sim.log(f"{self.address}: received {pkt}")
                self.inbox.append(pkt)

        if pkt.dst != self.address:
            self._relay(pkt, arrived_via=medium)

    def _relay(self, pkt: Packet, arrived_via: Medium) -> None:
        for medium in (self.plc_medium, self.wifi_medium):
            if medium is not None and medium is not arrived_via:
                medium.transmit(self.sim, self.id, pkt.as_relayed().encode())

    # ------------------------------------------------------------------ #
    # Physical channel events
    # ------------------------------------------------------------------ #

    def line_damaged(self) -> None:
        if not self.line_intact:
            return
        self.line_intact = False
        self.sim.log(f"{self.address}: PLC line damaged, falling back to WiFi mesh")

    def line_restored(self) -> None:
        if self.line_intact:
            return
        self.line_intact = True
        self.sim.log(f"{self.address}: PLC line restored")
