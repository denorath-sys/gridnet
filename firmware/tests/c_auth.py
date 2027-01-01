# SPDX-License-Identifier: GPL-3.0-only
"""firmware/src/auth with the interface of the simulator's Authenticator."""

import collections.abc
import ctypes
import dataclasses
import types

from c_storage import CStorage
from test_against_simulator import CAddr, CPacket, c_addr, lib, to_c

from gridnet_sim.address import Address
from gridnet_sim.auth import Authenticator, Freshness, Trust

ctx, u8, u32, flag = ctypes.c_void_p, ctypes.c_uint8, ctypes.c_uint32, ctypes.c_bool
u8p, auth, packet = ctypes.POINTER(u8), ctypes.c_void_p, ctypes.POINTER(CPacket)
MAX_PEERS = 256
TRUST = [None, Trust.UNSIGNED, Trust.UNKNOWN, Trust.FIRST_CONTACT, Trust.PINNED]
FRESHNESS = [Freshness.NEW, Freshness.DUPLICATE, Freshness.OLD, Freshness.LATER]


class CRecord(ctypes.Structure):
    _fields_ = [("addr", CAddr), ("key", u8 * 32), ("highest", u32), ("floor", u32), ("mark", u32), ("hours", u8),
                ("seen", flag)]

    def fields(self):
        """What it says, without the unused bytes at its end, which can hold anything."""
        return bytes(self)[:CRecord.seen.offset + CRecord.seen.size].ljust(ctypes.sizeof(self), b"\0")


record = ctypes.POINTER(CRecord)
STORE_PEER = ctypes.CFUNCTYPE(None, ctx, u8, record)
STORE_DELIVERED = ctypes.CFUNCTYPE(None, ctx, u8, u32)
STORE_WEEK = ctypes.CFUNCTYPE(None, ctx, u8)
CONFLICT = ctypes.CFUNCTYPE(None, ctx, CAddr, u8p, u8p)


class CCallbacks(ctypes.Structure):
    _fields_ = [("ctx", ctx), ("store_peer", STORE_PEER), ("store_delivered", STORE_DELIVERED),
                ("store_week", STORE_WEEK), ("conflict", CONFLICT)]


for name, result, arguments in (
    ("gn_auth_init", None, [auth, CAddr, ctypes.c_char_p, ctypes.POINTER(CCallbacks)]),
    ("gn_auth_load_peer", None, [auth, u8, record]),
    ("gn_auth_load_delivered", None, [auth, u8, u32]),
    ("gn_auth_load_week", None, [auth, u8]),
    ("gn_auth_delivered", flag, [auth, u8, ctypes.POINTER(ctypes.c_size_t), ctypes.POINTER(u32)]),
    ("gn_auth_public_key", u8p, [auth]),
    ("gn_auth_tick", None, [auth]),
    ("gn_auth_accept", flag, [auth, CAddr, ctypes.c_char_p]),
    ("gn_auth_meet", flag, [auth, CAddr, ctypes.c_char_p]),
    ("gn_auth_judge", ctypes.c_int, [auth, packet]),
    ("gn_auth_impersonates_us", flag, [auth, packet]),
    ("gn_auth_has_conflict", flag, [auth, CAddr]),
    ("gn_auth_freshness", ctypes.c_int, [auth, packet]),
    ("gn_auth_message_freshness", ctypes.c_int, [auth, packet]),
    ("gn_auth_message_kept", None, [auth, packet]),
    ("gn_auth_knows_key", flag, [auth, CAddr]),
    ("gn_auth_is_acquaintance", flag, [auth, CAddr]),
    ("gn_auth_sign", None, [auth, packet, ctypes.c_char_p]),
    ("gn_auth_seal", flag, [auth, packet, flag, ctypes.c_char_p]),
    ("gn_auth_open", flag, [auth, packet, ctypes.c_char_p]),
    ("peek_auth_size", ctypes.c_size_t, []),
    ("peek_peer", record, [auth, ctypes.c_size_t]),
    ("peek_set_hours", None, [auth, ctypes.c_size_t, u8]),
    ("peek_set_key", ctypes.c_int, [auth, CAddr, ctypes.c_char_p]),
    ("peek_forget", None, [auth, ctypes.c_size_t]),
    ("peek_conflicts", ctypes.c_size_t, [auth, ctypes.POINTER(CAddr), ctypes.POINTER(u8 * 32)]),
):
    function = getattr(lib, name)
    function.restype, function.argtypes = result, arguments


class Live(collections.abc.MutableMapping):
    """One field of every peer the C code knows, for tests that look at the
    simulator's Store or change it."""

    def __init__(self, get, put=None, forget=None):
        self._get, self._put, self._forget = get, put, forget

    def __getitem__(self, addr):
        return self._get()[addr]

    def __iter__(self):
        return iter(self._get())

    def __len__(self):
        return len(self._get())

    def __setitem__(self, addr, value):
        self._put(addr, value)

    def __delitem__(self, addr):
        self._forget(addr)

    def __deepcopy__(self, memo):
        return dict(self)


class CAuth:
    _sealing_context = staticmethod(Authenticator._sealing_context)

    def __init__(self, own, store):
        self.address, self.store, self.duplicate_address, self.shown = own, store, False, []
        self._memory = ctypes.create_string_buffer(lib.peek_auth_size())
        self._a = ctypes.addressof(self._memory)
        self._callbacks = CCallbacks(None, STORE_PEER(self._store_peer), STORE_DELIVERED(self._store_delivered),
                                     STORE_WEEK(self._store_week), CONFLICT(self._conflict))
        lib.gn_auth_init(self._a, c_addr(own), store.secret, ctypes.byref(self._callbacks))
        self.public_key = bytes(lib.gn_auth_public_key(self._a)[:32])
        flash = getattr(store, "flash", None)
        self.flash = {slot: (rec, set(seqs)) for slot, (rec, seqs) in flash.items()} if flash is not None else {}
        self.storage = CStorage.switched_on(own, store)
        self.storage.load_auth(self._a)
        found = {slot: (rec.fields(), set(self._numbers(slot))) for slot, rec in self._records()}
        for slot in found.keys() - self.flash.keys():
            lib.peek_forget(self._a, slot)  # a test wanted it gone
        assert {slot: found[slot] for slot in self.flash} == self.flash, (found, self.flash)
        pins, hours = dict(store.pins), dict(store.hours)
        store.flash = self.flash
        store.pins = Live(lambda: self._field(lambda r: bytes(r.key)), self._set_key, self._forget)
        store.hours = Live(lambda: self._field(lambda r: r.hours), self._set_hours)
        if flash is None:
            for addr, key in pins.items():
                store.pins[addr] = key
            for addr, count in hours.items():
                store.hours[addr] = count

    # Flash

    def _store_peer(self, _, slot, rec):
        self.flash[slot] = (rec[0].fields(), set(self._numbers(slot)))
        self.storage.store_peer(slot, rec)

    def _store_delivered(self, _, slot, seq):
        self.flash[slot][1].add(seq)
        self.storage.store_delivered(slot, seq)

    def _store_week(self, _, hours):
        self.store.week_hours = hours
        self.storage.store_week(hours)

    def _conflict(self, _, addr, known, offered):
        self.shown.append((Address(*addr.b), bytes(known[:32]), bytes(offered[:32])))
        self.duplicate_address |= Address(*addr.b) == self.address

    # Looking inside

    def _numbers(self, slot):
        at, seq = ctypes.c_size_t(0), u32()
        while lib.gn_auth_delivered(self._a, slot, ctypes.byref(at), ctypes.byref(seq)):
            yield seq.value

    def _records(self):
        for slot in range(MAX_PEERS):
            rec = lib.peek_peer(self._a, slot)
            if rec:
                yield slot, rec[0]

    def _field(self, get):
        return {Address(*rec.addr.b): get(rec) for _, rec in self._records()}

    def _slot(self, addr):
        return next(slot for slot, rec in self._records() if Address(*rec.addr.b) == addr)

    def _set_key(self, addr, key):
        assert lib.peek_set_key(self._a, c_addr(addr), key) == 0

    def _set_hours(self, addr, hours):
        lib.peek_set_hours(self._a, self._slot(addr), hours)

    def _forget(self, addr):
        slot = self._slot(addr)
        lib.peek_forget(self._a, slot)
        self.flash.pop(slot, None)

    @property
    def conflicts(self):
        addrs, keys = (CAddr * 8)(), (u8 * 32 * 8)()
        return {Address(*addrs[i].b): bytes(keys[i]) for i in range(lib.peek_conflicts(self._a, addrs, keys))}

    @property
    def _sources(self):
        return {
            Address(*rec.addr.b): types.SimpleNamespace(
                messages=set(self._numbers(slot)), highest=rec.highest, floor=rec.floor, mark=rec.mark)
            for slot, rec in self._records() if rec.seen
        }

    # The Authenticator's interface

    def tick(self):
        lib.gn_auth_tick(self._a)

    def accept_conflict(self, addr, key):
        assert lib.gn_auth_accept(self._a, c_addr(addr), key)

    def meet(self, addr, key):
        return lib.gn_auth_meet(self._a, c_addr(addr), key)

    def judge(self, pkt):
        return TRUST[lib.gn_auth_judge(self._a, ctypes.byref(to_c(pkt)))]

    def impersonates_us(self, pkt):
        return lib.gn_auth_impersonates_us(self._a, ctypes.byref(to_c(pkt)))

    def freshness(self, pkt):
        return FRESHNESS[lib.gn_auth_freshness(self._a, ctypes.byref(to_c(pkt)))]

    def message_freshness(self, pkt):
        return FRESHNESS[lib.gn_auth_message_freshness(self._a, ctypes.byref(to_c(pkt)))]

    def message_kept(self, pkt):
        lib.gn_auth_message_kept(self._a, ctypes.byref(to_c(pkt)))

    def is_acquaintance(self, addr):
        return lib.gn_auth_is_acquaintance(self._a, c_addr(addr))

    def sign(self, pkt):
        out = ctypes.create_string_buffer(64)
        lib.gn_auth_sign(self._a, ctypes.byref(to_c(pkt)), out)
        return pkt.with_signature(out.raw)

    def seal(self, pkt, signed=False):
        out = ctypes.create_string_buffer(len(pkt.payload) + 16)
        if not lib.gn_auth_seal(self._a, ctypes.byref(to_c(pkt)), signed, out):
            return None
        sealed = dataclasses.replace(pkt, payload=out.raw)
        return self.sign(sealed) if signed else sealed

    def open(self, pkt):
        out = ctypes.create_string_buffer(max(1, len(pkt.payload)))
        if not lib.gn_auth_open(self._a, ctypes.byref(to_c(pkt)), out):
            return None
        return out.raw[:len(pkt.payload) - 16]
