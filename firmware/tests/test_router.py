# SPDX-License-Identifier: GPL-3.0-only
"""Holds firmware/src/router to the simulator's Router: the same events at the
same times, and after each of them the same packets sent, the same random
numbers asked for, the same next deadline, and the same answers.

Both work in whole multiples of 100 ms here, which is what the C code rounds
ages to. test_router_in_simulator.py covers the times in between."""

import collections
import heapq
import itertools
import random
import unittest
from unittest import mock

from c_router import CRouter

from gridnet_sim import routing
from gridnet_sim.address import BROADCAST, Address
from gridnet_sim.packet import MessageType, Packet

ME = Address(1, 1, 1, 1)
TICK = 100
IN_MS = {
    name: round(getattr(routing, name) * 1000)
    for name in ("BEACON_INTERVAL", "NEIGHBOUR_STALE", "BOOT_BEACON_WINDOW", "SYNC_INTERVAL", "ROUTE_STALE",
                 "TRIGGER_DELAY_MIN", "TRIGGER_DELAY_MAX", "TRIGGER_MIN_INTERVAL", "QUERY_INTERVAL", "WANTED_LIFETIME",
                 "SWEEP_INTERVAL")
}
Medium = collections.namedtuple("Medium", "name hop_cost")


class Clock:
    """The simulator's event queue, in milliseconds. What is due at the same
    time runs in the order in which gn_router_run() does it."""

    KINDS = ("_answer_for_ourselves", "_beacon", "_flush", "_sync")

    def __init__(self):
        self.now, self.queue, self.router, self.count = 0, [], None, itertools.count()

    def schedule(self, delay, callback):
        rank = (-1, 0)  # the sweep
        if callback.__closure__:
            iface = next(c.cell_contents for c in callback.__closure__ if isinstance(c.cell_contents, routing.Interface))
            kind = next(k for k, name in enumerate(self.KINDS) if name in callback.__code__.co_names)
            rank = (self.router.interfaces.index(iface), kind)
        self.push(delay, rank, callback)

    def push(self, delay, rank, callback):
        heapq.heappush(self.queue, (self.now + round(delay), rank, next(self.count), callback))

    def pop(self):
        return heapq.heappop(self.queue)[3]

    def log(self, message):
        pass


class Pair:
    """Both routers, side by side."""

    def __init__(self, test, seed, media):
        self.test, self.rng, self.media = test, random.Random(seed), media
        self.friends, self.may_refuse = set(), True
        self.draws, self.sent, self.packets = [], [], 0
        self.clock = Clock()
        self.py = routing.Router(self.clock, ME, self, self._py_send, self.friends.__contains__, lambda: self.may_refuse,
                                 lambda addr: self.sent.append(("new route", addr)))
        self.clock.router = self.py
        self.c = CRouter(ME, lambda: self.clock.now, self._c_random, self._c_send, self.friends.__contains__,
                         lambda: self.may_refuse, lambda addr: self.c_sent.append(("new route", addr)))
        for medium in media:
            self.do(lambda r: r.attach(medium))

    def uniform(self, low, high):
        """The simulator draws first; the C code gets the same numbers."""
        limit = round(high - low)
        self.draws.append((limit, self.rng.randint(0, limit // TICK) * TICK))
        return low + self.draws[-1][1]

    def _c_random(self, limit):
        expected, value = self.draws.pop(0) if self.draws else (None, 0)
        self.mismatch = self.mismatch or (limit != expected and f"random({limit}) instead of {expected}")
        return value

    def _py_send(self, *what):
        self.py.on_transmit(what[0])
        self.sent.append(what)

    def _c_send(self, *what):
        self.c_sent.append(what)

    def do(self, action):
        self.sent, self.c_sent, self.mismatch = [], [], None
        action(self.py)
        action(self.c)
        self._compare()

    def _compare(self):
        self.packets += len(self.sent)
        self.test.assertIsNone(self.mismatch or None)
        self.test.assertEqual(self.draws, [])
        self.test.assertEqual(self.c_sent, self.sent)
        self.test.assertEqual(self.c.next_due(), self.clock.queue[0][0])

    def wait(self, duration):
        end = self.clock.now + duration
        while self.clock.queue[0][0] <= end:
            self.clock.now = due = self.clock.queue[0][0]
            self.sent, self.c_sent, self.mismatch = [], [], None
            while self.clock.queue[0][0] == due:
                self.clock.pop()()
            self.c.run()
            self._compare()
        self.clock.now = end

    def compare_answers(self, addrs):
        for medium in self.media:
            self.test.assertEqual(self.c.audible_digest(medium), self.py.audible_digest(medium))
        for addr in addrs:
            self.test.assertEqual(self.c.path_to(addr), self.py.path_to(addr))


class RouterCase(unittest.TestCase):
    def setUp(self):
        for name, value in (*IN_MS.items(), ("_EPSILON", 1)):
            patch = mock.patch.object(routing, name, value)
            patch.start()
            self.addCleanup(patch.stop)

    PLC, MESH, LINK = Medium("plc", 4), Medium("mesh", 1), Medium("link", 1)

    def packet(self, src, kind=MessageType.BEACON, payload=b"", relayed=False):
        return Packet(src=src, dst=BROADCAST, seq=1, type=kind, payload=payload, relayed=relayed)


class TestTogether(RouterCase):
    def scenario(self, seed, stations, places, steps, media, max_entries, pauses):
        """`stations` are heard, `places` only heard of."""
        pair, r = Pair(self, seed, media), random.Random(seed)
        everyone = stations + places
        pair.friends.update(r.sample(stations, len(stations) // 2))
        most, down = collections.Counter(), set()
        for step in range(steps):
            medium = r.choice([m for m in media if m not in down] or media)
            src = r.choice(stations)
            action = r.random()
            if r.random() < 0.02:
                switched = r.choice(media)
                up = switched in down
                (down.discard if up else down.add)(switched)
                pair.do(lambda x: x.switch(switched, up) if up or step % 2 else x.leave(switched))
            elif action < 0.35:
                pkt = self.packet(src, relayed=r.random() < 0.1)
                pair.do(lambda x: (x.on_overheard(pkt, medium), x.on_receive(pkt, medium)))
            elif action < 0.75:
                entries = [
                    (r.choice(everyone + [ME, src]), r.choice([0, 1, 4, 5, 8, 9, 20, 58, 59, 60, 62, 63, 64, 64, 64, 65, 255]))
                    for _ in range(r.randint(1, max_entries))
                ]
                payload = routing.pack_route_entries(entries) + bytes(r.choice([0, 0, 3]))
                pkt = self.packet(src, MessageType.ROUTE, payload)
                heard = r.random() < 0.95
                pair.do(lambda x: (x.on_overheard(pkt, medium), heard and x.on_receive(pkt, medium), x.on_route(pkt, medium)))
            elif action < 0.79:
                pkt = self.packet(src)
                pair.do(lambda x: x.on_overheard(pkt, medium))
            elif action < 0.83 and medium not in down:
                pair.do(lambda x: x.on_transmit(medium))
            elif action < 0.88:
                addr = r.choice(everyone)
                pair.do(lambda x: x.query(addr))
            elif action < 0.93:
                addr, pair.may_refuse = r.choice(everyone), r.random() < 0.8
                pair.do(lambda x: x.refuse(addr, medium))
            elif action < 0.98:
                addr = r.choice(everyone)
                path, since = pair.py.path_to(addr), pair.clock.now - r.choice([0, 100, 5000, 60000])
                if path is not None and since >= 0:
                    pair.do(lambda x: x.distrust(addr, path, since))
            else:
                pair.friends.symmetric_difference_update([r.choice(stations)])
            pair.compare_answers(r.sample(everyone, 3))
            pair.wait(r.choice([0, 100, 700, 3000, 3000, 20000, r.choice(pauses)]))
            most["routes"] = max(most["routes"], len(pair.py.table))
            most["known"] = max(most["known"], len(set(pair.py.table).union(*(
                {*i.neighbours, *i.advertised, *i.withdrawn, *i.wanted, *i.pending, *i.answers} for i in pair.py.interfaces))))
        pair.compare_answers(everyone)
        most["packets"] = pair.packets
        return most

    def test_few_addresses(self):
        """Every address meets every situation."""
        packets = 0
        for seed in range(60):
            media = [[self.PLC, self.MESH, self.LINK], [self.PLC, self.MESH], [self.PLC]][seed % 3]
            stations, places = ([Address(1, 1, b, i) for i in range(2, n)] for b, n in ((1, 7), (2, 8)))
            packets += self.scenario(seed, stations, places, 400, media, 6, [60000, 60000, 200000, 400000, 1100000, 2100000])["packets"]
        self.assertGreater(packets, 10000)

    def test_more_addresses_than_fit(self):
        rng = random.Random(5)
        most = collections.Counter()
        for seed in range(5):
            stations = [Address(*rng.randbytes(4)) for _ in range(150)]
            places = [Address(*rng.randbytes(4)) for _ in range(600)]
            most |= self.scenario(seed, stations, places, 500, [self.PLC, self.MESH], 33, [3000, 60000, 200000])
        self.assertEqual(most["known"], routing.MAX_DESTINATIONS)
        self.assertGreater(most["routes"], routing.MAX_STRANGE_ROUTES)


class TestLimits(RouterCase):
    def test_routes(self):
        pair = Pair(self, 1, [self.PLC, self.MESH])
        friend, stranger = Address(1, 1, 1, 2), Address(1, 1, 1, 3)
        pair.friends.add(friend)

        def tell(src, city, count):
            for start in range(0, count, 33):
                entries = [(Address(city, 0, 0, i), 1) for i in range(start, min(count, start + 33))]
                pkt = self.packet(src, MessageType.ROUTE, routing.pack_route_entries(entries))
                pair.do(lambda x: (x.on_receive(pkt, self.PLC), x.on_route(pkt, self.PLC)))
            pair.compare_answers([Address(city, 0, 0, i) for i in range(count)])

        tell(stranger, 8, 250)
        self.assertEqual(len(pair.py.table), routing.MAX_STRANGE_ROUTES)
        tell(friend, 9, 250)
        self.assertEqual(len(pair.py.table), routing.MAX_ROUTES)
        pair.wait(3000000)
        self.assertEqual(len(pair.py.table), 0)

    def test_strange_neighbours_leave_room_for_acquaintances(self):
        pair = Pair(self, 1, [self.PLC, self.MESH])
        for medium in pair.media:
            for i in range(100):
                pkt = self.packet(Address(7, medium.hop_cost, 0, i))
                pair.do(lambda x: x.on_receive(pkt, medium))
        self.assertEqual(sum(len(i.neighbours) for i in pair.py.interfaces), 2 * routing.MAX_STRANGE_NEIGHBOURS)
        friends = [Address(1, 1, 1, i) for i in range(2, 200)]
        pair.friends.update(friends)
        for friend in friends:
            pair.do(lambda x: x.on_receive(self.packet(friend), self.PLC))
        self.assertEqual(sum(pair.c.path_to(f) is not None for f in friends),
                         routing.MAX_DESTINATIONS - 2 * routing.MAX_STRANGE_NEIGHBOURS)
        pair.compare_answers(friends)

    def test_route_expires_after_not_at_its_lifetime(self):
        pair, via, dest = Pair(self, 1, [self.PLC]), Address(1, 1, 1, 2), Address(9, 9, 9, 9)
        route = self.packet(via, MessageType.ROUTE, routing.pack_route_entries([(dest, 1)]))
        pair.wait(50000)
        pair.do(lambda x: (x.on_receive(route, self.PLC), x.on_route(route, self.PLC)))
        for _ in range(3):  # up to the sweep at 2040 s, when the route is exactly 1990 s old
            pair.wait(663400)
            pair.do(lambda x: x.on_receive(self.packet(via), self.PLC))
        self.assertIsNotNone(pair.c.path_to(dest))
        pair.wait(60000)
        self.assertIsNone(pair.c.path_to(dest))
        pair.compare_answers([dest, via])

    def test_a_question_forgotten_is_the_oldest(self):
        pair = Pair(self, 1, [self.PLC])
        for i in range(routing.MAX_ASKED + 1):
            pair.do(lambda x: x.query(Address(9, 9, 9, i)))
            pair.wait(1000)
        before = pair.packets
        pair.do(lambda x: x.query(Address(9, 9, 9, 1)))
        self.assertEqual(pair.packets, before)
        pair.do(lambda x: x.query(Address(9, 9, 9, 0)))
        self.assertEqual(pair.packets, before + 1)


if __name__ == "__main__":
    unittest.main()
