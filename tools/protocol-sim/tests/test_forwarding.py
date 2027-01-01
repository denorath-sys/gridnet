# SPDX-License-Identifier: GPL-3.0-only
import random
import unittest

from gridnet_sim.address import BROADCAST, Address
from gridnet_sim.medium import MESH_HOP_COST, Medium
from gridnet_sim.node import BROADCAST_COPIES, OUTBOX_RETRY_INTERVAL, Node
from gridnet_sim.packet import MessageType, Packet
from gridnet_sim.routing import COST_INFINITY, unpack_route_entries
from gridnet_sim.simulator import Simulator

SETTLED = 95.0


def _addr(unit):
    return Address(1, 1, 1, unit)


def _plc(name="plc", seed=1):
    return Medium(name, bitrate_bps=2400, rng=random.Random(seed))


def _mesh():
    return Medium("mesh", bitrate_bps=250_000, rng=random.Random(9), hop_cost=MESH_HOP_COST)


class ForwardingCase(unittest.TestCase):
    def setUp(self):
        self.sim = Simulator()
        self.sim.log_events = False
        self.sent = []  # (medium name, sender id, packet) as received by a silent tap

    def tap(self, *media):
        for medium in media:
            medium.attach("tap", lambda frame, m=medium: self.sent.append((m.name, Packet.decode(frame))))

    def on_air(self, msg_type=MessageType.MSG):
        return [(name, p) for name, p in self.sent if p.type == msg_type]

    def node(self, unit, plc=None, mesh=None):
        return Node(self.sim, _addr(unit), plc_medium=plc, wifi_medium=mesh)


def _introduce(a, b):
    """As if they had written to each other before."""
    a.store.pins[b.address], b.store.pins[a.address] = b.auth.public_key, a.auth.public_key


class TestRoutedUnicast(ForwardingCase):
    def test_neighbour_is_addressed_directly_and_nobody_repeats_it(self):
        plc, mesh = _plc(), _mesh()
        nodes = [self.node(i + 1, plc, mesh) for i in range(6)]
        self.sim.run(SETTLED)
        self.tap(plc, mesh)
        nodes[0].send_message(nodes[1].address, b"hi")
        self.sim.run(self.sim.now + 10)
        self.assertEqual([(m, p.next_hop) for m, p in self.on_air()], [("mesh", nodes[1].address)])
        self.assertEqual(nodes[0].outbox, [])

    def test_only_the_named_bridge_relays(self):
        left, right, mesh = _plc("left", 1), _plc("right", 2), _mesh()
        a = self.node(1, left)
        for unit in (2, 3, 4):
            self.node(unit, left, mesh)
        far_bridge = self.node(5, right, mesh)
        d = self.node(6, right)
        self.sim.run(SETTLED)
        self.tap(left, right, mesh)
        _introduce(a, d)
        a.send_message(d.address, b"hi")
        self.sim.run(self.sim.now + 10)
        hops = self.on_air()
        self.assertEqual([m for m, _ in hops], ["left", "mesh", "right"])
        self.assertEqual([p.next_hop for _, p in hops], [a.router.path_to(d.address).next_hop, far_bridge.address, d.address])
        self.assertEqual([p.relayed for _, p in hops], [False, True, True])
        self.assertEqual(len(d.inbox), 1)
        self.assertEqual(a.outbox, [])

    def test_stations_deaf_to_each_other_talk_through_a_third(self):
        """The relay repeats onto the interface it heard the packet on. The
        ACK needs a route of its own, which c also has to ask for, and so do
        the keys the two have to exchange first."""
        plc = _plc()
        a, _, c = (self.node(i, plc) for i in (1, 2, 3))
        plc.block(a.id, c.id)
        self.sim.run(SETTLED)
        a.send_message(c.address, b"hi")
        self.sim.run(self.sim.now + 5 * OUTBOX_RETRY_INTERVAL)
        self.assertEqual(len(c.inbox), 1)  # shown once, however many retries that took
        self.assertEqual(a.outbox, [])

    def test_overheard_packet_for_someone_else_is_left_alone(self):
        left, right = _plc("left", 1), _plc("right", 2)
        bridge = self.node(2, left, right)
        self.tap(right)
        pkt = Packet(src=_addr(1), dst=_addr(9), seq=1, type=MessageType.MSG, next_hop=_addr(3))
        bridge._on_receive_raw(pkt.encode(), left)
        self.sim.run(5)
        self.assertEqual(self.on_air(), [])
        # ... and does not stop us forwarding it when it is our turn
        bridge._on_receive_raw(pkt.as_relayed(bridge.address).encode(), left)
        self.sim.run(10)
        self.assertEqual(len(self.on_air()), 1)

    def test_next_hop_without_a_route_says_so_and_floods(self):
        left, right = _plc("left", 1), _plc("right", 2)
        bridge = self.node(2, left, right)
        self.tap(left, right)
        pkt = Packet(src=_addr(1), dst=_addr(9), seq=1, type=MessageType.MSG, next_hop=bridge.address)
        bridge._on_receive_raw(pkt.encode(), left)
        self.sim.run(5)
        self.assertEqual([(m, p.next_hop) for m, p in self.on_air()], [("right", BROADCAST)])
        refusals = [e for m, p in self.on_air(MessageType.ROUTE) if m == "left" for e in unpack_route_entries(p.payload)]
        self.assertIn((_addr(9), COST_INFINITY), refusals)


class TestFlooding(ForwardingCase):
    def test_one_bridge_repeats_a_flood_not_all_of_them(self):
        left, right = _plc("left", 1), _plc("right", 2)
        a = self.node(1, left)
        for unit in range(2, 12):
            self.node(unit, left, right)
        self.sim.run(SETTLED)
        self.tap(right)
        a.send_message(_addr(99), b"anyone know this one?")
        self.sim.run(self.sim.now + 10)
        asked = self.on_air(MessageType.IDENT_REQ)
        self.assertGreaterEqual(len(asked), 1)
        self.assertLessEqual(len(asked), 2)  # ten could have


class TestBroadcast(ForwardingCase):
    """docs/routing.md R9."""

    def _reached(self, nodes, sender):
        return sum(len(n.inbox) == 1 for n in nodes if n is not sender)

    def test_everyone_audible_needs_only_a_few_copies(self):
        plc = _plc()
        nodes = [self.node(i + 1, plc) for i in range(20)]
        self.sim.run(SETTLED)
        self.tap(plc)
        nodes[0].broadcast(b"fire")
        self.sim.run(self.sim.now + 60)
        self.assertEqual(self._reached(nodes, nodes[0]), 19)
        copies = len(self.on_air(MessageType.BROADCAST))
        self.assertGreaterEqual(copies, BROADCAST_COPIES)
        self.assertLessEqual(copies, BROADCAST_COPIES + 2)

    def test_reaches_past_the_one_node_joining_two_groups(self):
        """The case that defeats 'stay quiet if you have heard it a few
        times': that one node hears it a few times, like everyone else."""
        for sender in (1, 10, 19):
            with self.subTest(sender=sender):
                self.setUp()
                plc = _plc()
                nodes = [self.node(i + 1, plc) for i in range(20)]
                for left in range(1, 10):
                    for right in range(10, 20):
                        plc.block(nodes[left].id, nodes[right].id)
                self.sim.run(SETTLED)
                nodes[sender].broadcast(b"fire")
                self.sim.run(self.sim.now + 60)
                self.assertEqual(self._reached(nodes, nodes[sender]), 19)

    def test_crosses_segments_and_the_mesh(self):
        left, right, mesh = _plc("left", 1), _plc("right", 2), _mesh()
        nodes = [self.node(1, left), self.node(2, left, mesh), self.node(3, right, mesh), self.node(4, right)]
        self.sim.run(SETTLED)
        nodes[0].broadcast(b"fire")
        self.sim.run(self.sim.now + 60)
        self.assertEqual(self._reached(nodes, nodes[0]), 3)

    def test_sent_once_and_never_retried(self):
        """It used to sit in the outbox waiting for an ACK that no broadcast
        gets, and flood the network again every 30 seconds for seven days."""
        plc = _plc()
        nodes = [self.node(i + 1, plc) for i in range(5)]
        self.sim.run(SETTLED)
        nodes[0].broadcast(b"fire")
        self.sim.run(self.sim.now + 60)
        self.tap(plc)
        self.sim.run(self.sim.now + 10 * OUTBOX_RETRY_INTERVAL)
        self.assertEqual(nodes[0].outbox, [])
        self.assertEqual(self.on_air(MessageType.BROADCAST), [])
        self.assertEqual(self._reached(nodes, nodes[0]), 4)

    def test_broadcast_address_is_refused_for_ordinary_messages(self):
        with self.assertRaises(ValueError):
            self.node(1, _plc()).send_message(BROADCAST, b"hi all")


class TestBrokenLink(ForwardingCase):
    def _pair_on_both(self):
        plc, mesh = _plc(), _mesh()
        a, b = self.node(1, plc, mesh), self.node(2, plc, mesh)
        self.sim.run(SETTLED)
        self.assertIs(a.router.path_to(b.address).medium, mesh)
        mesh.block(a.id, b.id)
        return plc, mesh, a, b

    def test_retry_gets_through_on_the_other_interface(self):
        _, _, a, b = self._pair_on_both()
        a.send_message(b.address, b"hi")
        self.sim.run(self.sim.now + OUTBOX_RETRY_INTERVAL + 5)
        self.assertEqual(len(b.inbox), 1)

    def test_the_dead_path_is_not_tried_again(self):
        """Without this every message would waste its first attempt until the
        neighbour went stale, a quarter of an hour later."""
        plc, _, a, b = self._pair_on_both()
        a.send_message(b.address, b"one")
        self.sim.run(self.sim.now + 5 * OUTBOX_RETRY_INTERVAL)
        self.assertEqual(a.outbox, [])
        self.assertIs(a.router.path_to(b.address).medium, plc)
        self.assertIs(b.router.path_to(a.address).medium, plc)
        a.send_message(b.address, b"two")
        self.sim.run(self.sim.now + 2)
        self.assertEqual([p.payload for p in b.inbox], [b"one", b"two"])
        self.assertEqual(a.outbox, [])

    def test_recovered_link_is_used_again(self):
        _, mesh, a, b = self._pair_on_both()
        a.send_message(b.address, b"one")
        self.sim.run(self.sim.now + 5 * OUTBOX_RETRY_INTERVAL)
        mesh.unblock(a.id, b.id)
        self.sim.run(self.sim.now + 700)
        self.assertIs(a.router.path_to(b.address).medium, mesh)

    def test_one_lost_packet_does_not_condemn_a_working_path(self):
        plc, mesh = _plc(), _mesh()
        a, b = self.node(1, plc, mesh), self.node(2, plc, mesh)
        self.sim.run(SETTLED)
        mesh.block(a.id, b.id)
        a.send_message(b.address, b"lost")
        self.sim.run(self.sim.now + 1)
        mesh.unblock(a.id, b.id)
        b.router._announce(b.router._interface(mesh))
        self.sim.run(self.sim.now + OUTBOX_RETRY_INTERVAL + 5)
        self.assertEqual(len(b.inbox), 1)
        self.assertIs(a.router.path_to(b.address).medium, mesh)


if __name__ == "__main__":
    unittest.main()
