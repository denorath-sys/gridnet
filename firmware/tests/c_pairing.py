# SPDX-License-Identifier: GPL-3.0-only
"""firmware/src/pairing with the interface of the simulator's Adapter and
Terminal."""

import ctypes

from test_against_simulator import CAddr, c_addr, lib

from gridnet_sim.address import Address
from gridnet_sim.pairing import Light, Link, Result

ctx, u8p, i64, flag, size = ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint8), ctypes.c_int64, ctypes.c_bool, ctypes.c_size_t
text = ctypes.c_char_p
NEVER = 2**63 - 1


class CLink(ctypes.Structure):
    _fields_ = [("address", CAddr), ("key", ctypes.c_uint8 * 32), ("wifi", ctypes.c_uint8 * 16)]

    @classmethod
    def of(cls, link):
        return cls.from_buffer_copy(link.address.to_bytes() + link.key + link.wifi)

    def link(self):
        return Link(Address.from_bytes(bytes(self.address.b)), bytes(self.key), bytes(self.wifi))


link_p = ctypes.POINTER(CLink)
SEND = ctypes.CFUNCTYPE(None, ctx, u8p, size)
RANDOM = ctypes.CFUNCTYPE(None, ctx, u8p, size)
KEEP = ctypes.CFUNCTYPE(flag, ctx, link_p, CAddr, u8p)
FOUND = ctypes.CFUNCTYPE(None, ctx, u8p, flag)
RESULT = ctypes.CFUNCTYPE(None, ctx, ctypes.c_int, link_p)


class CAdapterCallbacks(ctypes.Structure):
    _fields_ = [("ctx", ctx), ("send", SEND), ("random", RANDOM), ("keep", KEEP)]


class CTerminalCallbacks(ctypes.Structure):
    _fields_ = [("ctx", ctx), ("send", SEND), ("random", RANDOM), ("found", FOUND), ("result", RESULT)]


for name, result, arguments in (
    ("peek_adapter_size", size, []),
    ("peek_terminal_size", size, []),
    ("peek_adapter_id", u8p, [ctx]),
    ("peek_adapter_tries", ctypes.c_int, [ctx]),
    ("gn_adapter_init", None, [ctx, text, link_p, ctypes.POINTER(CAdapterCallbacks), i64]),
    ("gn_adapter_receive", None, [ctx, text, size, i64]),
    ("gn_adapter_light", ctypes.c_int, [ctx, i64]),
    ("gn_terminal_init", None, [ctx, CAddr, text, ctypes.POINTER(CTerminalCallbacks)]),
    ("gn_terminal_seek", None, [ctx, i64]),
    ("gn_terminal_choose", None, [ctx, text, flag, ctypes.c_uint8, i64]),
    ("gn_terminal_enter", flag, [ctx, text, i64]),
    ("gn_terminal_stop", None, [ctx]),
    ("gn_terminal_receive", None, [ctx, text, size, i64]),
    ("gn_terminal_run", None, [ctx, i64]),
    ("gn_terminal_next", i64, [ctx]),
    ("gn_pairing_wifi", None, [link_p, text, text]),
    ("gn_pairing_add_link", size, [link_p, size, link_p]),
    ("gn_cpace_generator", None, [text] + 3 * [text, size]),
    ("gn_cpace_key", flag, [text, text, size, text, text, text, text, text, size, text, size]),
):
    function = getattr(lib, name)
    function.restype, function.argtypes = result, arguments


def _random(random_bytes):
    def fill(_, out, count):
        ctypes.memmove(out, random_bytes(count), count)
    return RANDOM(fill)


class CAdapter:
    def __init__(self, key, own, send, random_bytes, keep, now):
        self._memory = ctypes.create_string_buffer(lib.peek_adapter_size())
        self._callbacks = CAdapterCallbacks(
            None, SEND(lambda _, frame, count: send(bytes(frame[:count]))), _random(random_bytes),
            KEEP(lambda _, link, terminal, its: keep(link[0].link(), Address.from_bytes(bytes(terminal.b)),
                                                     bytes(its[:32]))))
        lib.gn_adapter_init(self._memory, key, own and ctypes.byref(CLink.of(own)), ctypes.byref(self._callbacks), now)

    def receive(self, frame, now):
        lib.gn_adapter_receive(self._memory, frame, len(frame), now)

    def light(self, now):
        return Light(lib.gn_adapter_light(self._memory, now))

    @property
    def id(self):
        return bytes(lib.peek_adapter_id(self._memory)[:8])

    @property
    def tries(self):
        return lib.peek_adapter_tries(self._memory)


class CTerminal:
    def __init__(self, address, key, send, random_bytes, found, result):
        self._memory = ctypes.create_string_buffer(lib.peek_terminal_size())
        self._callbacks = CTerminalCallbacks(
            None, SEND(lambda _, frame, count: send(bytes(frame[:count]))), _random(random_bytes),
            FOUND(lambda _, adapter, owned: found(bytes(adapter[:8]), owned)),
            RESULT(lambda _, what, link: result(Result(what), link[0].link() if link else None)))
        lib.gn_terminal_init(self._memory, c_addr(address), key, ctypes.byref(self._callbacks))

    def seek(self, now):
        lib.gn_terminal_seek(self._memory, now)

    def choose(self, adapter, take_over, now, number=0):
        lib.gn_terminal_choose(self._memory, adapter, take_over, number, now)

    def enter(self, code, now):
        return lib.gn_terminal_enter(self._memory, code.encode(), now)

    def stop(self):
        lib.gn_terminal_stop(self._memory)

    def receive(self, frame, now):
        lib.gn_terminal_receive(self._memory, frame, len(frame), now)

    def run(self, now):
        lib.gn_terminal_run(self._memory, now)

    def next(self):
        at = lib.gn_terminal_next(self._memory)
        return None if at == NEVER else at
