# SPDX-License-Identifier: GPL-3.0-only
import copy
import random
import unittest

from gridnet_sim.address import Address
from gridnet_sim.medium import Medium
from gridnet_sim.node import MAX_OUTBOX, OUTBOX_EXPIRY, OUTBOX_RETRY_INTERVAL, SAVE_INTERVAL, Node
from gridnet_sim.packet import MessageType, Packet
from gridnet_sim.simulator import Simulator


class TestStoreAndForward(unittest.TestCase):
    def test_message_queued_while_destination_unreachable(self):
        sim = Simulator()
        sim.log_events = False
        plc = Medium("plc", bitrate_bps=4800, rng=random.Random(42))
        a = Node(sim, Address.parse("01.01.01.01"), plc_medium=plc)

        a.send_message(Address.parse("01.01.01.02"), b"anyone there?")
        sim.run(OUTBOX_RETRY_INTERVAL * 2 + 1)

        self.assertEqual(len(a.outbox), 1)
        self.assertGreaterEqual(a.outbox[0].attempts, 2)

    def test_delivered_once_destination_joins(self):
        sim = Simulator()
        sim.log_events = False
        plc = Medium("plc", bitrate_bps=4800, rng=random.Random(42))
        a = Node(sim, Address.parse("01.01.01.01"), plc_medium=plc)
        b_addr = Address.parse("01.01.01.02")

        a.send_message(b_addr, b"anyone there?")
        sim.run(OUTBOX_RETRY_INTERVAL + 1)  # one failed attempt already happened
        self.assertEqual(len(a.outbox), 1)

        b = Node(sim, b_addr, plc_medium=plc)
        sim.run(sim.now + OUTBOX_RETRY_INTERVAL + 5)  # wait for the next retry to find b

        self.assertEqual(a.outbox, [])
        self.assertEqual(len(b.inbox), 1)
        self.assertEqual(b.inbox[0].payload, b"anyone there?")

    def test_ack_clears_outbox_immediately_without_waiting_for_retry(self):
        sim = Simulator()
        sim.log_events = False
        plc = Medium("plc", bitrate_bps=4800, rng=random.Random(42))
        a = Node(sim, Address.parse("01.01.01.01"), plc_medium=plc)
        b = Node(sim, Address.parse("01.01.01.02"), plc_medium=plc)

        a.send_message(b.address, b"hi")
        sim.run(1)  # well under the retry interval

        self.assertEqual(a.outbox, [])
        self.assertEqual(len(b.inbox), 1)

    def test_undelivered_message_expires_after_seven_days(self):
        sim = Simulator()
        sim.log_events = False
        plc = Medium("plc", bitrate_bps=4800, rng=random.Random(42))
        a = Node(sim, Address.parse("01.01.01.01"), plc_medium=plc)

        a.send_message(Address.parse("01.01.01.02"), b"never delivered")
        sim.run(OUTBOX_EXPIRY - 1)
        self.assertEqual(len(a.outbox), 1)  # not expired yet

        sim.run(OUTBOX_EXPIRY + OUTBOX_RETRY_INTERVAL + 1)
        self.assertEqual(a.outbox, [])  # expired and dropped


class TestRetries(unittest.TestCase):
    """What waits for days must cost little, and must not wait for the next
    retry once there is a reason to try."""

    def setUp(self):
        self.sim = Simulator()
        self.sim.log_events = False
        self.plc = Medium("plc", bitrate_bps=2400, rng=random.Random(42))
        self.a, self.b = self.node(1), self.node(2)
        self.sim.run(700)

    def node(self, unit, *media, **kwargs):
        media = media or (self.plc,)
        return Node(self.sim, Address(1, 1, 1, unit), *media, **kwargs)

    def wait(self, duration):
        self.sim.run(self.sim.now + duration)

    def test_twenty_waiting_messages_leave_the_channel_free(self):
        """With a retry every 30 s they filled 15% of it, for seven days."""
        self.plc.detach(self.b.id)
        for _ in range(20):
            self.a.send_message(self.b.address, bytes(100))
            self.wait(5)
        self.wait(3600)
        before = sum(self.plc.airtime_by_type.values())
        self.wait(24 * 3600)
        self.assertLess(sum(self.plc.airtime_by_type.values()) - before, 0.015 * 24 * 3600)
        self.assertTrue(all(e.attempts > 80 for e in self.a.outbox))  # and still trying

    def test_hearing_from_the_destination_is_a_reason_to_try(self):
        self.plc.block(self.a.id, self.b.id)
        self.a.send_message(self.b.address, b"finally")
        self.wait(5 * 3600)
        self.assertEqual(self.b.inbox, [])
        self.plc.unblock(self.a.id, self.b.id)
        self.b.broadcast(b"back again")
        self.wait(OUTBOX_RETRY_INTERVAL + 10)
        self.assertEqual([p.payload for p in self.b.inbox], [b"finally"])
        self.assertEqual(self.a.outbox, [])

    def test_so_is_a_new_route(self):
        far = Medium("far", bitrate_bps=2400, rng=random.Random(1))
        c = self.node(3, far)
        c.store.pins[self.a.address], self.a.store.pins[c.address] = self.a.auth.public_key, c.auth.public_key
        self.a.send_message(c.address, b"over there")
        self.wait(5 * 3600 + 600)  # the next retry is a quarter of an hour away
        self.assertEqual(c.inbox, [])
        self.node(4, self.plc, far)
        while self.a.router.path_to(c.address) is None:  # c has to say something first
            self.wait(1)
        self.wait(10)
        self.assertEqual([p.payload for p in c.inbox], [b"over there"])

    def test_only_so_many_wait(self):
        nobody = Address(1, 1, 1, 9)
        for _ in range(MAX_OUTBOX):
            self.a.send_message(nobody, b"")
        with self.assertRaises(ValueError):
            self.a.send_message(nobody, b"")
        self.assertEqual(len(self.a.outbox), MAX_OUTBOX)

    def test_a_reboot_neither_loses_a_message_nor_prolongs_its_life(self):
        for reached in (True, False):
            sent = self.sim.now
            self.plc.detach(self.b.id)
            pkt = self.a.send_message(self.b.address, b"patience", signed=True)
            self.wait(3 * 24 * 3600)
            self.plc.detach(self.a.id)
            self.a = self.node(1, store=copy.deepcopy(self.a.store))  # the old one lives on, unheard
            self.assertEqual([e.packet for e in self.a.outbox], [pkt])
            if reached:
                self.b = self.node(2, store=copy.deepcopy(self.b.store))
                self.wait(OUTBOX_RETRY_INTERVAL + 10)
                self.assertEqual([p.payload for p in self.b.inbox], [b"patience"])
            else:
                self.sim.run(sent + OUTBOX_EXPIRY - 60)
                self.assertEqual(len(self.a.outbox), 1)
                self.wait(SAVE_INTERVAL + 60)  # the age it had when it was last written down
            self.assertEqual(self.a.outbox, [])
            self.assertEqual(self.a.store.outbox, {})


class TestTooMuchToRepeat(unittest.TestCase):
    def test_an_emergency_takes_the_place_of_a_flood(self):
        sim = Simulator()
        sim.log_events = False
        near, far = (Medium(name, bitrate_bps=250_000, rng=random.Random(1)) for name in ("near", "far"))
        bridge = Node(sim, Address(1, 1, 1, 1), near, far)
        a = Node(sim, Address(1, 1, 1, 2), near)
        sim.run(700)
        repeated = []
        far.attach("tap", lambda frame: repeated.append(Packet.decode(frame).type))
        for seq in range(50):
            flood = Packet(src=Address(1, 1, 1, 3), dst=Address(1, 1, 1, 4), seq=seq, type=MessageType.GAME_STATE)
            bridge._on_receive_raw(flood.encode(), near)
        a.broadcast(b"fire")
        sim.run(sim.now + 10)
        self.assertIn(MessageType.BROADCAST, repeated)
        self.assertLessEqual(repeated.count(MessageType.GAME_STATE), 6)


if __name__ == "__main__":
    unittest.main()
