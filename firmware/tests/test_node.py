# SPDX-License-Identifier: GPL-3.0-only
"""Holds firmware/src/node to the simulator's Node: the same packets arriving at
the same times, and after each of them the same packets sent, byte for byte, the
same messages shown, and the same ones still waiting.

Their cryptography is the same Python code, but each has keys, counters and
storage of its own.

Both work in whole multiples of 100 ms here, which is what the C code rounds the
ages of routes to. test_node_in_simulator.py covers the times in between."""

import collections
import copy
import itertools
import random
import unittest
from unittest import mock

from c_node import CNode
from test_router import IN_MS, TICK, Clock

from gridnet_sim import auth, node, quota, routing
from gridnet_sim.address import BROADCAST, Address
from gridnet_sim.auth import Authenticator, Store
from gridnet_sim.node import Node
from gridnet_sim.packet import SEALED_TYPES, MessageType, Packet
from gridnet_sim.quota import Allowance

ME = Address(1, 1, 1, 1)
NODE_IN_MS = {
    node: ("DEDUP_WINDOW", "OUTBOX_RETRY_INTERVAL", "OUTBOX_RETRY_MAX", "OUTBOX_WAKE_WINDOW", "OUTBOX_EXPIRY",
           "FLOOD_RELAY_WINDOW", "BROADCAST_WINDOW", "IDENT_REQ_DELAY", "IDENT_REQ_RETRY", "IDENT_MIN_INTERVAL",
           "COMPARE_INTERVAL", "HOLD_TIME", "SAVE_INTERVAL", "SAVE_FIRST", "AGE_LOST",
           "ACQUAINTANCE_TICK"),
}
IN_AIRTIME = ("RELAY_KNOWN", "RELAY_STRANGERS", "RELAY_UNSIGNED", "RELAY_FROM_AIR", "BROADCAST_KNOWN", "BROADCAST_STRANGERS")
IN_PACKETS = ("IDENT_ANSWERS", "IDENT_ANSWERS_REMOTE", "IDENT_REQUESTS", "REFUSALS")


class Channel:
    """Takes everything and delivers nothing."""

    def __init__(self, name, hop_cost, per_byte):
        self.name, self.hop_cost, self.per_byte = name, hop_cost, per_byte
        self.sent = None

    def attach(self, station, on_receive):
        pass

    def airtime(self, frame):  # milliseconds
        return len(frame) * self.per_byte

    def transmit(self, sim, station, frame, still_wanted=lambda: True):
        self.sent.append((self.name, frame, still_wanted))


class NodeClock(Clock):
    def __init__(self):
        super().__init__()
        self.node, self.places = None, {}

    ORDER = ("_on_new_key", "_attempt_delivery", "_ask", "_repeat")

    def schedule(self, delay, callback):
        names = getattr(callback, "__code__", None)
        kind = next((k for k in self.ORDER if names and k in names.co_names), None)
        if kind is None and getattr(callback, "__self__", None) is not self.node:
            super().schedule(delay, callback)  # the router's
            return
        rank = (100 + self.ORDER.index(kind), 0) if kind else (-2, 0)
        if kind == "_ask":
            asked = next(c.cell_contents for c in callback.__closure__ if isinstance(c.cell_contents, node.Question))
            rank = (rank[0], self.place(asked, self.node._questions))
        if kind == "_repeat":
            relay = next(c.cell_contents for c in callback.__closure__ if isinstance(c.cell_contents, node.Relay))
            iface = [m is callback.__defaults__[0] for m in self.node._media()].index(True)
            rank = (rank[0], (self.place(relay, self.node._relays), iface))
        if kind == "_attempt_delivery":
            entry = next(c.cell_contents for c in callback.__closure__ if isinstance(c.cell_contents, node.OutboxEntry))
            rank = (rank[0], entry.packet.seq)
        if kind == "_on_new_key":
            rank = (-9, 0)
        self.push(delay, rank, callback)

    def place(self, item, items):
        """Where the C code has this question or relay: it takes the first
        place that is free, and goes through them in that order."""
        taken = self.places.setdefault(type(item), {})
        for place in [p for p, other in taken.items() if not any(other is i for i in items)]:
            del taken[place]
        for place, other in taken.items():
            if other is item:
                return place
        place = next(p for p in itertools.count() if p not in taken)
        taken[place] = item
        return place


class Pair:
    """Both nodes, side by side."""

    def __init__(self, test, seed, channels):
        self.test, self.rng = test, random.Random(seed)
        self.sent, self.c_sent, self.draws, self.claims = [], [], [], []
        self.shown, self.packets = [], 0
        self.channels = channels
        for channel in channels:
            channel.sent = self.sent
        self.clock = NodeClock()
        secret = bytes([7]) * 32
        with mock.patch.object(node, "Router", self._router):
            self.py = self.clock.node = Node.__new__(Node)
            self.py.__init__(self.clock, ME, store=Store(secret=secret))
        self.c = CNode(ME, Store(secret=secret), lambda: self.clock.now, self._c_random,
                       lambda medium, frame, wanted: self.c_sent.append((medium.name, frame, wanted)),
                       lambda medium, size: 1000 * (size * medium.per_byte), lambda pkt, trust: self.shown.append((pkt, trust)) or True)
        hourly = self.py.auth.tick
        self.py.auth.tick = lambda: (hourly(), self.c.auth.tick())
        for iface, (name, channel) in enumerate(zip(("plc_medium", "wifi_medium", "link_medium"), channels)):
            setattr(self.py, name, channel)
            self.do(lambda: self.py._attach(channel), lambda: self.c.attach(channel, iface))

    def _router(self, sim, address, rng, *args, **kwargs):
        self.clock.router = routing.Router(sim, address, self, *args, **kwargs)
        return self.clock.router

    def uniform(self, low, high):
        limit = round(high - low)
        self.draws.append((limit, self.rng.randint(min(1, limit // TICK), limit // TICK) * TICK))
        return low + self.draws[-1][1]

    def _c_random(self, limit):
        self.test.assertTrue(self.draws, f"random({limit}) not asked for by the simulator")
        expected, value = self.draws.pop(0)
        self.test.assertEqual(limit, expected)
        return value

    def do(self, py, c):
        self.sent.clear()
        self.c_sent.clear()
        py()
        while self.clock.queue and self.clock.queue[0][0] == self.clock.now:
            self.clock.pop()()
        c()
        self.packets += len(self.sent)
        self.test.assertEqual(self.draws, [])
        self.test.assertEqual([s[:2] for s in self.c_sent], [s[:2] for s in self.sent])
        self.test.assertEqual(self.c.outbox(), [e.packet.seq for e in self.py.outbox])
        self.test.assertEqual(self.shown, [(p, self.py.trust[p.key()]) for p in self.py.inbox[-len(self.shown):]]
                              if self.shown else [])
        self.test.assertEqual(len(self.shown), len(self.py.inbox))
        self.shown.clear()
        self.py.inbox.clear()
        # A packet can wait for the channel, and be asked about until then.
        self.claims += [(self.clock.now, a[2], b[2]) for a, b in zip(self.sent, self.c_sent)]
        self.claims = [claim for claim in self.claims if self.clock.now - claim[0] < 20000]
        for _, wanted, c_wanted in self.claims:
            self.test.assertEqual(c_wanted(), wanted())

    def wait(self, duration):
        end = self.clock.now + duration
        while self.clock.queue[0][0] <= end:
            self.clock.now = self.clock.queue[0][0]
            self.test.assertGreaterEqual(self.c.next_due(), self.clock.now)
            self.do(lambda: None, self.c.run)
        self.clock.now = end

    def receive(self, pkt, channel):
        frame = pkt.encode()
        self.do(lambda: self.py._on_receive_raw(frame, channel), lambda: self.c.receive(frame, channel))

    def send(self, dst, text, msg_type=MessageType.MSG, signed=False):
        got = []

        def ours():
            try:
                got.append(self.py.send_message(dst, text, msg_type, signed))
            except ValueError:
                got.append(None)

        self.do(ours, lambda: got.append(self.c.send(dst, text, msg_type, signed)))
        if got[0] is None:
            self.test.assertIsInstance(got[1], int)
        else:
            self.test.assertEqual(got[1], got[0])
        return got[0]


class Station:
    """Somebody else, who can do anything a node can, and knows everybody."""

    def __init__(self, address, secret):
        self.address, self.seq = address, 1
        self.auth = Authenticator(address, Store(secret=secret))

    def packet(self, dst, msg_type, payload=b"", signed=False, **fields):
        self.seq += 1
        pkt = Packet(src=self.address, dst=dst, seq=self.seq, type=msg_type, payload=payload, **fields)
        if msg_type in SEALED_TYPES or (msg_type == MessageType.ACK and fields.get("sealed")):
            return self.auth.seal(pkt, signed) or pkt
        return self.auth.sign(pkt) if signed else pkt

    def ack(self, msg, signed):
        self.seq += 1
        ack = Packet(src=self.address, dst=ME, seq=self.seq, type=MessageType.ACK, payload=msg.seq.to_bytes(4, "big"))
        return self.auth.seal(ack, signed) if msg.type in SEALED_TYPES else ack


class NodeCase(unittest.TestCase):
    def setUp(self):
        patches = [(routing, name, value) for name, value in IN_MS.items()] + [(routing, "_EPSILON", 1)]
        for module, names in NODE_IN_MS.items():
            patches += [(module, name, round(getattr(module, name) * 1000)) for name in names]
        for name in IN_AIRTIME:
            a = getattr(quota, name)
            patches.append((quota, name, Allowance(a.burst * 1000, a.rate)))
        for name in IN_PACKETS:
            a = getattr(quota, name)
            patches.append((quota, name, Allowance(a.burst, a.rate / 1000)))
        for module, name, value in patches:
            patch = mock.patch.object(module, name, value)
            patch.start()
            self.addCleanup(patch.stop)
        self.channels = [Channel("plc", 4, 3), Channel("mesh", 1, 1), Channel("link", 1, 1)]


class TestTogether(NodeCase):
    def scenario(self, seed, steps, channels, count, pauses, friends=0, busy=0.0):
        r = random.Random(seed)
        pair = Pair(self, seed, channels)
        stations = [Station(Address(1, 1, 1, i), bytes([i]) * 32) for i in range(2, 2 + count)]
        impostors = [Station(s.address, bytes([99]) * 32) for s in stations[:2]]
        for s in stations + impostors:
            s.auth.store.pins[ME] = pair.py.auth.public_key
        for store in (pair.py.store, pair.c.store):
            for s in stations[:friends]:
                store.pins[s.address], store.hours[s.address] = s.auth.public_key, auth.ACQUAINTED_AFTER
        heard, waiting = collections.deque(maxlen=6), collections.deque(maxlen=8)
        history, tally = [], collections.Counter()
        for step in range(steps):
            channel, s = r.choice(channels), r.choice(stations if r.random() < 0.93 else impostors)
            other = r.choice(stations).address
            hop = dict(relayed=r.random() < 0.3, next_hop=r.choice([BROADCAST, ME, ME, other]))
            # Busy is a neighbour in the middle of other people's traffic.
            action = r.choice([0.25, 0.45, 0.55, 0.55, 0.65]) if r.random() < busy else r.random()
            pkt = None
            if r.random() < 0.02:
                s.seq += 1000  # what it sent before is old now
            if action < 0.12:
                pkt = s.packet(BROADCAST, r.choice([MessageType.BEACON, MessageType.IDENT]), signed=True)
                if pkt.type == MessageType.IDENT:
                    pkt = s.auth.sign(Packet(src=s.address, dst=BROADCAST, seq=s.seq, type=pkt.type, payload=s.auth.public_key))
            elif action < 0.22:
                entries = [(r.choice(stations).address if r.random() < 0.7 else ME, r.choice([1, 4, 8, 60, 64]))
                           for _ in range(r.randint(1, 5))]
                pkt = s.packet(BROADCAST, MessageType.ROUTE, routing.pack_route_entries(entries), signed=True)
            elif action < 0.30:
                next_hop = r.choice([BROADCAST, pair.py.router.audible_digest(channel)])
                pkt = s.packet(BROADCAST, MessageType.BROADCAST, s.auth.public_key + r.randbytes(r.choice([0, r.randint(0, 134)])), signed=True)
                pkt = Packet(**{**pkt.__dict__, "next_hop": next_hop})
            elif action < 0.40:
                pkt = s.packet(ME, r.choice([MessageType.MSG, MessageType.APP_DATA]), r.randbytes(r.randint(0, 150)),
                               r.random() < 0.4, **hop)
            elif action < 0.48:
                pkt = s.packet(r.choice([ME, other, heard[-1].src if heard else other]), r.choice([MessageType.IDENT_REQ, MessageType.GAME_STATE]), **hop)
            elif action < 0.60:  # between two others
                signed = r.random() < 0.5
                pkt = s.packet(other, r.choice([MessageType.GAME_ACTION, MessageType.ACK]), r.randbytes(r.choice([4, 150])), signed, **hop)
            elif action < 0.70 and heard:  # a retry, a copy, or the same on the other channel
                pkt = r.choice(history if r.random() < 0.2 else heard)
                if r.random() < 0.3:  # junk under the same number, just before
                    pair.receive(Packet(**{**pkt.__dict__, "payload": r.randbytes(len(pkt.payload))}), channel)
                if r.random() < 0.7:
                    pkt = pkt.as_relayed(r.choice([BROADCAST, ME, pair.py.router.audible_digest(channel)]))
            elif action < 0.80 and waiting:
                msg = r.choice(waiting)
                theirs = [x for x in stations if x.address == msg.dst]
                if theirs:
                    pkt = theirs[0].ack(msg, r.random() < 0.3)
                    pkt = Packet(**{**pkt.__dict__, **hop})
            elif action < 0.92:
                kind = r.choice([MessageType.MSG, MessageType.MSG, MessageType.APP_DATA, MessageType.GAME_STATE])
                msg = pair.send(other, r.randbytes(r.choice([0, 5, 150, 151, 214, 215])), kind, r.random() < 0.3)
                if msg is not None:
                    waiting.append(msg)
            elif action > 0.985:
                up = channel.name in pair.py._down
                if up or r.random() < 0.5:
                    pair.do(lambda: pair.py.switch(channel, up), lambda: pair.c.switch(channel, up))
                else:
                    pair.do(lambda: pair.py.leave(channel), lambda: pair.c.leave(channel))
                tally["switched"] += 1
            elif action < 0.94:
                text = r.randbytes(20)
                pair.do(lambda: pair.py.broadcast(text), lambda: pair.c.broadcast(text))
            if pkt is not None:
                heard.append(pkt)
                history.append(pkt)
                pair.receive(pkt, channel)
            tally["accounts"] = max(tally["accounts"], sum(map(quota.Quotas._is_acquaintances, pair.py.quotas._full_at)))
            tally["waiting"] = max(tally["waiting"], len(pair.py.outbox))
            tally["held"] = max(tally["held"], len(pair.py._held))
            tally["relays"] = max(tally["relays"], len(pair.py._relays))
            tally["questions"] = max(tally["questions"], len(pair.py._questions))
            pair.wait(r.choice(pauses))
        for store in (pair.py.store, pair.c.store):
            self.assertGreaterEqual(store.seq_reserved, pair.c.seq())
        self.assertEqual(pair.c.store.seq_reserved, pair.py.store.seq_reserved)
        self.assertEqual(pair.c.auth.conflicts.keys(), pair.py.auth.conflicts.keys())
        tally["packets"] = pair.packets
        tally["friends"] = sum(map(pair.py.auth.is_acquaintance, pair.py.store.pins))
        return tally

    USUAL = [100, 300, 1000, 1700, 4000, 13000]

    def test_few_stations(self):
        total = collections.Counter()
        for seed in range(24):
            channels = self.channels if seed % 3 else self.channels[:1]
            pauses = self.USUAL * 4 + [30000, 60000, 400000, 1100000]
            total += self.scenario(seed, 300, channels, 5, pauses, friends=seed % 4)
        self.assertGreater(total["packets"], 5000)

    def test_for_weeks(self):
        """Long enough for messages to expire, and for acquaintances."""
        most = collections.Counter()
        for seed in (101, 108):
            most |= self.scenario(seed, 400, self.channels, 5, self.USUAL + [600000] + 3 * [4000000] + [40000000])
        self.assertGreaterEqual(most["friends"], 1)

    def test_out_of_airtime(self):
        """Slow channels, on which other people's allowances are soon used up."""
        slow = [Channel("plc", 4, 30), Channel("mesh", 1, 20), Channel("link", 1, 20)]
        most = collections.Counter()
        for seed in range(300, 312):
            most |= self.scenario(seed, 500, slow, 40, [100, 100, 100, 400, 3000], friends=seed % 3 * 18, busy=0.9)
        self.assertEqual(most["relays"], node.MAX_RELAYS)

    def test_more_than_fits(self):
        most = collections.Counter()
        for seed in range(200, 206):
            most |= self.scenario(seed, 600, self.channels, 60, self.USUAL + [200], friends=45 if seed % 2 else 0)
            most |= self.scenario(seed, 300, self.channels, 60, [100])
        for table, size in (("waiting", node.MAX_OUTBOX), ("held", node.MAX_HELD), ("relays", node.MAX_RELAYS),
                            ("questions", node.MAX_QUESTIONS), ("accounts", quota.MAX_ACCOUNTS)):
            self.assertEqual(most[table], size, (table, most))


class TestReboot(NodeCase):
    def test_messages_survive(self):
        pair = Pair(self, 1, self.channels)
        for unit in (5, 6, 5):
            pair.send(Address(1, 1, 1, unit), b"hello")
        pair.wait(5 * 24 * 3600 * 1000)
        clock = pair.clock
        store = copy.deepcopy(pair.c.store)
        self.assertEqual([round(m.age / 3600) for m in store.outbox.values()], [119] * 3)  # as of the last hour
        sent = []
        again = CNode(ME, store, lambda: clock.now, lambda limit: limit // 2,
                      lambda medium, frame, wanted: sent.append(Packet.decode(frame)),
                      lambda *a: 1000, lambda *a: None)
        again.attach(self.channels[0], 0)
        again.resume()
        self.assertEqual(again.outbox(), pair.c.outbox())
        settled = again.settled
        for minutes, left in ((48 * 60, 3), (45, 0)):  # half an hour is added for what nobody has counted
            end = clock.now + minutes * 60 * 1000
            while again.next_due() <= end:
                clock.now = again.next_due()
                again.run()
            clock.now = end
            self.assertEqual(len(again.outbox()), left)
        self.assertEqual(sorted(settled), [(seq, False) for seq in pair.c.outbox()])
        # Its neighbours know its key: no need to introduce itself again.
        self.assertIn(MessageType.BEACON, [p.type for p in sent])
        self.assertNotIn(MessageType.IDENT, [p.type for p in sent])
        self.assertFalse({p.seq for p in sent if p.seq < pair.c.seq()} - set(pair.c.outbox()))


if __name__ == "__main__":
    unittest.main()
