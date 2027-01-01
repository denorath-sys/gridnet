# SPDX-License-Identifier: GPL-3.0-only
"""firmware/src/inbox, on top of CAuth and its storage."""

import ctypes

from c_auth import TRUST
from test_against_simulator import CAddr, CPacket, from_c, lib, to_c

from gridnet_sim.address import Address
from gridnet_sim.packet import MessageType

u8, u32, flag, pointer = ctypes.c_uint8, ctypes.c_uint32, ctypes.c_bool, ctypes.c_void_p
ARRIVED = ctypes.CFUNCTYPE(None, pointer, ctypes.POINTER(CPacket), ctypes.c_int, u32)


class CKept(ctypes.Structure):
    _fields_ = [("id", u32), ("hour", u32), ("src", CAddr), ("seq", u32), ("type", u8), ("len", u8),
                ("trust", ctypes.c_int), ("known", flag)]


for name, result, arguments in (
    ("peek_inbox_size", ctypes.c_size_t, []),
    ("peek_inbox_init", None, [pointer, pointer, pointer, ARRIVED]),
    ("gn_inbox_deliver", flag, [pointer, ctypes.POINTER(CPacket), ctypes.c_int]),
    ("gn_inbox_next", flag, [pointer, u32, ctypes.POINTER(CKept), ctypes.c_char_p]),
    ("gn_inbox_age", u32, [pointer, ctypes.POINTER(CKept)]),
    ("gn_inbox_remove", flag, [pointer, u32]),
):
    function = getattr(lib, name)
    function.restype, function.argtypes = result, arguments


class CInbox:
    def __init__(self, auth, arrived=lambda pkt, trust, number: None):
        self._auth = auth  # keeps its memory, and the storage's
        self._memory = ctypes.create_string_buffer(lib.peek_inbox_size())
        self._i = ctypes.addressof(self._memory)
        self._arrived = ARRIVED(lambda _, pkt, trust, number: arrived(from_c(pkt[0]), TRUST[trust], number))
        lib.peek_inbox_init(self._i, auth.storage._s, auth._a, self._arrived)

    def deliver(self, pkt, trust):
        return lib.gn_inbox_deliver(self._i, ctypes.byref(to_c(pkt)), TRUST.index(trust))

    def next(self, after=0):
        """(number, src, seq, type, text, trust, known, age) or None."""
        msg, text = CKept(), ctypes.create_string_buffer(255)
        if not lib.gn_inbox_next(self._i, after, ctypes.byref(msg), text):
            return None
        return (msg.id, Address(*msg.src.b), msg.seq, MessageType(msg.type), text.raw[:msg.len], TRUST[msg.trust],
                msg.known, lib.gn_inbox_age(self._i, ctypes.byref(msg)))

    def all(self):
        found = []
        while (msg := self.next(found[-1][0] if found else 0)) is not None:
            found.append(msg)
        return found

    def remove(self, number):
        return lib.gn_inbox_remove(self._i, number)
