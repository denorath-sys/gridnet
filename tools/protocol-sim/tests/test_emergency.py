# SPDX-License-Identifier: GPL-3.0-only
"""Calls for help in spite of a nuisance, a new Terminal, or a first day. See docs/threat-model.md D9."""
import hashlib
import random
import unittest

from gridnet_sim.address import BROADCAST, Address
from gridnet_sim.auth import MAX_PINS, MAX_PINS_FOR_PRESENCE, Store
from gridnet_sim.node import Node
from gridnet_sim.packet import MessageType, Packet
from gridnet_sim.simulator import Simulator

from test_outage import Building

HOUR = 3600
SHOW_AGAIN = 3 * HOUR


def _nobody(n):
    """A name that has just been made up."""
    store = Store(secret=hashlib.sha256(b"nobody %d" % n).digest())
    return Node(Simulator(), Address(7, 7, n >> 8, n & 255), None, None, None, store=store)


class TestPresence(unittest.TestCase):
    def setUp(self):
        self.b = Building(4, 1)
        self.b.plc.block(self.b.adapters[1].id, self.b.adapters[2].id)  # two phases, which only radio joins
        for i, j in ((0, 2), (0, 3), (1, 3)):
            self.b.plc.block(self.b.adapters[i].id, self.b.adapters[j].id)

    def show(self, hours):
        """Nobody writes to anybody. The Terminals say that they are there."""
        for _ in range(hours // 3):
            for t in self.b.terminals:
                t.broadcast(b"")
                self.b.run(60)
            self.b.run(SHOW_AGAIN - 60 * len(self.b.terminals))

    def seen(self, text):
        return [any(p.payload == text for p in t.inbox) for t in self.b.terminals]

    def nuisance(self, rate, n=1):
        """One radio between the phases, with a new name for every call."""
        who = _nobody(n)
        frame = who.auth.sign(Packet(src=who.address, dst=BROADCAST, seq=1, type=MessageType.BROADCAST,
                                     payload=who.auth.public_key + b"Cheap!")).encode()
        for a in self.b.adapters[1:3]:
            a._on_receive_raw(frame, self.b.wifi)
        self.b.sim.schedule(1 / rate, lambda: self.nuisance(rate, n + 1))

    def test_nobody_sees_it(self):
        self.show(3)
        self.assertEqual([t.inbox for t in self.b.terminals], [[], [], [], []])

    def test_all_know_each_other_after_three_days(self):
        self.show(69)
        self.assertFalse(self.b.adapters[3].auth.is_acquaintance(self.b.terminals[0].address))
        self.show(6)
        for node in self.b.adapters + self.b.terminals:
            for t in self.b.terminals:
                self.assertTrue(node is t or node.auth.is_acquaintance(t.address))

    def test_a_nuisance_does_not_silence_them(self):
        self.show(75)
        self.nuisance(2.0)
        self.b.run(900)
        for n in range(3):
            text = b"fire %d" % n
            self.b.terminals[0].broadcast(text)
            self.b.run(300)
            self.assertEqual(self.seen(text)[1:], [True, True, True])

    def test_leaves_room_for_those_who_have_something_to_say(self):
        a = self.b.adapters[0]
        self.assertGreater(MAX_PINS - MAX_PINS_FOR_PRESENCE, 32)
        for n in range(MAX_PINS):
            who = _nobody(n)
            a._on_receive_raw(who.auth.sign(Packet(
                src=who.address, dst=BROADCAST, seq=1, type=MessageType.BROADCAST, payload=who.auth.public_key,
            )).encode(), self.b.wifi)
            self.b.run(1)
        self.assertLessEqual(len(a.auth.store.pins), MAX_PINS_FOR_PRESENCE)
        who = _nobody(1000)
        a._on_receive_raw(who.auth.sign(Packet(
            src=who.address, dst=BROADCAST, seq=1, type=MessageType.BROADCAST, payload=who.auth.public_key + b"fire",
        )).encode(), self.b.wifi)
        self.assertIn(who.address, a.auth.store.pins)


class TestNewTerminal(unittest.TestCase):
    def test_others_hear_of_it_and_decide(self):
        b = Building(4, 1)
        b.run(600)
        for t in b.terminals:
            t.broadcast(b"")
            b.run(60)
        old, addr = b.terminals[0], b.terminals[0].address
        b.links[0].detach(old.id)
        b.wifi.detach(old.id)
        new = Node(b.sim, addr, None, b.wifi, b.links[0], rng=random.Random(77),
                   store=Store(secret=hashlib.sha256(b"new module").digest()))
        new.switch(b.wifi, False)
        b.adapters[0].auth.meet(addr, new.auth.public_key)  # they have been paired
        new.auth.meet(b.adapters[0].address, b.adapters[0].auth.public_key)
        new.broadcast(b"fire 1")
        b.run(60)
        for t in b.terminals[1:]:
            self.assertEqual(t.inbox, [])  # it could be anybody
            self.assertEqual(t.auth.conflicts[addr], new.auth.public_key)
        b.terminals[3].auth.meet(addr, new.auth.public_key)  # its user says so
        new.broadcast(b"fire 2")
        b.run(60)
        self.assertEqual([p.payload for p in b.terminals[3].inbox], [b"fire 2"])  # though no Adapter on the way agrees
        self.assertEqual(b.terminals[2].inbox, [])


class TestFromTheAir(unittest.TestCase):
    def test_a_radio_cannot_fill_the_powerline(self):
        """It names a neighbour's Adapter as the next hop to somebody on the wire, and costs itself nothing."""
        for secret in (None, b"evil" * 8):
            b = Building(6, 1)
            b.run(600)
            who = Node(b.sim, Address(9, 9, 9, 9), None, None, None, store=Store(secret=secret or bytes(32)))
            rng = random.Random(4)
            b.plc.airtime_by_type.clear()
            start = b.sim.now
            for k in range(1200):
                for v in range(5):
                    dst = b.adapters[(v + 2 + k % 3) % 6].address
                    pkt = Packet(src=who.address, dst=dst, seq=rng.getrandbits(32), type=MessageType.GAME_STATE,
                                 payload=rng.randbytes(150), next_hop=b.adapters[v].address)
                    if secret:
                        pkt = who.auth.sign(pkt)
                    b.adapters[v]._on_receive_raw(pkt.encode(), b.wifi)
                b.run(1)
            busy = sum(b.plc.airtime_by_type.values()) / (b.sim.now - start)
            self.assertLess(busy, 0.25)  # five bursts of 30 s, then 1 % each, and what belongs there
            # Our own Terminal is not among those it crowds out.
            b.terminals[0].send_message(b.terminals[5].address, b"hello")
            b.run(60)
            self.assertEqual([p.payload for p in b.terminals[5].inbox], [b"hello"])


if __name__ == "__main__":
    unittest.main()
