# SPDX-License-Identifier: GPL-3.0-only
"""Who sent this, and is it new? (docs/threat-model.md)

Trust-on-first-use pins from addresses to Ed25519 keys, conflicts between them,
replay protection, and the encryption of what is meant for one node only. An
Authenticator only judges packets; asking for keys and acting on the verdict is
node.py's business.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, field, replace
from enum import Enum
from typing import Dict, Optional, Set, Tuple

from . import ed25519, sealing
from .address import BROADCAST, Address
from .inbox import Inbox
from .packet import FLAG_SIGNED, MessageType, Packet

# A packet of one of these types without a signature is not a packet (D2).
ALWAYS_SIGNED = frozenset({
    MessageType.ROUTE, MessageType.BEACON, MessageType.BROADCAST, MessageType.IDENT,
})

REPLAY_WINDOW = 256  # sequence numbers, one bit each: 32 bytes per known node
MESSAGE_LIFETIME_HOURS = 7 * 24  # a sender gives up on a stored message after this
SAVE_INTERVAL = 3600.0  # how often the ages of waiting messages go to flash
SAVE_FIRST = 60.0  # after a reboot
AGE_LOST = SAVE_INTERVAL / 2  # by a reboot, on average. Without it, messages never expire if none lasts an hour
MAX_REMEMBERED = 1024  # delivered message numbers, of all senders together
MAX_CONFLICTS = 8
# Each message kept is a write to flash, which lasts for so many. How many to take
# at once, and how many more per hour: from each acquaintance, and from all
# strangers together. Whoever has more to say is not refused but put off.
MESSAGES_FROM_ACQUAINTANCE = (500, 120)
MESSAGES_FROM_STRANGERS = (300, 240)
SEQ_RESERVE = 1000  # docs/protocol.md: persist a counter ahead of the current one

# Acquaintance (D9): an address counts as one once its key has been in use, as
# far as we can hear, during this many separate hours. Hours of our own uptime,
# because the Adapter has no clock.
# The same tick writes down what must survive a reboot.
ACQUAINTED_AFTER = 24
ACQUAINTANCE_TICK = 3600.0
MAX_PINS = 256
MAX_PINS_FOR_PRESENCE = 192  # the rest is for those who have something to say


class Trust(Enum):
    UNSIGNED = "unsigned"  # SRC is whatever the sender typed
    UNKNOWN = "unknown key"  # signed or sealed, by whom we cannot tell yet
    FIRST_CONTACT = "first contact"  # the key we just pinned: consistent, nothing more
    PINNED = "pinned"  # the key this address has always had


class Freshness(Enum):
    NEW = "new"
    DUPLICATE = "duplicate"
    OLD = "old"
    LATER = "too many"  # not now; its sender will try again


@dataclass
class StoredMessage:
    packet: Packet  # not sealed or signed: that is done at each attempt
    signed: bool
    age: float = 0.0  # as of the last SAVE_INTERVAL; there is no clock to tell when it was written


@dataclass
class Store:
    """What survives a power cut. Pass a node's store to a new Node to reboot it."""

    secret: bytes
    pins: Dict[Address, bytes] = field(default_factory=dict)
    hours: Dict[Address, int] = field(default_factory=dict)  # see ACQUAINTED_AFTER
    highest: Dict[Address, int] = field(default_factory=dict)  # these two: as of the last hour
    floors: Dict[Address, Tuple[int, int]] = field(default_factory=dict)  # _Source.floor and .mark
    delivered: Dict[Address, Set[int]] = field(default_factory=dict)  # written as each message arrives
    week_hours: int = 0
    seq_reserved: int = 1
    introduced: bool = False
    outbox: Dict[int, "StoredMessage"] = field(default_factory=dict)  # by SEQ
    inbox: Inbox = field(default_factory=Inbox)


@dataclass
class _Source:
    """What we have seen of one node's sequence numbers. The bitmap covers the
    REPLAY_WINDOW numbers up to `highest`, bit 0 being `highest` itself."""

    highest: int
    bitmap: int = 1
    # Stored messages arrive up to a week late, far outside any window, so
    # those are remembered one by one. `floor` is what keeps that finite:
    # nothing numbered up to there is accepted any more. `mark` is the floor
    # to be, what `highest` was when the current week began.
    messages: Set[int] = field(default_factory=set)
    floor: int = 0
    mark: int = 0


class Authenticator:
    def __init__(self, address: Address, store: Store) -> None:
        self.address = address
        self.store = store
        self.public_key = ed25519.public_key(store.secret)
        self.conflicts: Dict[Address, bytes] = {}  # address -> the key that is not the pinned one
        self.duplicate_address = False  # someone else signs as us
        self.verifications = 0
        self._heard_this_hour: Set[Address] = set()
        self._taken: Dict[Optional[Address], int] = {}  # of the allowance for messages; None: by strangers
        # After a reboot everything up to the saved counter counts as seen.
        self._sources = {
            addr: _Source(high, (1 << REPLAY_WINDOW) - 1, set(store.delivered.get(addr, ())), *store.floors[addr])
            for addr, high in store.highest.items()
        }

    # ------------------------------------------------------------------ #
    # Keys
    # ------------------------------------------------------------------ #

    def sign(self, pkt: Packet) -> Packet:
        return pkt.with_signature(ed25519.sign(self.store.secret, pkt.signed_content()))

    @staticmethod
    def _sealing_context(pkt: Packet, signed: bool) -> Tuple[bytes, bytes]:
        """(nonce, associated data). A node never uses a SEQ twice, reboots
        included (Store.seq_reserved), and SRC keeps the two directions of one
        key apart, so neither does a nonce repeat. Whether there is a signature
        is covered so that removing it does not go unnoticed."""
        nonce = pkt.src.to_bytes() + struct.pack(">I", pkt.seq) + bytes(4)
        return nonce, pkt.dst.to_bytes() + bytes([int(pkt.type) | (FLAG_SIGNED if signed else 0)])

    def seal(self, pkt: Packet, signed: bool = False) -> Optional[Packet]:
        """Encrypt pkt's payload for pkt.dst, then sign if asked to. None if
        we do not know that node's key."""
        peer = self.store.pins.get(pkt.dst)
        key = None if peer is None else sealing.pair_key(self.store.secret, peer)
        if key is None:
            return None
        nonce, aad = self._sealing_context(pkt, signed)
        sealed = replace(pkt, payload=sealing.encrypt(key, nonce, pkt.payload, aad))
        return self.sign(sealed) if signed else sealed

    def open(self, pkt: Packet) -> Optional[bytes]:
        """The payload of a packet sealed for us, or None if its sender's key,
        as we know it, did not seal it."""
        peer = self.store.pins.get(pkt.src)
        key = None if peer is None else sealing.pair_key(self.store.secret, peer)
        if key is None:
            return None
        nonce, aad = self._sealing_context(pkt, bool(pkt.signature))
        return sealing.decrypt(key, nonce, pkt.payload, aad)

    def judge(self, pkt: Packet) -> Optional[Trust]:
        """How far to believe pkt.src, or None to drop the packet. Pins the key
        of an address never seen before."""
        if pkt.is_sealed and pkt.dst == self.address:
            if pkt.src not in self.store.pins:
                return Trust.UNKNOWN
            if self.open(pkt) is None:
                return None
            if not pkt.signature:
                return Trust.PINNED  # nobody else could have sealed it
        if not pkt.signature:
            return None if pkt.type in ALWAYS_SIGNED else Trust.UNSIGNED
        pinned, offered = self.store.pins.get(pkt.src), pkt.offered_key()
        key = offered if offered is not None else pinned
        if key is None:
            return None if pkt.type in (MessageType.IDENT, MessageType.BROADCAST) else Trust.UNKNOWN
        self.verifications += 1
        # Between two others it is not for us to say whose key is right: one of
        # them may know better, and either can tell. Carry it as a stranger's.
        refused = None if pkt.dst in (self.address, BROADCAST) else Trust.UNKNOWN
        if not ed25519.verify(key, pkt.signed_content(), pkt.signature):
            return refused
        if pkt.type == MessageType.BROADCAST and pkt.dst == BROADCAST:
            refused = Trust.UNKNOWN  # that goes for a call to everybody too, once we know that it has an author
        if pinned is None:
            if pkt.is_presence and len(self.store.pins) >= MAX_PINS_FOR_PRESENCE:
                return refused
            if len(self.store.pins) >= MAX_PINS and not self._forget_a_stranger():
                return None
            self.store.pins[pkt.src] = key
            return Trust.FIRST_CONTACT
        if key != pinned:
            if pkt.src not in self.conflicts and len(self.conflicts) >= MAX_CONFLICTS:
                del self.conflicts[next(iter(self.conflicts))]  # whoever is still there will be heard again
            self.conflicts[pkt.src] = key
            return refused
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
        store = self.store
        for addr in self._heard_this_hour:
            store.hours[addr] = min(store.hours.get(addr, 0) + 1, ACQUAINTED_AFTER)
        self._heard_this_hour.clear()
        for whose, taken in self._taken.items():
            per_hour = (MESSAGES_FROM_STRANGERS if whose is None else MESSAGES_FROM_ACQUAINTANCE)[1]
            self._taken[whose] = max(0, taken - per_hour)
        store.week_hours += 1
        if store.week_hours >= MESSAGE_LIFETIME_HOURS:
            # Anything numbered up to what we had already seen a full message
            # lifetime ago cannot still be in its sender's outbox.
            store.week_hours = 0
            for addr, source in self._sources.items():
                self._raise_floor(addr, source.mark)
                source.mark = source.highest
        for addr in self._sources:
            self._save(addr)

    def _forget_a_stranger(self) -> bool:
        """Make room for a key. Never an acquaintance: a forgotten address can
        be taken over by whoever is heard under it next."""
        strangers = [a for a in self.store.pins if not self.is_acquaintance(a)]
        if not strangers:
            return False
        victim = min(strangers, key=lambda a: self.store.hours.get(a, 0))
        self._start_over(victim)
        del self.store.pins[victim]
        return True

    def accept_conflict(self, addr: Address, key: bytes) -> None:
        """The user says `key` is right. That is the one they were shown, not
        whichever has come in since. Its counter starts over."""
        self._start_over(addr)
        self.store.pins[addr] = key

    def meet(self, addr: Address, key: bytes) -> bool:
        """The user has paired us with `addr`: it has this key and is an
        acquaintance from the start. False if there is no room."""
        if self.store.pins.get(addr) != key:
            if addr not in self.store.pins and len(self.store.pins) >= MAX_PINS and not self._forget_a_stranger():
                return False
            self.accept_conflict(addr, key)
        self.conflicts.pop(addr, None)
        self.store.hours[addr] = max(ACQUAINTED_AFTER, self.store.hours.get(addr, 0))
        if addr in self._sources:
            self._save(addr)
        return True

    def _start_over(self, addr: Address) -> None:
        for table in (self._sources, self.conflicts, self.store.highest, self.store.hours, self.store.floors,
                      self.store.delivered):
            table.pop(addr, None)
        self._heard_this_hour.discard(addr)
        self._taken.pop(addr, None)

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

    def message_freshness(self, pkt: Packet) -> Freshness:
        """Has this message been delivered here before? Unlike freshness(),
        late is fine: a stored one may be a week old. Call freshness() first,
        and message_kept() once the message is safe."""
        source, seq = self._sources[pkt.src], pkt.seq
        if seq <= source.floor:
            return Freshness.OLD
        if seq in source.messages:
            return Freshness.DUPLICATE
        whose, (burst, _) = self._allowance(pkt.src)
        return Freshness.NEW if self._taken.get(whose, 0) < burst else Freshness.LATER

    def _allowance(self, addr: Address) -> Tuple[Optional[Address], Tuple[int, int]]:
        return (addr, MESSAGES_FROM_ACQUAINTANCE) if self.is_acquaintance(addr) else (None, MESSAGES_FROM_STRANGERS)

    def message_kept(self, pkt: Packet) -> None:
        """This message, which was NEW, is where a power cut cannot reach it.
        Not before: it would be acknowledged when it comes again, and never
        shown. Between the two a power cut shows it twice."""
        source = self._sources[pkt.src]
        self._spend(pkt.src)
        source.messages.add(pkt.seq)
        if sum(len(s.messages) for s in self._sources.values()) > MAX_REMEMBERED:
            # More than we can remember. Forgetting would let the oldest be
            # replayed; refusing anything older from its sender does not.
            addr = max((a for a in self.store.pins if a in self._sources),
                       key=lambda a: (bool(self._sources[a].messages) and not self.is_acquaintance(a),
                                      len(self._sources[a].messages)))
            self._raise_floor(addr, min(self._sources[addr].messages))
        # Right away: a recording must not become news by a power cut.
        self.store.delivered.setdefault(pkt.src, set()).add(pkt.seq)
        if pkt.src not in self.store.highest:
            self._save(pkt.src)

    def _spend(self, addr: Address) -> None:
        whose, _ = self._allowance(addr)
        self._taken[whose] = self._taken.get(whose, 0) + 1

    def take_broadcast(self, addr: Address) -> bool:
        """May one more from `addr` be written to flash? It counts like a
        message."""
        whose, (burst, _) = self._allowance(addr)
        if self._taken.get(whose, 0) >= burst:
            return False
        self._spend(addr)
        return True

    def _raise_floor(self, addr: Address, floor: int) -> None:
        source = self._sources[addr]
        source.floor = max(source.floor, floor)
        source.messages = {seq for seq in source.messages if seq > source.floor}

    def _save(self, addr: Address) -> None:
        source = self._sources[addr]
        self.store.highest[addr] = source.highest
        self.store.floors[addr] = source.floor, source.mark
        if addr in self.store.delivered:
            self.store.delivered[addr] = set(source.messages)
