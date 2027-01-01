# SPDX-License-Identifier: GPL-3.0-only
"""Shared broadcast medium — models one PLC segment or the WiFi mesh.

Each Medium is a collision domain: overlapping transmissions from different
members corrupt each other, exactly what CSMA/CA (carrier sense, random
backoff before transmitting) exists to avoid. This is a simplified model
(slotted backoff, no capture effect) — good enough to exercise the flooding
and store-and-forward logic in docs/protocol.md, not a PHY-accurate model of
CENELEC OFDM/FSK.

By default everyone attached hears everyone. `block()` makes a pair deaf to
each other, which is how a segment with bad attenuation is modeled: carrier
sensing and collisions then follow what each station can actually hear,
hidden terminals included.
"""

from __future__ import annotations

import random
from dataclasses import dataclass, field
from typing import Callable, Dict, FrozenSet, List, Optional, Set

from .packet import TYPE_CODE_MASK, TYPE_OFFSET

PROPAGATION_DELAY = 0.002  # seconds — arbitrary small constant, not modeled per-segment
BACKOFF_SLOT = 0.005  # seconds
MAX_BACKOFF_SLOTS = 8

# Routing cost of one hop over each kind of interface (docs/channels.md C4).
PLC_HOP_COST = 4
MESH_HOP_COST = 1


@dataclass
class _Transmission:
    start: float
    end: float
    node_id: str
    overlaps: List[str] = field(default_factory=list)  # stations that transmitted during this one


class Medium:
    """A single shared channel. `bitrate_bps` sets how long a frame occupies the
    channel (airtime = frame_bytes * 8 / bitrate_bps); `hop_cost` is what
    routing charges for crossing it."""

    def __init__(
        self,
        name: str,
        bitrate_bps: float,
        loss_probability: float = 0.0,
        rng: Optional[random.Random] = None,
        hop_cost: int = PLC_HOP_COST,
    ) -> None:
        self.name = name
        self.hop_cost = hop_cost
        self.bitrate_bps = bitrate_bps
        self.loss_probability = loss_probability
        self.rng = rng or random.Random()
        self.members: Dict[str, Callable[[bytes], None]] = {}
        self._transmissions: List[_Transmission] = []
        self._deaf_pairs: Set[FrozenSet[str]] = set()
        # Seconds of channel time actually transmitted, by message type code.
        self.airtime_by_type: Dict[int, float] = {}

    def attach(self, node_id: str, on_receive: Callable[[bytes], None]) -> None:
        self.members[node_id] = on_receive

    def detach(self, node_id: str) -> None:
        self.members.pop(node_id, None)

    def block(self, a: str, b: str) -> None:
        """Stations a and b stop hearing each other."""
        self._deaf_pairs.add(frozenset((a, b)))

    def unblock(self, a: str, b: str) -> None:
        self._deaf_pairs.discard(frozenset((a, b)))

    def hears(self, a: str, b: str) -> bool:
        return frozenset((a, b)) not in self._deaf_pairs

    def is_busy(self, now: float, node_id: str) -> bool:
        """Is the channel busy as far as `node_id` can tell?"""
        return any(t.start <= now < t.end and self.hears(node_id, t.node_id) for t in self._transmissions)

    def airtime(self, frame: bytes) -> float:
        return (len(frame) * 8) / self.bitrate_bps

    def transmit(
        self, sim, node_id: str, frame: bytes, still_wanted: Optional[Callable[[], bool]] = None
    ) -> None:
        """CSMA/CA: sense the channel; if busy, back off a random number of slots
        and retry. When clear, start transmitting (which may still collide with
        something that started in the same instant).

        `still_wanted` is asked each time, so a frame that became pointless
        while it waited for the channel is dropped instead of sent."""
        if node_id not in self.members or (still_wanted is not None and not still_wanted()):
            return
        if self.is_busy(sim.now, node_id):
            backoff = self.rng.randint(1, MAX_BACKOFF_SLOTS) * BACKOFF_SLOT
            sim.schedule(backoff, lambda: self.transmit(sim, node_id, frame, still_wanted))
            return

        duration = self.airtime(frame)
        code = frame[TYPE_OFFSET] & TYPE_CODE_MASK
        self.airtime_by_type[code] = self.airtime_by_type.get(code, 0.0) + duration
        start, end = sim.now, sim.now + duration
        tx = _Transmission(start=start, end=end, node_id=node_id)

        for other in self._transmissions:
            if other.end > start and other.start < end:
                other.overlaps.append(node_id)
                tx.overlaps.append(other.node_id)
        self._transmissions.append(tx)

        def deliver() -> None:
            self._transmissions.remove(tx)
            for member_id, callback in list(self.members.items()):
                if member_id == node_id or not self.hears(node_id, member_id):
                    continue
                if any(other == member_id or self.hears(member_id, other) for other in tx.overlaps):
                    sim.log(f"{self.name}: collision destroyed frame from {node_id} at {member_id}")
                    continue
                if self.rng.random() < self.loss_probability:
                    continue
                callback(frame)

        sim.schedule(duration + PROPAGATION_DELAY, deliver)
