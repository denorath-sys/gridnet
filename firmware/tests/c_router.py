# SPDX-License-Identifier: GPL-3.0-only
"""firmware/src/router behind the interface of the simulator's Router."""

import ctypes
import pathlib
import sys

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "tools" / "protocol-sim"))

from gridnet_sim.address import Address  # noqa: E402
from gridnet_sim.packet import MessageType  # noqa: E402
from gridnet_sim.routing import Path  # noqa: E402
from test_against_simulator import CAddr, CPacket, c_addr, lib, to_c  # noqa: E402

ctx, iface_t, ms = ctypes.c_void_p, ctypes.c_int, ctypes.c_int64
SEND = ctypes.CFUNCTYPE(None, ctx, iface_t, ctypes.c_int, ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t)
RANDOM = ctypes.CFUNCTYPE(ctypes.c_uint32, ctx, ctypes.c_uint32)
IS_ACQUAINTANCE = ctypes.CFUNCTYPE(ctypes.c_bool, ctx, CAddr)
MAY_REFUSE = ctypes.CFUNCTYPE(ctypes.c_bool, ctx)
NEW_ROUTE = ctypes.CFUNCTYPE(None, ctx, CAddr)


class Callbacks(ctypes.Structure):
    _fields_ = [("ctx", ctx), ("send", SEND), ("random", RANDOM), ("is_acquaintance", IS_ACQUAINTANCE),
                ("may_refuse", MAY_REFUSE), ("new_route", NEW_ROUTE)]


class CPath(ctypes.Structure):
    _fields_ = [("cost", ctypes.c_uint8), ("next_hop", CAddr), ("iface", iface_t)]


router, packet, path = ctypes.c_void_p, ctypes.POINTER(CPacket), ctypes.POINTER(CPath)
for name, result, arguments in (
    ("init", None, [router, CAddr, ctypes.POINTER(Callbacks), ms]),
    ("attach", None, [router, iface_t, ctypes.c_uint8, ms]),
    ("switch", None, [router, iface_t, ctypes.c_bool, ms]),
    ("leave", None, [router, iface_t, ms]),
    ("run", None, [router, ms]),
    ("next", ms, [router]),
    ("path", ctypes.c_bool, [router, CAddr, ms, path]),
    ("digest", CAddr, [router, iface_t, ms]),
    ("transmitted", None, [router, iface_t, ms]),
    ("overheard", None, [router, packet, iface_t, ms]),
    ("received", None, [router, packet, iface_t, ms]),
    ("route", None, [router, packet, iface_t, ms]),
    ("query", None, [router, CAddr, ms]),
    ("refuse", None, [router, CAddr, iface_t, ms]),
    ("distrust", None, [router, CAddr, path, ms, ms]),
):
    function = getattr(lib, "gn_router_" + name)
    function.restype, function.argtypes = result, arguments


def address(c):
    return Address(*c.b)


class CRouter:
    """Takes milliseconds from `clock`; the owner calls run() when next_due()."""

    def __init__(self, own, clock, random, send, is_acquaintance=lambda addr: False, may_refuse=lambda: True,
                 on_new_route=lambda addr: None):
        self.media = []
        self.clock = clock
        self._memory = ctypes.create_string_buffer(65536)  # more than enough
        self._r = ctypes.addressof(self._memory)
        self._callbacks = Callbacks(  # kept, or they would be garbage collected
            None,
            SEND(lambda _, i, kind, data, n: send(self.media[i], MessageType(kind), bytes(data[:n]) if n else b"")),
            RANDOM(lambda _, limit: random(limit)),
            IS_ACQUAINTANCE(lambda _, addr: is_acquaintance(address(addr))),
            MAY_REFUSE(lambda _: may_refuse()),
            NEW_ROUTE(lambda _, addr: on_new_route(address(addr))),
        )
        lib.gn_router_init(self._r, c_addr(own), ctypes.byref(self._callbacks), clock())

    @classmethod
    def inside(cls, router, clock, media):
        """The one a struct gn_node contains."""
        self = cls.__new__(cls)
        self._r, self.clock, self.media = router, clock, media
        return self

    def _index(self, medium):
        return next(i for i, m in enumerate(self.media) if m is medium)

    def next_due(self):
        return lib.gn_router_next(self._r)

    def run(self):
        lib.gn_router_run(self._r, self.clock())

    def attach(self, medium):
        self.media.append(medium)
        lib.gn_router_attach(self._r, len(self.media) - 1, medium.hop_cost, self.clock())

    def switch(self, medium, up):
        lib.gn_router_switch(self._r, self._index(medium), up, self.clock())

    def leave(self, medium):
        lib.gn_router_leave(self._r, self._index(medium), self.clock())

    def path_to(self, addr):
        found = CPath()
        if not lib.gn_router_path(self._r, c_addr(addr), self.clock(), ctypes.byref(found)):
            return None
        return Path(found.cost, address(found.next_hop), self.media[found.iface])

    def audible_digest(self, medium):
        return address(lib.gn_router_digest(self._r, self._index(medium), self.clock()))

    def on_transmit(self, medium):
        lib.gn_router_transmitted(self._r, self._index(medium), self.clock())

    def on_overheard(self, pkt, medium):
        lib.gn_router_overheard(self._r, ctypes.byref(to_c(pkt)), self._index(medium), self.clock())

    def on_receive(self, pkt, medium):
        lib.gn_router_received(self._r, ctypes.byref(to_c(pkt)), self._index(medium), self.clock())

    def on_route(self, pkt, medium):
        lib.gn_router_route(self._r, ctypes.byref(to_c(pkt)), self._index(medium), self.clock())

    def query(self, addr):
        lib.gn_router_query(self._r, c_addr(addr), self.clock())

    def refuse(self, addr, medium):
        lib.gn_router_refuse(self._r, c_addr(addr), self._index(medium), self.clock())

    def distrust(self, addr, path, since):
        c = CPath(path.cost, c_addr(path.next_hop), self._index(path.medium))
        lib.gn_router_distrust(self._r, c_addr(addr), ctypes.byref(c), since, self.clock())
