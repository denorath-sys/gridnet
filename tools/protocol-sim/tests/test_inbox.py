# SPDX-License-Identifier: GPL-3.0-only
"""What is kept for a Terminal that is not there (docs/threat-model.md D9)."""

import copy
import unittest

from gridnet_sim.auth import ACQUAINTED_AFTER, MESSAGES_FROM_STRANGERS
from gridnet_sim.inbox import (
    MAX_BROADCASTS_PER_SENDER, MAX_MESSAGES_FROM_STRANGERS, MAX_MESSAGES_PER_SENDER,
)
from gridnet_sim.address import Address
from gridnet_sim.medium import Medium
from gridnet_sim.node import Node
from gridnet_sim.packet import MessageType
from gridnet_sim.simulator import Simulator


def _addr(i):
    return Address(10, 0, 0, i)


class TestInbox(unittest.TestCase):
    def setUp(self):
        self.sim = Simulator()
        self.sim.log_events = False
        self.wifi = Medium("wifi", bitrate_bps=1_000_000)
        self.me = self.node(1)
        self.me.terminal = False
        self.others = [self.node(i) for i in range(2, 6)]
        for other in self.others:
            other.auth.store.pins[self.me.address] = self.me.auth.public_key
            self.me.auth.store.pins[other.address] = other.auth.public_key

    def node(self, i, **kwargs):
        return Node(self.sim, _addr(i), wifi_medium=self.wifi, **kwargs)

    def befriend(self, other):
        self.me.auth.store.hours[other.address] = ACQUAINTED_AFTER

    def send(self, sender, texts):
        for text in texts:
            sender.send_message(self.me.address, text)
            self.sim.run(self.sim.now + 2)

    def texts(self):
        return [p.payload for p in self.me.inbox]

    def test_waits_for_the_terminal_through_a_reboot(self):
        self.send(self.others[0], [b"one", b"two"])
        self.others[1].broadcast(b"to all")
        self.sim.run(self.sim.now + 5)
        self.assertEqual(self.texts(), [])
        self.assertEqual(self.others[0].outbox, [])
        again = Node(Simulator(), self.me.address, store=copy.deepcopy(self.me.store))
        again.fetch()
        self.assertEqual([p.payload for p in again.inbox], [b"one", b"two", b"to all"])
        again.fetch()
        self.assertEqual(len(again.inbox), 3)

    def test_when_full_the_rest_stays_with_the_sender_until_there_is_room(self):
        sender = self.others[0]
        texts = [bytes([i]) for i in range(MAX_MESSAGES_PER_SENDER + 2)]
        self.send(sender, texts)
        self.assertEqual([e.packet.payload for e in sender.outbox], texts[-2:])
        self.me.terminal = True
        self.me.fetch()
        self.assertEqual(self.texts(), texts[:-2])
        self.sim.run(self.sim.now + 24 * 3600)
        self.assertEqual(self.texts(), texts)
        self.assertEqual(sender.outbox, [])

    def test_strangers_leave_room_for_an_acquaintance(self):
        for stranger in self.others[:3]:
            self.send(stranger, [bytes([i]) for i in range(MAX_MESSAGES_PER_SENDER)])
        friend = self.others[3]
        self.befriend(friend)
        self.send(friend, [b"hello"])
        self.assertEqual(friend.outbox, [])
        self.assertEqual(sum(len(s.outbox) for s in self.others[:3]),
                         3 * MAX_MESSAGES_PER_SENDER - MAX_MESSAGES_FROM_STRANGERS)

    def test_a_new_broadcast_replaces_the_oldest_of_its_sender(self):
        for i in range(MAX_BROADCASTS_PER_SENDER + 1):
            self.others[i // 4].broadcast(bytes([i]))  # one of the second
            self.sim.run(self.sim.now + 600)
        self.others[0].broadcast(b"new")
        self.sim.run(self.sim.now + 600)
        self.me.terminal = True
        self.me.fetch()
        self.assertEqual(self.texts(), [bytes([1]), bytes([2]), bytes([3]), bytes([4]), b"new"])

    def test_a_game_move_does_not_wait(self):
        for terminal in (False, True):
            self.me.terminal = terminal
            self.others[0].send_message(self.me.address, b"move", MessageType.GAME_STATE)
            self.sim.run(self.sim.now + 2)
        self.me.fetch()
        self.assertEqual(self.texts(), [b"move"])

    def test_a_broadcast_is_shown_even_if_it_cannot_be_kept(self):
        self.me.auth._taken[None] = MESSAGES_FROM_STRANGERS[0]
        for terminal in (False, True):
            self.me.terminal = terminal
            self.others[0].broadcast(b"%d" % terminal)
            self.sim.run(self.sim.now + 60)
        self.assertEqual(self.texts(), [b"1"])


if __name__ == "__main__":
    unittest.main()
