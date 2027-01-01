# SPDX-License-Identifier: GPL-3.0-only
import itertools
import random
import unittest

from gridnet_sim import ed25519
from gridnet_sim.address import BROADCAST, Address
from gridnet_sim.medium import MESH_HOP_COST, PLC_HOP_COST, Medium
from gridnet_sim.node import Node
from gridnet_sim.packet import MAX_PAYLOAD, MessageType, Packet
from gridnet_sim.routing import (
    BEACON_INTERVAL,
    COST_INFINITY,
    MAX_ROUTE_ENTRIES,
    NEIGHBOUR_STALE,
    QUERY_INTERVAL,
    SWEEP_INTERVAL,
    SYNC_INTERVAL,
    TRIGGER_DELAY_MAX,
    TRIGGER_MIN_INTERVAL,
    pack_route_entries,
    unpack_route_entries,
)
from gridnet_sim.simulator import Simulator

SETTLED = 60.0  # boot beacons (30s) plus a triggered update or two


def _sim():
    sim = Simulator()
    sim.log_events = False
    return sim


def _plc(name="plc", seed=1, bitrate=2400):
    return Medium(name, bitrate_bps=bitrate, rng=random.Random(seed))


def _mesh(seed=9):
    return Medium("mesh", bitrate_bps=250_000, rng=random.Random(seed), hop_cost=MESH_HOP_COST)


def _addr(unit, building=1):
    return Address(1, 1, building, unit)


def _segment(sim, medium, count, building=1):
    return [Node(sim, _addr(i + 1, building), plc_medium=medium) for i in range(count)]


def _record(medium):
    """Collect every packet handed to `medium`, as (time, sender id, packet).
    Once each: CSMA backoff hands the same frame in again until it gets out."""
    sent, seen = [], set()
    original = medium.transmit

    def wrapped(sim, node_id, frame, *args, **kwargs):
        pkt = Packet.decode(frame)
        if (node_id, pkt.key()) not in seen:
            seen.add((node_id, pkt.key()))
            sent.append((sim.now, node_id, pkt))
        original(sim, node_id, frame, *args, **kwargs)

    medium.transmit = wrapped
    return sent


def _hear(node, medium, src, msg_type, payload=b"", seq=1, dst=BROADCAST, relayed=False):
    """Hand `node` a signed packet from a station that exists only here, whose
    key it already knows."""
    secret = bytes(28) + src.to_bytes()
    node.store.pins[src] = ed25519.public_key(secret)
    pkt = Packet(src=src, dst=dst, seq=seq, type=msg_type, payload=payload, relayed=relayed)
    node._on_receive_raw(pkt.with_signature(ed25519.sign(secret, pkt.signed_content())).encode(), medium)


def _hear_route(node, medium, src, entries, seq=1):
    _hear(node, medium, src, MessageType.ROUTE, pack_route_entries(entries), seq=seq)


class TestRouteEntryCodec(unittest.TestCase):
    def test_pack_unpack_round_trip(self):
        entries = [(_addr(1), 0), (_addr(2), COST_INFINITY)]
        self.assertEqual(list(unpack_route_entries(pack_route_entries(entries))), entries)

    def test_max_entries_fit_in_one_payload(self):
        payload = pack_route_entries([(_addr(i), 1) for i in range(MAX_ROUTE_ENTRIES)])
        self.assertLessEqual(len(payload), MAX_PAYLOAD)


class TestPassiveDiscovery(unittest.TestCase):
    """R1 and R2."""

    def test_any_signed_packet_makes_its_transmitter_a_neighbour(self):
        sim, plc = _sim(), _plc()
        a = Node(sim, _addr(1), plc_medium=plc)
        _hear(a, plc, _addr(2), MessageType.MSG, b"not for a", dst=_addr(3))
        self.assertTrue(a.router.hears(_addr(2), plc))

    def test_unsigned_packet_does_not(self):
        """Its SRC is whatever the sender typed. Believing it would make
        signing beacons pointless."""
        sim, plc = _sim(), _plc()
        a = Node(sim, _addr(1), plc_medium=plc)
        pkt = Packet(src=_addr(2), dst=_addr(3), seq=1, type=MessageType.MSG, payload=b"not for a")
        a._on_receive_raw(pkt.encode(), plc)
        self.assertFalse(a.router.hears(_addr(2), plc))

    def test_relayed_packet_does_not(self):
        sim, plc = _sim(), _plc()
        a = Node(sim, _addr(1), plc_medium=plc)
        _hear(a, plc, _addr(2), MessageType.MSG, dst=_addr(3), relayed=True)
        self.assertFalse(a.router.hears(_addr(2), plc))

    def test_silent_segment_discovers_itself_from_beacons(self):
        sim, plc = _sim(), _plc()
        nodes = _segment(sim, plc, 20)
        sim.run(SETTLED)
        for x, y in itertools.permutations(nodes, 2):
            self.assertEqual(x.router.path_to(y.address).cost, PLC_HOP_COST)

    def test_own_signed_traffic_suppresses_beacons(self):
        sim, plc = _sim(), _plc()
        a, b = _segment(sim, plc, 2)
        sim.run(SETTLED)
        sent = _record(plc)
        for t in range(0, 3000, 200):
            sim.schedule(t, lambda: a.send_message(b.address, b"hi", signed=True))
        sim.run(sim.now + 3000)
        self.assertFalse([p for _, _, p in sent if p.type == MessageType.BEACON])

    def test_vanished_neighbour_is_forgotten(self):
        sim, plc = _sim(), _plc()
        a, b = _segment(sim, plc, 2)
        sim.run(SETTLED)
        plc.detach(b.id)
        sim.run(sim.now + NEIGHBOUR_STALE + SWEEP_INTERVAL)
        self.assertIsNone(a.router.path_to(b.address))

    def test_hidden_stations_do_not_collide_forever(self):
        """a and b cannot hear each other, so nothing stops them transmitting
        at once. Jittered beacons mean once is not every time."""
        sim, plc = _sim(), _plc()
        a, b, middle = _segment(sim, plc, 3)
        plc.block(a.id, b.id)
        for node in (a, b):  # force the worst start: both on the same instant
            node.router._announce(node.router.interfaces[0])
        sim.run(4 * BEACON_INTERVAL)
        self.assertTrue(middle.router.hears(a.address, plc))
        self.assertTrue(middle.router.hears(b.address, plc))


class TestAdvertising(unittest.TestCase):
    """R3, R4, R5, R6."""

    def test_fully_audible_segment_never_sends_route(self):
        sim, plc = _sim(), _plc()
        _segment(sim, plc, 20)
        sent = _record(plc)
        sim.run(3 * SYNC_INTERVAL)
        self.assertFalse([p for _, _, p in sent if p.type == MessageType.ROUTE])

    def test_bridge_advertises_what_it_hears_on_the_other_interface(self):
        """R3's first wording — 'destinations not directly audible to it' —
        fails this: the bridge hears both sides, so it would tell neither."""
        sim, left, right = _sim(), _plc("left", 1), _plc("right", 2)
        a = Node(sim, _addr(1), plc_medium=left)
        bridge = Node(sim, _addr(2), plc_medium=left, wifi_medium=right)
        c = Node(sim, _addr(3), plc_medium=right)
        sim.run(SETTLED + TRIGGER_MIN_INTERVAL)
        path = a.router.path_to(c.address)
        self.assertEqual((path.cost, path.next_hop), (2 * PLC_HOP_COST, bridge.address))

    def test_chain_converges_in_both_directions(self):
        sim = _sim()
        segs = [_plc(f"seg{i}", i) for i in range(3)]
        a = Node(sim, _addr(1), plc_medium=segs[0])
        b = Node(sim, _addr(2), plc_medium=segs[0], wifi_medium=segs[1])
        c = Node(sim, _addr(3), plc_medium=segs[1], wifi_medium=segs[2])
        d = Node(sim, _addr(4), plc_medium=segs[2])
        sim.run(SETTLED + 3 * TRIGGER_MIN_INTERVAL)
        for x, y, via in ((a, d, b), (d, a, c)):
            path = x.router.path_to(y.address)
            self.assertEqual((path.cost, path.next_hop), (3 * PLC_HOP_COST, via.address))

    def test_split_horizon(self):
        """What the bridge learned on a segment never goes back onto it."""
        sim, left, right = _sim(), _plc("left", 1), _plc("right", 2)
        a = Node(sim, _addr(1), plc_medium=left)
        bridge = Node(sim, _addr(2), plc_medium=left, wifi_medium=right)
        c = Node(sim, _addr(3), plc_medium=right)
        sent = _record(left)
        _hear_route(bridge, left, a.address, [(_addr(9), 1)])
        sim.run(2 * SYNC_INTERVAL)
        told = {addr for _, who, p in sent if who == bridge.id and p.type == MessageType.ROUTE
                for addr, _ in unpack_route_entries(p.payload)}
        self.assertEqual(told, {c.address})

    def test_two_mesh_hops_beat_one_plc_hop(self):
        sim, plc = _sim(), _plc()
        near, far = _mesh(1), _mesh(2)
        a = Node(sim, _addr(1), plc_medium=plc, wifi_medium=near)
        relay = Node(sim, _addr(2), wifi_medium=near, plc_medium=far)
        c = Node(sim, _addr(3), plc_medium=plc, wifi_medium=far)
        sim.run(SETTLED + TRIGGER_MIN_INTERVAL)
        path = a.router.path_to(c.address)
        self.assertEqual((path.cost, path.next_hop), (2 * MESH_HOP_COST, relay.address))

    def test_worse_news_from_the_current_next_hop_is_believed(self):
        sim, plc = _sim(), _plc()
        a = Node(sim, _addr(1), plc_medium=plc)
        _hear_route(a, plc, _addr(2), [(_addr(9), 1)], seq=1)
        _hear_route(a, plc, _addr(2), [(_addr(9), 5)], seq=2)
        self.assertEqual(a.router.path_to(_addr(9)).cost, 5 + PLC_HOP_COST)

    def test_worse_news_from_anyone_else_is_ignored(self):
        sim, plc = _sim(), _plc()
        a = Node(sim, _addr(1), plc_medium=plc)
        _hear_route(a, plc, _addr(2), [(_addr(9), 1)])
        _hear_route(a, plc, _addr(3), [(_addr(9), 5)])
        self.assertEqual(a.router.path_to(_addr(9)).next_hop, _addr(2))

    def test_cost_reaching_infinity_is_unreachable(self):
        sim, plc = _sim(), _plc()
        a = Node(sim, _addr(1), plc_medium=plc)
        _hear_route(a, plc, _addr(2), [(_addr(9), COST_INFINITY - PLC_HOP_COST)])
        self.assertIsNone(a.router.path_to(_addr(9)))

    def test_route_back_to_self_is_ignored(self):
        sim, plc = _sim(), _plc()
        a = Node(sim, _addr(1), plc_medium=plc)
        _hear_route(a, plc, _addr(2), [(a.address, 1)])
        self.assertIsNone(a.router.path_to(a.address))

    def test_lost_destination_is_poisoned(self):
        """Once the bridge stops hearing c, a hears about it within one
        triggered update rather than waiting for the route to age out."""
        sim, left, right = _sim(), _plc("left", 1), _plc("right", 2)
        a = Node(sim, _addr(1), plc_medium=left)
        bridge = Node(sim, _addr(2), plc_medium=left, wifi_medium=right)
        c = Node(sim, _addr(3), plc_medium=right)
        sim.run(SETTLED + TRIGGER_MIN_INTERVAL)
        right.detach(c.id)
        while bridge.router.path_to(c.address) is not None:
            sim.run(sim.now + 1)
        self.assertIsNotNone(a.router.path_to(c.address))
        sim.run(sim.now + SWEEP_INTERVAL + TRIGGER_MIN_INTERVAL + TRIGGER_DELAY_MAX)
        self.assertIsNone(a.router.path_to(c.address))

    def test_giving_up_on_a_neighbour_gives_up_the_routes_through_it(self):
        sim, plc = _sim(), _plc()
        a = Node(sim, _addr(1), plc_medium=plc)
        _hear(a, plc, _addr(2), MessageType.ROUTE, pack_route_entries([(_addr(9), 1)]))
        sent_at = sim.now
        sim.run(5.0)
        a.router.distrust(_addr(2), a.router.path_to(_addr(2)), sent_at)
        self.assertIsNone(a.router.path_to(_addr(2)))
        self.assertIsNone(a.router.path_to(_addr(9)))

    def test_asked_for_by_many_answers_once(self):
        sim, plc = _sim(), _plc()
        a = Node(sim, _addr(1), plc_medium=plc)
        sim.run(100.0)
        sent = _record(plc)
        for i in range(2, 12):
            _hear(a, plc, _addr(i), MessageType.ROUTE, pack_route_entries([(a.address, COST_INFINITY)]))
        sim.run(103.0)
        self.assertEqual([p.type for _, _, p in sent if p.src == a.address and p.type != MessageType.ROUTE],
                         [MessageType.BEACON])

    def test_flapping_destination_cannot_cause_a_storm(self):
        sim, left, right = _sim(), _plc("left", 1), _plc("right", 2)
        bridge = Node(sim, _addr(2), plc_medium=left, wifi_medium=right)
        sent = _record(left)
        for t in range(300):  # a new cost for the same place, every second
            sim.schedule(t, lambda t=t: _hear_route(bridge, right, _addr(7), [(_addr(9), t % 7)], seq=t))
        sim.run(300)
        routes = [p for _, _, p in sent if p.type == MessageType.ROUTE]
        self.assertGreater(len(routes), 1)
        self.assertLessEqual(len(routes), 300 / TRIGGER_MIN_INTERVAL + 2)  # + a sync


class TestAskingForRoutes(unittest.TestCase):
    """R7: nobody can know that a neighbour is deaf to someone they hear."""

    def _hidden_pair(self):
        sim, plc = _sim(), _plc()
        a, c, *rest = _segment(sim, plc, 5)
        plc.block(a.id, c.id)
        sim.run(SETTLED)
        return sim, plc, a, c, rest

    def test_hidden_node_is_unknown_until_asked_for(self):
        sim, _, a, c, rest = self._hidden_pair()
        self.assertIsNone(a.router.path_to(c.address))
        a.router.query(c.address)
        sim.run(sim.now + TRIGGER_DELAY_MAX + 1)
        path = a.router.path_to(c.address)
        self.assertEqual(path.cost, 2 * PLC_HOP_COST)
        self.assertIn(path.next_hop, [n.address for n in rest])

    def test_one_answer_is_enough(self):
        sim, plc, a, c, _ = self._hidden_pair()
        sent = _record(plc)
        a.router.query(c.address)
        sim.run(sim.now + TRIGGER_DELAY_MAX + 1)
        answers = [who for _, who, p in sent if p.type == MessageType.ROUTE and who != a.id]
        self.assertLess(len(answers), 3)  # three stations could have

    def test_undelivered_message_asks_once_per_interval(self):
        sim, plc = _sim(), _plc()
        a, _ = _segment(sim, plc, 2)
        sent = _record(plc)
        a.send_message(_addr(99), b"nobody home")
        sim.run(3 * QUERY_INTERVAL)
        self.assertLessEqual(len([p for _, _, p in sent if p.type == MessageType.ROUTE]), 3)

    def test_failover_to_a_second_bridge(self):
        sim, left, right = _sim(), _plc("left", 1), _plc("right", 2)
        a = Node(sim, _addr(1), plc_medium=left)
        bridges = [Node(sim, _addr(u), plc_medium=left, wifi_medium=right) for u in (2, 3)]
        c = Node(sim, _addr(4), plc_medium=right)
        sim.run(SETTLED + TRIGGER_MIN_INTERVAL)
        first = a.router.path_to(c.address).next_hop
        for medium in (left, right):
            medium.detach(str(first))
        sim.run(sim.now + NEIGHBOUR_STALE + SWEEP_INTERVAL + 1.1 * SYNC_INTERVAL)
        path = a.router.path_to(c.address)
        self.assertIn(path.next_hop, [b.address for b in bridges])
        self.assertNotEqual(path.next_hop, first)


class TestAirtime(unittest.TestCase):
    def test_twenty_silent_nodes_cost_under_two_percent(self):
        """The case docs/routing.md is about, at the slowest PLC rate."""
        sim, plc = _sim(), _plc()
        _segment(sim, plc, 20)
        sim.run(SYNC_INTERVAL)
        before = sum(plc.airtime_by_type.values())
        sim.run(sim.now + 10 * SYNC_INTERVAL)
        load = (sum(plc.airtime_by_type.values()) - before) / (10 * SYNC_INTERVAL)
        self.assertLess(load, 0.02)
        self.assertGreater(load, 0.015)


class TestRandomTopologies(unittest.TestCase):
    """Whatever the shape, every reachable node has a route, following next
    hops arrives, and dead nodes are forgotten — including after a death and
    a return."""

    def _check(self, nodes):
        def attached(n):
            return [m for m in (n.plc_medium, n.wifi_medium) if m is not None and n.id in m.members]

        by_address = {n.address: n for n in nodes}
        for x in filter(attached, nodes):
            reachable, todo = {x}, [x]
            while todo:
                here = todo.pop()
                for other in nodes:
                    if other not in reachable and any(m in attached(other) for m in attached(here)):
                        reachable.add(other)
                        todo.append(other)
            for y in nodes:
                if y is x:
                    continue
                if y not in reachable:
                    self.assertIsNone(x.router.path_to(y.address), f"{x} still routes to {y}")
                    continue
                here, hops = x, 0
                while here is not y:
                    path = here.router.path_to(y.address)
                    self.assertIsNotNone(path, f"{x} -> {y} dead-ends at {here}")
                    here, hops = by_address[path.next_hop], hops + 1
                    self.assertLessEqual(hops, len(nodes), f"{x} -> {y} loops")

    def test_converges_without_loops(self):
        for seed in range(12):
            with self.subTest(seed=seed):
                rng, sim = random.Random(seed), _sim()
                media = [
                    Medium(f"m{i}", rng.choice([2400, 250_000]), rng=random.Random(100 * seed + i),
                           hop_cost=rng.choice([MESH_HOP_COST, PLC_HOP_COST]))
                    for i in range(rng.randint(2, 5))
                ]
                nodes = []
                for unit in range(1, rng.randint(5, 11)):
                    first, second = rng.sample(media, 2)
                    nodes.append(Node(sim, _addr(unit), plc_medium=first,
                                      wifi_medium=second if rng.random() < 0.6 else None))
                sim.run(2 * SYNC_INTERVAL)
                self._check(nodes)

                victim = rng.choice(nodes)
                ears = [(m, m.members[victim.id]) for m in media if victim.id in m.members]
                for medium, _ in ears:
                    medium.detach(victim.id)
                sim.run(sim.now + NEIGHBOUR_STALE + 3 * SYNC_INTERVAL)
                self._check(nodes)

                for medium, on_receive in ears:
                    medium.attach(victim.id, on_receive)
                sim.run(sim.now + 3 * SYNC_INTERVAL)
                self._check(nodes)


if __name__ == "__main__":
    unittest.main()
