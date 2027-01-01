# SPDX-License-Identifier: GPL-3.0-only
"""firmware/src/inbox against the simulator's inbox, with reboots."""

import collections
import copy
import random
import types
import unittest

from c_auth import CAuth
from c_inbox import CInbox

from gridnet_sim.address import Address
from gridnet_sim.auth import ACQUAINTED_AFTER, Authenticator, Store, Trust
from gridnet_sim.node import Node
from gridnet_sim.packet import MessageType, Packet

ME = Address(1, 1, 1, 1)
PEOPLE = [Address(2, 2, 2, i) for i in range(14)]
FRIENDS = PEOPLE[:9]
KEPT = [MessageType.MSG, MessageType.APP_DATA, MessageType.BROADCAST]


class Both:
    def __init__(self, test):
        self.test, self.rng = test, random.Random()
        self.stores = [Store(secret=bytes(32), pins={a: a.to_bytes() * 8 for a in PEOPLE},
                             hours={a: ACQUAINTED_AFTER for a in FRIENDS}) for _ in range(2)]
        self.start()

    def start(self):
        py, c = self.stores
        self.shown = []
        self.auths = [Authenticator(ME, py), CAuth(ME, c)]
        self.py = types.SimpleNamespace(auth=self.auths[0], waiting=py.inbox, terminal=False, address=ME, _show=lambda pkt, trust: None,
                                        sim=types.SimpleNamespace(log=lambda text: None))
        self.c = CInbox(self.auths[1], lambda pkt, trust, number: self.shown.append((pkt, number)))

    def deliver(self, pkt, trust):
        taken = Node.keep(self.py, pkt, trust)
        self.test.assertEqual(self.c.deliver(pkt, trust), taken)
        number = next((i for i, k in self.py.waiting.kept.items() if k.packet == pkt), 0)
        self.test.assertEqual(self.shown, [(pkt, number)] if taken or pkt.type == MessageType.BROADCAST else [])
        self.shown.clear()
        return taken

    def tick(self):
        self.py.waiting.hours += 1
        for auth in self.auths:
            auth.tick()

    def compare(self):
        inbox = self.py.waiting
        self.test.assertEqual(self.c.all(), [
            (i, k.packet.src, k.packet.seq, k.packet.type, k.packet.payload, k.trust, k.known, inbox.hours - k.hour)
            for i, k in inbox.kept.items()])


class TestInbox(unittest.TestCase):
    def test_like_the_simulator(self):
        seen = collections.Counter()
        for seed in range(12):
            both = Both(self)
            rng = random.Random(seed)
            # Sometimes a few people write most of it, sometimes hardly anybody fetches.
            people = rng.sample(PEOPLE, rng.choice([1, 3, len(PEOPLE)]))
            fetching, last = rng.choice([0.02, 0.2, 0.5]), None
            for step in range(700):
                what = rng.random()
                if what < fetching and both.py.waiting.kept:
                    number = rng.choice([min(both.py.waiting.kept), rng.choice(list(both.py.waiting.kept)), 10**6])
                    self.assertEqual(both.c.remove(number), both.py.waiting.remove(number))
                elif what < fetching + 0.01:
                    both.start()
                    seen["reboot"] += 1
                elif what < fetching + 0.03:
                    both.tick()
                else:
                    pkt = Packet(src=rng.choice(people), dst=ME, seq=rng.randrange(1, 10**6),
                                 type=rng.choice(KEPT + [MessageType.GAME_STATE]), payload=rng.randbytes(rng.choice([0, 9, 200])))
                    if last and rng.random() < 0.1:
                        pkt = last  # the power failed before its number was stored
                    elif last and rng.random() < 0.05:
                        pkt = copy.copy(last)  # nearly the same
                        name, value = rng.choice([("seq", last.seq + 1), ("type", MessageType.APP_DATA),
                                                  ("payload", last.payload + b"!"), ("src", rng.choice(PEOPLE))])
                        pkt = types.SimpleNamespace(**{**vars(last), name: value})
                        pkt = Packet(**vars(pkt))
                    last = pkt
                    before = set(both.py.waiting.kept)
                    taken = both.deliver(pkt, rng.choice([Trust.PINNED, Trust.FIRST_CONTACT, Trust.UNKNOWN]))
                    seen[pkt.type, taken, bool(before - set(both.py.waiting.kept))] += 1
                if step % 20 == 0:
                    both.compare()
            both.compare()
        for case in ((MessageType.MSG, True, False), (MessageType.MSG, False, False), (MessageType.BROADCAST, True, True),
                     (MessageType.BROADCAST, False, False), (MessageType.GAME_STATE, True, False), "reboot"):
            self.assertGreater(seen[case], 20, case)
        self.assertEqual(seen[MessageType.MSG, True, True] + seen[MessageType.MSG, False, True], 0)

    def test_everything_full(self):
        both = Both(self)
        for people, broadcasts in ((PEOPLE[9:], 16), (FRIENDS, 32)):
            for kind in KEPT:
                for n in range(40):
                    for src in people:
                        both.deliver(Packet(src=src, dst=ME, seq=n + 1, type=kind, payload=bytes(200)), Trust.PINNED)
            both.compare()
            self.assertEqual(sum(m[3] == MessageType.BROADCAST for m in both.c.all()), broadcasts)
        both.compare()
        self.assertEqual(len(both.py.waiting.kept), 96 + 32)
        both.start()
        both.compare()

    def test_broadcasts_wear_out_the_flash_too(self):
        both = Both(self)
        for limits in ((300, 500), (240, 120)):
            for src, limit in zip((PEOPLE[-1], FRIENDS[0]), limits):
                taken = [both.deliver(Packet(src=src, dst=ME, seq=n + 1, type=MessageType.BROADCAST,
                                             payload=both.rng.randbytes(8)), Trust.PINNED) for n in range(limit + 5)]
                self.assertEqual(taken, [True] * limit + [False] * 5)
            both.tick()


if __name__ == "__main__":
    unittest.main()
