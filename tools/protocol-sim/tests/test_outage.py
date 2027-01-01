# SPDX-License-Identifier: GPL-3.0-only
"""A Terminal and its Adapter are two nodes. With mains the Adapter does the
work; without it the Terminal carries on alone (docs/channels.md C5)."""

import random
import unittest

from gridnet_sim.address import Address
from gridnet_sim.medium import MESH_HOP_COST, Medium
from gridnet_sim.node import Node
from gridnet_sim.packet import MessageType, Packet
from gridnet_sim.simulator import Simulator

SETTLED = 1500


class Building:
    """Flats on a grid. Radio reaches the flats beside, above and below; the
    powerline reaches everyone."""

    def __init__(self, columns, rows, wifi_loss=0.0):
        self.sim = Simulator()
        self.sim.log_events = False
        self.plc = Medium("plc", 4800, rng=random.Random(1))
        self.wifi = Medium("wifi", 250_000, wifi_loss, rng=random.Random(2), hop_cost=MESH_HOP_COST)
        self.places = [(x, y) for y in range(rows) for x in range(columns)]
        self.links, self.adapters, self.terminals = [], [], []
        for i in range(len(self.places)):
            link = Medium(f"link {i}", 1_000_000, rng=random.Random(i), hop_cost=MESH_HOP_COST)
            self.links.append(link)
            self.adapters.append(Node(self.sim, Address(1, 1, 1, 129 + i), self.plc, self.wifi, link,
                                      rng=random.Random(i)))
            self.terminals.append(Node(self.sim, Address(1, 1, 1, 1 + i), None, self.wifi, link, rng=random.Random(i)))
            self.terminals[i].switch(self.wifi, False)
        for i, a in enumerate(self.places):
            for j, b in enumerate(self.places[:i]):
                if abs(a[0] - b[0]) + abs(a[1] - b[1]) > 1:
                    self.deaf(i, j)

    def deaf(self, i, j):
        for a in (self.adapters[i], self.terminals[i]):
            for b in (self.adapters[j], self.terminals[j]):
                self.wifi.block(a.id, b.id)

    def mains(self, on, flats=None):
        """What each Terminal notices is that its Adapter stops answering."""
        for i in range(len(self.places)) if flats is None else flats:
            for medium in (self.plc, self.wifi, self.links[i]):
                self.adapters[i].switch(medium, on)
            self.terminals[i].switch(self.links[i], on)
            if on:
                self.terminals[i].leave(self.wifi)
            else:
                self.terminals[i].switch(self.wifi, True)

    def run(self, duration):
        self.sim.run(self.sim.now + duration)

    def everyone_writes_to_everyone(self, text):
        for a in self.terminals:
            for b in self.terminals:
                if a is not b:
                    a.send_message(b.address, text)
                    self.run(2)

    def got(self, text):
        return sum(p.payload == text for t in self.terminals for p in t.inbox)


class TestOutage(unittest.TestCase):
    def test_terminals_carry_on_alone(self):
        b = Building(4, 2)
        b.run(SETTLED)
        pairs = 8 * 7
        b.everyone_writes_to_everyone(b"mains")
        b.run(300)
        self.assertEqual(b.got(b"mains"), pairs)
        b.mains(False)
        b.everyone_writes_to_everyone(b"dark")
        b.run(600)
        self.assertEqual(b.got(b"dark"), pairs)
        b.mains(True)
        b.everyone_writes_to_everyone(b"light")
        b.run(1200)
        self.assertEqual(b.got(b"light"), pairs)
        self.assertEqual([t.outbox for t in b.terminals], [[]] * 8)

    def test_a_terminal_leaves_the_mesh_to_its_adapter(self):
        b = Building(3, 1)
        b.run(SETTLED)
        quiet = b.terminals[1]
        heard = []
        b.wifi.attach("listener", heard.append)
        quiet.send_message(b.terminals[0].address, b"hello")
        b.run(1200)
        self.assertEqual(b.got(b"hello"), 1)
        # Only its Adapter speaks for it.

        self.assertEqual([p for p in map(Packet.decode, heard) if p.src in {t.address for t in b.terminals} and not p.relayed], [])

    def test_the_others_know_at_once_that_a_terminal_has_left_the_mesh(self):
        b = Building(3, 1)
        b.run(SETTLED)
        b.mains(False)
        b.everyone_writes_to_everyone(b"dark")  # so everybody hears everybody
        b.run(300)
        b.mains(True)
        b.run(60)
        gone = {t.address for t in b.terminals}
        for node in b.adapters:
            self.assertEqual(gone & {a for a in gone if node.router.hears(a, b.wifi)}, set())
            for t in gone:
                path = node.router.path_to(t)
                self.assertFalse(path and path.next_hop in gone and path.medium is b.wifi, (node.address, t, path))
        # So nothing has to be sent twice.
        start = b.sim.now
        b.terminals[0].send_message(b.terminals[2].address, b"light")
        b.run(20)
        self.assertEqual((b.got(b"light"), b.terminals[0].outbox, b.sim.now - start), (1, [], 20))

    def test_two_terminals_share_an_adapter(self):
        """Deaf to each other: whether an access point passes frames between
        its clients is up to its settings."""
        b = Building(2, 1)
        guest = Node(b.sim, Address(1, 1, 1, 9), None, b.wifi, b.links[0], rng=random.Random(9))
        guest.switch(b.wifi, False)
        b.links[0].block(guest.id, b.terminals[0].id)
        b.run(SETTLED)
        everyone = [guest] + b.terminals
        for sender in everyone:
            for other in everyone:
                if sender is not other:
                    sender.send_message(other.address, b"all")
        b.run(600)
        self.assertEqual([len(t.inbox) for t in everyone], [2, 2, 2])

    def test_a_message_on_its_way_when_the_lights_go_out(self):
        b = Building(5, 1)
        b.run(SETTLED)
        b.terminals[0].send_message(b.terminals[4].address, b"help")
        b.mains(False)
        b.run(300)
        self.assertEqual(b.got(b"help"), 1)

    def test_many_hops_with_loss(self):
        b = Building(7, 1, wifi_loss=0.1)
        b.run(SETTLED)
        b.mains(False)
        b.run(600)
        b.terminals[0].send_message(b.terminals[6].address, b"far")
        b.terminals[6].send_message(b.terminals[0].address, b"away")
        b.run(1800)
        self.assertEqual((b.got(b"far"), b.got(b"away")), (1, 1))
        self.assertEqual(b.terminals[0].outbox + b.terminals[6].outbox, [])

    def test_a_flood_is_repeated_once_by_everyone(self):
        b = Building(6, 1)
        b.mains(False)
        b.run(SETTLED)
        b.wifi.airtime_by_type.clear()
        frames = []
        b.wifi.attach("listener", frames.append)
        b.terminals[0].send_message(b.terminals[5].address, b"move", MessageType.GAME_STATE)
        b.run(20)
        self.assertEqual(sum(b"move" in f for f in frames), 5)
        self.assertEqual(b.got(b"move"), 1)

    def test_two_cables_join_what_radio_cannot(self):
        """Two houses in the dark, too far apart for radio, on one wire that comes back.

        Adapter REV 1.1 cannot be fed by cable any more; what is tested is that routing uses a wire as soon as there is one."""
        b = Building(4, 1)
        b.deaf(1, 2)
        b.run(SETTLED)
        b.mains(False)
        b.run(600)
        b.terminals[0].send_message(b.terminals[3].address, b"over there")
        b.run(600)
        self.assertEqual(b.got(b"over there"), 0)
        b.mains(True, [1, 2])  # as far as these four can tell
        b.run(1800)
        self.assertEqual(b.got(b"over there"), 1)

    def test_a_terminal_away_from_home(self):
        b = Building(4, 1)
        b.run(SETTLED)
        away = b.terminals[0]
        away.switch(b.links[0], False)
        away.switch(b.wifi, True)
        for j in range(4):  # it is in flat 3 now
            for other in (b.adapters[j], b.terminals[j]):
                (b.wifi.unblock if j in (2, 3) else b.wifi.block)(away.id, other.id)
        b.terminals[1].send_message(away.address, b"where are you")
        away.send_message(b.terminals[1].address, b"out")
        b.run(1200)
        self.assertEqual((b.got(b"where are you"), b.got(b"out")), (1, 1))


if __name__ == "__main__":
    unittest.main()
