# SPDX-License-Identifier: GPL-3.0-only
"""Messages that have arrived and that the user's Terminal has not fetched yet.

A message in here has been acknowledged, so it is never dropped: when there is no
room, a new one is not taken, and its sender keeps it (docs/threat-model.md D9).
A broadcast is acknowledged by nobody and comes only once, so there it is the
oldest that makes room."""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import TYPE_CHECKING, Dict, List, Optional

from .address import Address
from .packet import MessageType, Packet

if TYPE_CHECKING:
    from .auth import Trust

MAX_MESSAGES = 96
MAX_MESSAGES_FROM_STRANGERS = 48
MAX_MESSAGES_PER_SENDER = 24
MAX_BROADCASTS = 32
MAX_BROADCASTS_FROM_STRANGERS = 16
MAX_BROADCASTS_PER_SENDER = 4


@dataclass
class Kept:
    packet: Packet  # with its text, readable
    trust: Trust
    known: bool  # from an acquaintance, when it arrived
    hour: int  # of Inbox.hours


@dataclass
class Inbox:
    """Survives a power cut."""

    kept: Dict[int, Kept] = field(default_factory=dict)  # by a number that only ever grows
    last: int = 0
    hours: int = 0  # of our own uptime; there is no clock

    def has(self, pkt: Packet) -> bool:
        """It comes again if the power failed before its number was stored."""
        return any((k.packet.src, k.packet.seq, k.packet.type, k.packet.payload)
                   == (pkt.src, pkt.seq, pkt.type, pkt.payload) for k in self.kept.values())

    def _ids(self, broadcast: bool, known: Optional[bool] = None, src: Optional[Address] = None) -> List[int]:
        return [i for i, k in self.kept.items() if (k.packet.type == MessageType.BROADCAST) == broadcast
                and known in (None, k.known) and src in (None, k.packet.src)]

    def room_for(self, pkt: Packet, known: bool) -> Optional[int]:
        """None if there is none; 0 if there is; or which one has to go."""
        broadcast = pkt.type == MessageType.BROADCAST
        everybodys, strangers, theirs = self._ids(broadcast), self._ids(broadcast, False), self._ids(broadcast, src=pkt.src)
        if not broadcast:
            return None if (len(everybodys) >= MAX_MESSAGES or len(theirs) >= MAX_MESSAGES_PER_SENDER
                            or not known and len(strangers) >= MAX_MESSAGES_FROM_STRANGERS) else 0
        if len(theirs) >= MAX_BROADCASTS_PER_SENDER:
            return theirs[0]
        if len(everybodys) < MAX_BROADCASTS and (known or len(strangers) < MAX_BROADCASTS_FROM_STRANGERS):
            return 0
        if strangers:
            return strangers[0]
        return everybodys[0] if known else None

    def add(self, pkt: Packet, trust: Trust, known: bool, replaces: int = 0) -> None:
        self.kept.pop(replaces, None)
        self.last += 1
        self.kept[self.last] = Kept(pkt, trust, known, self.hours)

    def remove(self, number: int) -> bool:
        """The Terminal has it now."""
        return self.kept.pop(number, None) is not None
