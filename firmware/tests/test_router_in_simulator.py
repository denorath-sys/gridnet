# SPDX-License-Identifier: GPL-3.0-only
"""The simulator's own tests of routing, forwarding and flooding, with
firmware/src/router in every node instead of the Python router: whole networks,
on a lossy and shared medium, whose nodes all run the C code."""

import unittest
from unittest import mock

from c_router import HERE, CRouter

from gridnet_sim import node
from gridnet_sim.packet import MessageType

SUITES = ("test_routing", "test_forwarding", "test_flooding", "test_store_and_forward")


class Drop:
    """The C router with the constructor, clock and test hooks of the original."""

    def __init__(self, sim, address, rng, send, is_acquaintance, may_refuse, on_new_route):
        self.sim, self._rng, self._send, self._wakes = sim, rng, send, None
        self._c = CRouter(address, lambda: round(sim.now * 1000), lambda limit: rng.randint(0, limit), send,
                          is_acquaintance, may_refuse, on_new_route)
        self._wake_later()

    def _wake_later(self):
        due = self._c.next_due() / 1000
        if self._wakes is None or due < self._wakes:
            self._wakes = due
            self.sim.schedule_at(max(due, self.sim.now), lambda: self._wake(due))

    def _wake(self, due):
        if self._wakes == due:  # otherwise something earlier came up, and rescheduled
            self._wakes = None
            self._c.run()
            self._wake_later()

    def __getattr__(self, name):
        method = getattr(self._c, name)

        def call(*args):
            result = method(*args)
            self._wake_later()
            return result

        return call

    def distrust(self, addr, path, since):
        self._c.distrust(addr, path, round(since * 1000))
        self._wake_later()

    def random_delay(self, window):
        return self._rng.uniform(0, window)

    def hears(self, addr, medium):
        path = self._c.path_to(addr)
        return path is not None and path.next_hop == addr and path.medium is medium

    @property
    def interfaces(self):
        return self._c.media

    def _interface(self, medium):
        return medium

    def _announce(self, medium):
        self._send(medium, MessageType.BEACON, b"")


def load_tests(loader, tests, pattern):
    simulator_tests = HERE.parents[1] / "tools" / "protocol-sim" / "tests"
    found = unittest.TestLoader().discover(str(simulator_tests), pattern="test_*.py")

    def flatten(suite):
        for t in suite:
            yield from flatten(t) if isinstance(t, unittest.TestSuite) else (t,)

    chosen = [t for t in flatten(found) if type(t).__module__.split(".")[-1] in SUITES]
    assert len(chosen) > 40, "the simulator's tests were not found"
    return unittest.TestSuite(chosen)


mock.patch.object(node, "Router", Drop).start()
