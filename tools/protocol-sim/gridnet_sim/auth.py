"""Who sent this, and is it new? (docs/threat-model.md)

Trust-on-first-use pins from addresses to Ed25519 keys, conflicts between them,
and replay protection. An Authenticator only judges packets; asking for keys
and acting on the verdict is node.py's business.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from enum import Enum
from typing import Dict, List, Optional, Set, Tuple

from . import ed25519
from .address import Address
from .packet import MessageType, Packet

# A packet of one of these types without a signature is not a packet (D2).
ALWAYS_SIGNED = frozenset({
    MessageType.ROUTE, MessageType.BEACON, MessageType.BROADCAST, MessageType.APP_DATA, MessageType.IDENT,
})

REPLAY_WINDOW = 256  # sequence numbers, one bit each: 32 bytes per known node
MESSAGE_LIFETIME = 7 * 24 * 3600.0  # a sender gives up on a stored message after this
MARK_INTERVAL = 24 * 3600.0
SAVE_INTERVAL = 6 * 3600.0  # how often highest-seen counters go to flash
MAX_REMEMBERED = 1024  # delivered message numbers per source
SEQ_RESERVE = 1000  # docs/protocol.md: persist a counter ahead of the current one

# Acquaintance (D9): an address counts as one once its key has been in use, as
# far as we can hear, during this many separate hours. Hours of our own uptime,
# because the Adapter has no clock.
ACQUAINTED_AFTER = 24
ACQUAINTANCE_TICK = 3600.0
MAX_PINS = 256


class Trust(Enum):
    UNSIGNED = "unsigned"  # SRC is whatever the sender typed
    UNKNOWN = "unknown key"  # signed, by whom we cannot tell yet
    FIRST_CONTACT = "first contact"  # signed by the key we just pinned: consistent, nothing more
    PINNED = "pinned"  # signed by the key this address has always had


class Freshness(Enum):
    NEW = "new"
    DUPLICATE = "duplicate"
    OLD = "old"


@dataclass
class Store:
    """What survives a power cut. Pass a node's store to a new Node to reboot it."""

    secret: bytes
    pins: Dict[Address, bytes] = field(default_factory=dict)
    hours: Dict[Address, int] = field(default_factory=dict)  # see ACQUAINTED_AFTER
    highest: Dict[Address, int] = field(default_factory=dict)
    seq_reserved: int = 1
    introduced: bool = False


@dataclass
class _Source:
    """What we have seen of one node's sequence numbers. The bitmap covers the
    REPLAY_WINDOW numbers up to `highest`, bit 0 being `highest` itself."""

    highest: int
    bitmap: int = 1
    # Stored messages arrive up to a week late, far outside any window, so
    # those are remembered one by one. `floor` is what keeps that finite.
    messages: Set[int] = field(default_factory=set)
    floor: int = -1
    marks: List[Tuple[float, int]] = field(default_factory=list)


class Authenticator:
    def __init__(self, address: Address, store: Store) -> None:
        self.address = address
        self.store = store
        self.public_key = ed25519.public_key(store.secret)
        self.conflicts: Dict[Address, bytes] = {}  # address -> the key that is not the pinned one
        self.duplicate_address = False  # someone else signs as us
        self.verifications = 0
        self._heard_this_hour: Set[Address] = set()
        # After a reboot everything up to the saved counter counts as seen.
        self._sources = {
            addr: _Source(high, bitmap=(1 << REPLAY_WINDOW) - 1) for addr, high in store.highest.items()
        }

    # ------------------------------------------------------------------ #
    # Keys
    # ------------------------------------------------------------------ #

    def sign(self, pkt: Packet) -> Packet:
        return pkt.with_signature(ed25519.sign(self.store.secret, pkt.signed_content()))

    def judge(self, pkt: Packet) -> Optional[Trust]:
        """How far to believe pkt.src, or None to drop the packet. Pins the key
        of an address never seen before."""
        if not pkt.signature:
            return None if pkt.type in ALWAYS_SIGNED else Trust.UNSIGNED
        pinned, offered = self.store.pins.get(pkt.src), pkt.offered_key()
        key = offered if offered is not None else pinned
        if key is None:
            return None if pkt.type in (MessageType.IDENT, MessageType.BROADCAST) else Trust.UNKNOWN
        self.verifications += 1
        if not ed25519.verify(key, pkt.signed_content(), pkt.signature):
            return None
        if pinned is None:
            if len(self.store.pins) >= MAX_PINS and not self._forget_a_stranger():
                return None
            self.store.pins[pkt.src] = key
            return Trust.FIRST_CONTACT
        if key != pinned:
            self.conflicts[pkt.src] = key
            return None
        return Trust.PINNED

    def impersonates_us(self, pkt: Packet) -> bool:
        """`pkt` claims our address. Is it validly signed by somebody else?"""
        key = pkt.offered_key()
        if key is None or key == self.public_key:
            return False
        self.verifications += 1
        if not ed25519.verify(key, pkt.signed_content(), pkt.signature):
            return False
        self.duplicate_address = True
        return True

    def is_acquaintance(self, addr: Address) -> bool:
        return self.store.hours.get(addr, 0) >= ACQUAINTED_AFTER

    def tick(self) -> None:
        """Call every ACQUAINTANCE_TICK."""
        for addr in self._heard_this_hour:
            self.store.hours[addr] = min(self.store.hours.get(addr, 0) + 1, ACQUAINTED_AFTER)
        self._heard_this_hour.clear()

    def _forget_a_stranger(self) -> bool:
        """Make room for a key. Never an acquaintance: a forgotten address can
        be taken over by whoever is heard under it next."""
        strangers = [a for a in self.store.pins if not self.is_acquaintance(a)]
        if not strangers:
            return False
        victim = min(strangers, key=lambda a: self.store.hours.get(a, 0))
        for table in (self.store.pins, self.store.hours, self.store.highest, self._sources):
            table.pop(victim, None)
        return True

    def accept_conflict(self, addr: Address) -> None:
        """The user says the new key is right. Its counter starts over."""
        self.store.pins[addr] = self.conflicts.pop(addr)
        for table in (self._sources, self.store.highest, self.store.hours):
            table.pop(addr, None)

    # ------------------------------------------------------------------ #
    # Replay. Only ever asked about packets whose signature was verified:
    # otherwise one forged SEQ of 2**32-1 would silence a node for good.
    # ------------------------------------------------------------------ #

    def freshness(self, pkt: Packet) -> Freshness:
        """Record pkt's sequence number and say whether it was just sent. For
        everything that is about the present: who is in earshot, what is
        reachable, what is on fire."""
        fresh = self._in_window(pkt)
        if fresh is Freshness.NEW:
            self._heard_this_hour.add(pkt.src)
        return fresh

    def _in_window(self, pkt: Packet) -> Freshness:
        source = self._sources.get(pkt.src)
        if source is None:
            self._sources[pkt.src] = _Source(pkt.seq)
            return Freshness.NEW
        seq = pkt.seq
        ahead = seq - source.highest
        if ahead > 0:
            shifted = source.bitmap << ahead if ahead < REPLAY_WINDOW else 0
            source.bitmap = (shifted | 1) & ((1 << REPLAY_WINDOW) - 1)
            source.highest = seq
            return Freshness.NEW
        if -ahead >= REPLAY_WINDOW:
            return Freshness.OLD
        if source.bitmap >> -ahead & 1:
            return Freshness.DUPLICATE
        source.bitmap |= 1 << -ahead
        return Freshness.NEW

    def message_freshness(self, pkt: Packet, now: float) -> Freshness:
        """Has this message been delivered here before? Unlike freshness(),
        late is fine: a stored one may be a week old. Call freshness() first.

        Anything numbered at or below what we had already seen a full
        message lifetime ago cannot still be in its sender's outbox."""
        source, seq = self._sources[pkt.src], pkt.seq
        if not source.marks or now - source.marks[-1][0] >= MARK_INTERVAL:
            source.marks.append((now, source.highest))
        while source.marks and now - source.marks[0][0] > MESSAGE_LIFETIME:
            source.floor = max(source.floor, source.marks.pop(0)[1])
            source.messages = {s for s in source.messages if s > source.floor}
        if seq <= source.floor:
            return Freshness.OLD
        if seq in source.messages:
            return Freshness.DUPLICATE
        source.messages.add(seq)
        if len(source.messages) > MAX_REMEMBERED:
            # Somebody is sending more than we can remember. Forgetting would
            # let the oldest be replayed; refusing anything older does not.
            source.floor = min(source.messages)
            source.messages.discard(source.floor)
        return Freshness.NEW

    def save_counters(self) -> None:
        self.store.highest = {addr: s.highest for addr, s in self._sources.items() if addr in self.store.pins}
