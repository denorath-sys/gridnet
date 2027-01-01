# SPDX-License-Identifier: GPL-3.0-only
"""firmware/src/node behind the simulator's interface. Its callbacks lead to an
Authenticator: the simulator's, or firmware/src/auth."""

import collections
import ctypes

from c_auth import FRESHNESS, TRUST
from c_router import CRouter, address
from c_storage import CStorage
from test_against_simulator import PREFIX, CAddr, CPacket, c_addr, from_c, lib

from gridnet_sim.auth import Authenticator, StoredMessage
from gridnet_sim.packet import MessageType, Packet

ctx, iface_t, ms, u8p = ctypes.c_void_p, ctypes.c_int, ctypes.c_int64, ctypes.POINTER(ctypes.c_uint8)
packet, flag, u32 = ctypes.POINTER(CPacket), ctypes.c_bool, ctypes.c_uint32


class CClaim(ctypes.Structure):
    _fields_ = [("until", ctypes.c_int), ("name", ctypes.c_uint64)]


class CMessage(ctypes.Structure):
    _fields_ = [("dst", CAddr), ("seq", u32), ("age", u32), ("type", ctypes.c_uint8), ("len", ctypes.c_uint8),
                ("is_signed", flag)]


message = ctypes.POINTER(CMessage)
SIGNATURES = [
    ("transmit", None, [iface_t, u8p, ctypes.c_size_t, CClaim]),
    ("airtime", u32, [iface_t, ctypes.c_size_t]),
    ("random", u32, [u32]),
    ("judge", ctypes.c_int, [packet]),
    ("impersonates_us", flag, [packet]),
    ("has_conflict", flag, [CAddr]),
    ("freshness", ctypes.c_int, [packet]),
    ("message_freshness", ctypes.c_int, [packet]),
    ("message_kept", None, [packet]),
    ("knows_key", flag, [CAddr]),
    ("is_acquaintance", flag, [CAddr]),
    ("sign", None, [packet, u8p]),
    ("seal", flag, [packet, flag, u8p]),
    ("open", flag, [packet, u8p]),
    ("store", flag, [message, u8p]),
    ("load", flag, [u32, u8p]),
    ("store_age", None, [u32, u32]),
    ("store_seq", flag, [u32]),
    ("store_introduced", None, []),
    ("deliver", flag, [packet, ctypes.c_int]),
    ("settled", None, [u32, flag]),
]
TYPES = {name: ctypes.CFUNCTYPE(result, ctx, *arguments) for name, result, arguments in SIGNATURES}


class CCallbacks(ctypes.Structure):
    _fields_ = [("ctx", ctx)] + [(name, TYPES[name]) for name, _, _ in SIGNATURES]


class CConfig(ctypes.Structure):
    _fields_ = [("address", CAddr), ("public_key", ctypes.c_uint8 * 32), ("hash_key", ctypes.c_uint8 * 16),
                ("seq", u32), ("introduced", flag), ("cb", CCallbacks)]


node = ctypes.c_void_p
for name, result, arguments in (
    ("gn_node_init", None, [node, ctypes.POINTER(CConfig), ms]),
    ("gn_node_attach", None, [node, iface_t, ctypes.c_uint8, ms]),
    ("gn_node_switch", None, [node, iface_t, flag, ms]),
    ("gn_node_leave", None, [node, iface_t, ms]),
    ("gn_node_resume", flag, [node, message, ms]),
    ("gn_node_run", None, [node, ms]),
    ("gn_node_next", ms, [node]),
    ("gn_node_receive", None, [node, iface_t, ctypes.c_char_p, ctypes.c_size_t, ms]),
    ("gn_node_send", ctypes.c_int, [node, CAddr, ctypes.c_int, ctypes.c_char_p, ctypes.c_size_t, flag,
                                    ctypes.POINTER(u32), ms]),
    ("gn_node_broadcast", ctypes.c_int, [node, ctypes.c_char_p, ctypes.c_size_t, ms]),
    ("gn_node_still_wanted", flag, [node, iface_t, CClaim, ms]),
    ("peek_size", ctypes.c_size_t, []),
    ("peek_router", node, [node]),
    ("peek_outbox", ctypes.c_size_t, [node, ctypes.POINTER(u32)]),
    ("peek_seq", u32, [node]),
    ("peek_skip_to", None, [node, u32]),
    ("peek_forget_recent", None, [node]),
    ("peek_send_routing", None, [node, iface_t, ctypes.c_int, ctypes.c_char_p, ctypes.c_size_t, ms]),
):
    function = getattr(lib, name)
    function.restype, function.argtypes = result, arguments


class CNode:
    """`clock` gives milliseconds. The owner calls run() when next_due()."""

    def __init__(self, own, store, clock, random, transmit, airtime, deliver, authenticator=Authenticator):
        self.address, self.store, self.clock = own, store, clock
        self.auth = authenticator(own, store)
        self.storage = getattr(self.auth, "storage", None) or CStorage.switched_on(own, store)
        assert self.storage.state() == (store.seq_reserved, store.introduced)
        self.media = [None] * 3  # powerline, mesh, and the link between a Terminal and its Adapter
        self._random, self._transmit, self._airtime, self._deliver_to = random, transmit, airtime, deliver
        self.settled = []  # (seq, acknowledged)
        self.errors = []
        self.loads = collections.Counter()  # by seq: how often each message was tried
        callbacks = CCallbacks(None, *(TYPES[name](self._guard(name)) for name, _, _ in SIGNATURES))
        self._config = CConfig(
            c_addr(own), (ctypes.c_uint8 * 32)(*self.auth.public_key), (ctypes.c_uint8 * 16)(*range(16)),
            store.seq_reserved, store.introduced, callbacks,
        )
        self._memory = ctypes.create_string_buffer(lib.peek_size())
        self._n = ctypes.addressof(self._memory)
        lib.gn_node_init(self._n, ctypes.byref(self._config), clock())
        self.router = CRouter.inside(lib.peek_router(self._n), clock, self.media)

    def _guard(self, name):
        """ctypes swallows exceptions in callbacks; keep them for check()."""
        method = getattr(self, "_on_" + name)

        def call(_, *args):
            try:
                return method(*args)
            except Exception as exc:  # noqa: BLE001
                self.errors.append(exc)
                return 0

        return call

    def check(self):
        if self.errors:
            raise self.errors[0]

    # What the C code asks for.

    def _on_transmit(self, i, data, size, claim):
        copy = CClaim(claim.until, claim.name)
        self._transmit(self.media[i], PREFIX + bytes(data[:size]),
                       lambda: lib.gn_node_still_wanted(self._n, i, copy, self.clock()))

    def _on_airtime(self, i, size):
        return round(self._airtime(self.media[i], len(PREFIX) + size))

    def _on_random(self, limit):
        return self._random(limit)

    def _on_judge(self, pkt):
        return TRUST.index(self.auth.judge(from_c(pkt[0])))

    def _on_impersonates_us(self, pkt):
        return self.auth.impersonates_us(from_c(pkt[0]))

    def _on_has_conflict(self, addr):
        return address(addr) in self.auth.conflicts

    def _on_freshness(self, pkt):
        return FRESHNESS.index(self.auth.freshness(from_c(pkt[0])))

    def _on_message_freshness(self, pkt):
        return FRESHNESS.index(self.auth.message_freshness(from_c(pkt[0])))

    def _on_message_kept(self, pkt):
        self.auth.message_kept(from_c(pkt[0]))

    def _on_knows_key(self, addr):
        return address(addr) in self.store.pins

    def _on_is_acquaintance(self, addr):
        return self.auth.is_acquaintance(address(addr))

    def _on_sign(self, pkt, out):
        ctypes.memmove(out, self.auth.sign(from_c(pkt[0])).signature, 64)

    def _on_seal(self, pkt, is_signed, out):
        sealed = self.auth.seal(from_c(pkt[0]), is_signed)
        if sealed is None:
            return False
        ctypes.memmove(out, sealed.payload, len(sealed.payload))
        return True

    def _on_open(self, pkt, out):
        text = self.auth.open(from_c(pkt[0]))
        if text is None:
            return False
        ctypes.memmove(out, text, len(text))
        return True

    def _on_store(self, msg, text):
        m = msg[0]
        pkt = Packet(src=self.address, dst=address(m.dst), seq=m.seq, type=MessageType(m.type),
                     payload=bytes(text[:m.len]))
        self.store.outbox[m.seq] = StoredMessage(pkt, m.is_signed, m.age)
        return self.storage.store(msg, text)

    def _on_load(self, seq, out):
        self.loads[seq] += 1
        text = self.store.outbox[seq].packet.payload
        assert self.storage.load(seq, out) and bytes(out[:len(text)]) == text
        return True

    def _on_store_age(self, seq, age):
        self.store.outbox[seq].age = age
        self.storage.store_age(seq, age)

    def _on_store_seq(self, seq):
        self.store.seq_reserved = seq
        return self.storage.store_seq(seq)

    def _on_store_introduced(self):
        self.store.introduced = True
        self.storage.store_introduced()

    def _on_deliver(self, pkt, trust):
        return self._deliver_to(from_c(pkt[0]), TRUST[trust])

    def _on_settled(self, seq, acknowledged):
        del self.store.outbox[seq]
        self.storage.settled(seq)
        self.settled.append((seq, acknowledged))

    # What we ask of the C code.

    def _index(self, medium):
        return next(i for i, m in enumerate(self.media) if m is medium)

    def attach(self, medium, iface):
        self.media[iface] = medium
        lib.gn_node_attach(self._n, iface, medium.hop_cost, self.clock())
        self.check()

    def switch(self, medium, up):
        lib.gn_node_switch(self._n, self._index(medium), up, self.clock())
        self.check()

    def leave(self, medium):
        lib.gn_node_leave(self._n, self._index(medium), self.clock())
        self.check()

    def resume(self):
        """What a real node does after a reboot."""
        self.storage.resume(self._n, self.clock())
        assert self.outbox() == sorted(self.store.outbox)
        self.check()

    def next_due(self):
        return lib.gn_node_next(self._n)

    def run(self):
        lib.gn_node_run(self._n, self.clock())
        self.check()

    def receive(self, frame, medium):
        body = ctypes.create_string_buffer(frame[4:], len(frame) - 4)
        lib.gn_node_receive(self._n, self._index(medium), body, len(body), self.clock())
        self.check()

    def send(self, dst, text, msg_type, signed):
        """The packet as numbered, or an error."""
        seq = u32()
        error = lib.gn_node_send(self._n, c_addr(dst), int(msg_type), text, len(text), signed, ctypes.byref(seq),
                                 self.clock())
        self.check()
        return error or Packet(src=self.address, dst=dst, seq=seq.value, type=msg_type, payload=text)

    def broadcast(self, text):
        error = lib.gn_node_broadcast(self._n, text, len(text), self.clock())
        self.check()
        return error

    def outbox(self):
        seqs = (u32 * 32)()
        return list(seqs[:lib.peek_outbox(self._n, seqs)])

    def seq(self):
        return lib.peek_seq(self._n)

    def skip_to(self, seq):
        lib.peek_skip_to(self._n, seq)

    def forget_recent(self):
        lib.peek_forget_recent(self._n)

    def send_routing(self, medium, msg_type, payload=b""):
        lib.peek_send_routing(self._n, self._index(medium), int(msg_type), payload, len(payload), self.clock())
        self.check()
