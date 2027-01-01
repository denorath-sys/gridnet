# SPDX-License-Identifier: GPL-3.0-only
"""The simulator's own tests, on whole networks with a lossy and shared medium,
whose nodes all run firmware/src/node and firmware/src/auth."""

import hashlib
import random
import types
import unittest
from unittest import mock

from c_auth import CAuth
from c_inbox import CInbox
from c_node import CNode
from c_router import HERE

from gridnet_sim import auth, node
from gridnet_sim.auth import Store

SUITES = ("test_auth", "test_quota", "test_routing", "test_forwarding", "test_flooding", "test_store_and_forward",
          "test_inbox", "test_outage")
INSIDE = {  # these look at the Python tables, or change how the Python node works
    "test_strangers_cannot_fill_memory", "test_bounded", "test_a_stranger_changing_its_story_cannot_fill_memory",
    "test_only_so_many_questions_are_remembered", "test_a_stranger_cannot_fill_the_routing_table",
    "test_many_people_far_away_can_each_get_a_key",
    "test_a_broadcast_is_shown_even_if_it_cannot_be_kept",
}


class RouterView:
    """What the tests ask a node's router."""

    def __init__(self, owner):
        self._owner, self._c = owner, owner.c.router
        self.path_to, self.audible_digest = self._c.path_to, self._c.audible_digest

    def hears(self, addr, medium):
        path = self.path_to(addr)
        return path is not None and path.next_hop == addr and path.medium is medium

    @property
    def interfaces(self):
        return [m for m in self._owner.c.media if m is not None]

    def _interface(self, medium):
        return medium

    def _announce(self, medium):
        self._owner._send_routing(medium, node.MessageType.BEACON, b"")

    def distrust(self, addr, path, since):
        self._c.distrust(addr, path, round(since * 1000))
        self._owner._wake_later()

    def __getattr__(self, name):
        def call(*args):
            getattr(self._c, name)(*args)
            self._owner._wake_later()

        return call


class Drop:
    """The C node with the constructor, clock and test hooks of the original."""

    def __init__(self, sim, address, plc_medium=None, wifi_medium=None, link_medium=None, battery_pct=100, rng=None,
                 store=None, station=None):
        self.sim, self.address, self.id = sim, address, station or str(address)
        self.store = store or Store(secret=hashlib.sha256(f"gridnet-sim {self.id}".encode()).digest())
        self.inbox, self.trust, self.terminal = [], {}, True
        draws = random.Random(int.from_bytes(address.to_bytes(), "big"))
        self._wakes = None
        self.c = CNode(address, self.store, lambda: round(sim.now * 1000),
                       lambda limit: draws.randint(0, limit),
                       lambda medium, frame, wanted: medium.transmit(sim, self.id, frame, still_wanted=wanted),
                       lambda medium, size: medium.airtime(bytes(size)) * 1e6, self._show, CAuth)
        self.auth, self.router = self.c.auth, RouterView(self)
        self.waiting, self._relayed = CInbox(self.auth, self._arrived), {}
        self.plc_medium, self.wifi_medium, self.link_medium = plc_medium, wifi_medium, link_medium
        for iface, medium in enumerate((plc_medium, wifi_medium, link_medium)):
            if medium is not None:
                self._attach(medium, iface)
        self.c.resume()
        self._wake_later()
        self._every(node.ACQUAINTANCE_TICK, self.auth.tick)

    def _every(self, interval, action):
        def run():
            action()
            self.sim.schedule(interval, run)

        self.sim.schedule(interval, run)

    def _show(self, pkt, trust):
        return self.keep(pkt, trust)

    def keep(self, pkt, trust):
        taken = self.waiting.deliver(pkt, trust)
        if self.terminal:
            self.fetch()
        return taken

    def _arrived(self, pkt, trust, number):
        self._relayed[pkt.src, pkt.seq] = pkt.relayed  # a test asks; the inbox does not keep it
        if self.terminal and not number:
            self._have(pkt, trust)

    def _have(self, pkt, trust):
        self.inbox.append(pkt)
        self.trust[pkt.key()] = trust

    def fetch(self):
        while (msg := self.waiting.next()) is not None:
            number, src, seq, kind, text, trust, _, _ = msg
            dst = node.BROADCAST if kind == node.MessageType.BROADCAST else self.address
            pkt = node.Packet(src=src, dst=dst, seq=seq, type=kind, payload=text)
            self._have(pkt.as_relayed() if self._relayed.get((src, seq)) else pkt, trust)
            assert self.waiting.remove(number)

    def _wake_later(self):
        due = self.c.next_due() / 1000
        if self._wakes is None or due < self._wakes:
            self._wakes = due
            self.sim.schedule_at(max(due, self.sim.now), lambda: self._wake(due))

    def _wake(self, due):
        if self._wakes == due:  # otherwise something earlier came up, and rescheduled
            self._wakes = None
            self.c.run()
            self._wake_later()

    def _then_wake(self, result):
        self._wake_later()
        return result

    def _attach(self, medium, iface):
        medium.attach(self.id, lambda frame: self._on_receive_raw(frame, medium))
        self._then_wake(self.c.attach(medium, iface))

    def switch(self, medium, up):
        self._down = getattr(self, "_down", set())
        (self._down.discard if up else self._down.add)(medium.name)
        self._then_wake(self.c.switch(medium, up))

    def leave(self, medium):
        self._down = getattr(self, "_down", set())
        self._then_wake(self.c.leave(medium))
        self._down.add(medium.name)

    def attach_wifi(self, medium):
        self.wifi_medium = medium
        self._attach(medium, 1)

    def _on_receive_raw(self, frame, medium):
        if medium.name in getattr(self, "_down", ()):
            return
        self._then_wake(self.c.receive(frame, medium))

    def send_message(self, dst, payload, msg_type=node.MessageType.MSG, signed=False):
        pkt = self._then_wake(self.c.send(dst, payload, msg_type, signed))
        if isinstance(pkt, int):
            raise ValueError(f"error {pkt}")
        return pkt

    def broadcast(self, payload):
        if self._then_wake(self.c.broadcast(payload)):
            raise ValueError("payload too long")

    def _send_routing(self, medium, msg_type, payload):
        self._then_wake(self.c.send_routing(medium, msg_type, payload))

    @property
    def outbox(self):
        return [types.SimpleNamespace(packet=self.store.outbox[seq].packet, attempts=self.c.loads[seq])
                for seq in self.c.outbox()]

    @property
    def _seq(self):
        return self.c.seq()

    @_seq.setter
    def _seq(self, value):
        self.c.skip_to(value)

    @property
    def _recent(self):
        return types.SimpleNamespace(clear=self.c.forget_recent)


def load_tests(loader, tests, pattern):
    simulator_tests = HERE.parents[1] / "tools" / "protocol-sim" / "tests"
    found = unittest.TestLoader().discover(str(simulator_tests), pattern="test_*.py")

    def flatten(suite):
        for t in suite:
            yield from flatten(t) if isinstance(t, unittest.TestSuite) else (t,)

    everything = [t for t in flatten(found) if type(t).__module__.split(".")[-1] in SUITES]
    skipped = {t._testMethodName for t in everything} & INSIDE
    assert skipped == INSIDE and len(everything) > 90, "the simulator's tests are not the ones expected"
    return unittest.TestSuite(t for t in everything if t._testMethodName not in INSIDE)


mock.patch.object(node, "Node", Drop).start()
mock.patch.object(auth, "Authenticator", CAuth).start()
