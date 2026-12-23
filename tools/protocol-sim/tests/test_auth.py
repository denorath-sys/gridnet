import random
import struct
import unittest

from gridnet_sim import ed25519
from gridnet_sim.address import BROADCAST, Address
from gridnet_sim.auth import MESSAGE_LIFETIME, REPLAY_WINDOW, SAVE_INTERVAL, Authenticator, Freshness, Store, Trust
from gridnet_sim.medium import Medium
from gridnet_sim.node import HOLD_PER_SOURCE, HOLD_SOURCES, OUTBOX_RETRY_INTERVAL, Node
from gridnet_sim.packet import MessageType, Packet
from gridnet_sim.routing import BEACON_INTERVAL, pack_route_entries
from gridnet_sim.simulator import Simulator

SETTLED = 60.0
EVIL = b"\x66" * 32


def _addr(unit):
    return Address(1, 1, 1, unit)


class AuthCase(unittest.TestCase):
    def setUp(self):
        self.sim = Simulator()
        self.sim.log_events = False
        self.plc = Medium("plc", bitrate_bps=2400, rng=random.Random(1))
        self.captured = []
        self.plc.attach("mallory", self.captured.append)

    def node(self, unit, **kwargs):
        return Node(self.sim, _addr(unit), plc_medium=self.plc, **kwargs)

    def wait(self, seconds):
        self.sim.run(self.sim.now + seconds)

    def inject(self, pkt, secret=None):
        """Mallory transmits, optionally signing with a key of her own."""
        if secret is not None:
            pkt = pkt.with_signature(ed25519.sign(secret, pkt.signed_content()))
        self.plc.transmit(self.sim, "mallory", pkt.encode())
        self.wait(2)

    def forged(self, src, msg_type, payload=b"", dst=BROADCAST, seq=10**6, **kwargs):
        return Packet(src=src, dst=dst, seq=seq, type=msg_type, payload=payload, **kwargs)

    def heard(self, msg_type):
        return [p for p in map(Packet.decode, self.captured) if p.type == msg_type]


class TestLearningKeys(AuthCase):
    def test_nodes_that_boot_together_never_have_to_ask(self):
        nodes = [self.node(i + 1) for i in range(10)]
        self.wait(SETTLED)
        for n in nodes:
            self.assertEqual(len(n.store.pins), 9)
        self.assertEqual(self.heard(MessageType.IDENT_REQ), [])
        self.assertEqual(len(self.heard(MessageType.IDENT)), 10)

    def test_newcomer_asks_and_is_told(self):
        residents = [self.node(i + 1) for i in range(5)]
        self.wait(SETTLED)
        newcomer = self.node(9)
        self.wait(2 * BEACON_INTERVAL)
        for n in residents:
            self.assertEqual(newcomer.store.pins[n.address], n.auth.public_key)
            self.assertTrue(newcomer.router.hears(n.address, self.plc))

    def test_many_who_need_one_key_ask_about_once(self):
        """Ten nodes that know each other, all missing the same key."""
        nodes = [self.node(i + 1) for i in range(11)]
        self.wait(SETTLED)
        for n in nodes[1:]:
            del n.store.pins[nodes[0].address]
        self.captured.clear()
        nodes[0].router._announce(nodes[0].router.interfaces[0])
        self.wait(30)
        self.assertLessEqual(len(self.heard(MessageType.IDENT_REQ)), 2)
        self.assertTrue(all(nodes[0].address in n.store.pins for n in nodes[1:]))

    def test_first_route_is_not_lost_while_its_key_is_fetched(self):
        a = self.node(1)
        other = self.node(2)
        self.wait(SETTLED)
        del a.store.pins[other.address]
        other._send_routing(self.plc, MessageType.ROUTE, pack_route_entries([(_addr(9), 1)]))
        self.wait(10)
        self.assertEqual(a.router.path_to(_addr(9)).next_hop, other.address)

    def test_signed_message_from_a_stranger_two_hops_away(self):
        right = Medium("right", bitrate_bps=2400, rng=random.Random(2))
        a = self.node(1)
        self.node(2, wifi_medium=right)
        c = Node(self.sim, _addr(3), plc_medium=right)
        self.wait(2 * SETTLED)
        self.assertNotIn(a.address, c.store.pins)
        pkt = a.send_message(c.address, b"hello from next door", signed=True)
        self.wait(3 * OUTBOX_RETRY_INTERVAL)
        self.assertEqual([p.payload for p in c.inbox], [b"hello from next door"])
        self.assertIs(c.trust[pkt.key()], Trust.FIRST_CONTACT)
        self.assertEqual(a.outbox, [])

    def test_strangers_cannot_fill_memory(self):
        a = self.node(1)
        for unit in range(2, 200):
            for seq in range(10):
                pkt = self.forged(_addr(unit), MessageType.BEACON, seq=seq, signature=bytes(64))
                a._on_receive_raw(pkt.encode(), self.plc)
        self.assertLessEqual(len(a._held), HOLD_SOURCES)
        self.assertLessEqual(max(map(len, a._held.values())), HOLD_PER_SOURCE)


class TestForgery(AuthCase):
    def setUp(self):
        super().setUp()
        self.a, self.b, self.c = (self.node(i) for i in (1, 2, 3))
        self.wait(SETTLED)
        self.captured.clear()

    def test_beacon_for_an_absent_node(self):
        for secret in (None, EVIL):
            self.inject(self.forged(_addr(9), MessageType.BEACON), secret)
            self.wait(60)
            self.assertIsNone(self.a.router.path_to(_addr(9)))

    def test_route_in_a_neighbours_name(self):
        lie = pack_route_entries([(_addr(9), 0)])
        self.inject(self.forged(self.b.address, MessageType.ROUTE, lie))
        self.inject(self.forged(self.b.address, MessageType.ROUTE, lie), EVIL)
        self.assertIsNone(self.a.router.path_to(_addr(9)))

    def test_emergency_in_a_neighbours_name(self):
        """With her own key inside it, so the signature itself is good."""
        payload = ed25519.public_key(EVIL) + b"gas leak, evacuate"
        self.inject(self.forged(self.b.address, MessageType.BROADCAST, payload), EVIL)
        self.wait(20)
        self.assertEqual(self.a.inbox, [])
        self.assertEqual(self.a.auth.conflicts[self.b.address], ed25519.public_key(EVIL))
        self.assertEqual(len(self.heard(MessageType.BROADCAST)), 0)  # and nobody carried it further

    def test_altered_emergency_is_not_repeated(self):
        self.b.broadcast(b"all clear")
        self.wait(30)
        real = self.heard(MessageType.BROADCAST)[0]
        self.captured.clear()
        fake = Packet(**{**real.__dict__, "payload": real.payload[:32] + b"evacuate!"})
        self.inject(fake)
        self.wait(20)
        self.assertEqual([p.payload for p in self.a.inbox], [b"all clear"])
        self.assertEqual(self.heard(MessageType.BROADCAST), [])

    def test_code_without_a_signature(self):
        self.inject(self.forged(self.b.address, MessageType.APP_DATA, b": x ;", dst=self.a.address))
        self.assertEqual(self.a.inbox, [])

    def test_unsigned_message_is_shown_as_what_it_is(self):
        self.inject(self.forged(self.b.address, MessageType.MSG, b"hi, it's b", dst=self.a.address))
        self.assertIs(self.a.trust[self.a.inbox[0].key()], Trust.UNSIGNED)

    def test_faked_acknowledgement(self):
        """'Help' must not look delivered because someone said so."""
        self.plc.detach(self.b.id)
        msg = self.a.send_message(self.b.address, b"help", signed=True)
        self.wait(2)
        ack = self.forged(self.b.address, MessageType.ACK, struct.pack(">I", msg.seq), dst=self.a.address)
        self.inject(ack)
        self.inject(ack, EVIL)
        self.assertEqual(len(self.a.outbox), 1)

    def test_junk_under_the_next_number_does_not_shadow_the_real_packet(self):
        for signature in (b"", bytes(64)):
            self.inject(self.forged(self.b.address, MessageType.MSG, b"junk", dst=self.a.address,
                                    seq=self.b._seq, signature=signature))
        self.b.send_message(self.a.address, b"the real one", signed=True)
        self.wait(2)
        self.assertIn(b"the real one", [p.payload for p in self.a.inbox])
        self.assertEqual(self.b.outbox, [])

    def test_forged_number_does_not_silence_the_real_sender(self):
        self.inject(self.forged(self.b.address, MessageType.BEACON, seq=2**32 - 1, signature=bytes(64)))
        self.b.send_message(self.a.address, b"still here", signed=True)
        self.wait(2)
        self.assertEqual([p.payload for p in self.a.inbox], [b"still here"])

    def test_second_node_on_an_address_is_noticed_by_everyone(self):
        double = self.node(2, station="double")
        self.wait(SETTLED)
        self.assertTrue(self.b.auth.duplicate_address)
        self.assertTrue(double.auth.duplicate_address)
        self.assertEqual(self.a.auth.conflicts[self.b.address], double.auth.public_key)
        self.assertEqual(self.a.store.pins[self.b.address], self.b.auth.public_key)

    def test_user_can_accept_a_new_key(self):
        """b's radio module, and with it b's identity, was replaced."""
        self.plc.detach(self.b.id)
        new_b = self.node(2, store=Store(secret=b"\x02" * 32), station="new b")
        self.wait(SETTLED)
        new_b.send_message(self.a.address, b"new module", signed=True)
        self.wait(5)
        self.assertEqual(self.a.inbox, [])
        self.a.auth.accept_conflict(self.b.address)
        self.wait(2 * OUTBOX_RETRY_INTERVAL)
        self.assertEqual([p.payload for p in self.a.inbox], [b"new module"])


class TestReplay(AuthCase):
    def test_captured_beacon_does_not_keep_a_dead_node_alive(self):
        a, b = self.node(1), self.node(2)
        self.wait(2 * BEACON_INTERVAL)
        beacon = [f for f in self.captured if Packet.decode(f).src == b.address][-1]
        self.plc.detach(b.id)
        for _ in range(20):
            self.plc.transmit(self.sim, "mallory", beacon)
            self.wait(100)
        self.assertIsNone(a.router.path_to(b.address))

    def test_captured_emergency_is_not_raised_again(self):
        a, b = self.node(1), self.node(2)
        self.wait(SETTLED)
        b.broadcast(b"fire")
        self.wait(30)
        frame = next(f for f in self.captured if Packet.decode(f).type == MessageType.BROADCAST)
        a._broadcasts.clear()  # forgetting which copies it repeated must not matter
        self.plc.transmit(self.sim, "mallory", frame)
        self.wait(30)
        self.assertEqual(len(a.inbox), 1)

    def test_nor_after_a_reboot(self):
        a, b = self.node(1), self.node(2)
        self.wait(SETTLED)
        b.broadcast(b"fire")
        self.wait(SAVE_INTERVAL)
        frame = next(f for f in self.captured if Packet.decode(f).type == MessageType.BROADCAST)
        self.plc.detach(a.id)
        rebooted = self.node(1, store=a.store)
        self.plc.transmit(self.sim, "mallory", frame)
        self.wait(30)
        self.assertEqual(rebooted.inbox, [])
        self.assertEqual(rebooted.store.pins[b.address], b.auth.public_key)

    def test_rebooted_sender_is_not_taken_for_a_replay(self):
        a, b = self.node(1), self.node(2)
        self.wait(SETTLED)
        for _ in range(5):
            b.send_message(a.address, b"before", signed=True)
            self.wait(3)
        self.plc.detach(b.id)
        rebooted = self.node(2, store=b.store)
        self.assertGreaterEqual(rebooted._seq, b._seq)
        rebooted.send_message(a.address, b"after", signed=True)
        self.wait(40)
        self.assertEqual(a.inbox[-1].payload, b"after")

    def test_message_stored_for_six_days_still_arrives_once(self):
        """Its number is thousands behind by then: far outside the window
        that protects beacons, which is why messages do not use it."""
        a, b = self.node(1), self.node(2)
        self.wait(SETTLED)
        self.plc.block(a.id, b.id)
        b.send_message(a.address, b"patience", signed=True)
        b._seq += 2 * REPLAY_WINDOW  # six days of beacons
        self.wait(5)
        self.plc.unblock(a.id, b.id)
        b.router._announce(b.router.interfaces[0])
        self.wait(2)
        self.assertEqual(a.inbox, [])
        self.wait(3 * OUTBOX_RETRY_INTERVAL)
        self.assertEqual([p.payload for p in a.inbox], [b"patience"])
        self.assertEqual(b.outbox, [])


class TestFreshness(unittest.TestCase):
    def setUp(self):
        self.auth = Authenticator(_addr(1), Store(secret=bytes(32)))

    def check(self, seq, now=None):
        pkt = Packet(src=_addr(2), dst=_addr(1), seq=seq, type=MessageType.MSG)
        fresh = self.auth.freshness(pkt)
        return fresh if now is None else self.auth.message_freshness(pkt, now)

    def test_window(self):
        NEW, DUP, OLD = Freshness.NEW, Freshness.DUPLICATE, Freshness.OLD
        base = 10_000
        for seq, expected in [
            (base, NEW), (base, DUP), (base - 1, NEW), (base - 1, DUP), (base + 5, NEW), (base, DUP), (base + 4, NEW),
            (base + 5 - REPLAY_WINDOW, OLD), (base + 6 - REPLAY_WINDOW, NEW),
            (base + 5000, NEW), (base + 5, OLD), (base + 4999, NEW),
        ]:
            self.assertIs(self.check(seq), expected, seq)

    def test_late_messages_are_accepted_once_until_nobody_could_still_be_sending_them(self):
        day = 24 * 3600.0
        self.check(100, now=0)
        self.check(50_000, now=1.5 * day)
        self.assertIs(self.check(90, now=6 * day), Freshness.NEW)
        self.assertIs(self.check(90, now=6 * day), Freshness.DUPLICATE)
        self.assertIs(self.check(91, now=MESSAGE_LIFETIME + day), Freshness.OLD)  # numbered below what day 0 had seen
        self.assertIs(self.check(49_000, now=MESSAGE_LIFETIME + day), Freshness.NEW)

    def test_memory_of_messages_is_bounded_by_their_lifetime(self):
        for i in range(3000):
            self.check(i, now=i * 3600.0)
        self.assertLess(len(self.auth._sources[_addr(2)].messages), 24 * 10)


if __name__ == "__main__":
    unittest.main()
