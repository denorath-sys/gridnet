# SPDX-License-Identifier: GPL-3.0-only
import copy
import random
import struct
import unittest

from gridnet_sim import ed25519
from gridnet_sim.address import BROADCAST, Address
from gridnet_sim.auth import ACQUAINTANCE_TICK, MAX_CONFLICTS, MESSAGE_LIFETIME_HOURS, REPLAY_WINDOW, Authenticator, Freshness, Store, Trust
from gridnet_sim.medium import Medium
from gridnet_sim.node import HOLD_PER_SOURCE, MAX_HELD, MAX_QUESTIONS, MAX_RECENT, OUTBOX_RETRY_INTERVAL, Node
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
        self.assertLessEqual(len(a._held), MAX_HELD)
        self.assertLessEqual(len(a._questions), MAX_QUESTIONS)
        self.assertLessEqual(len(a._recent), MAX_RECENT)
        for src in {h[1].src for h in a._held}:
            self.assertLessEqual(sum(h[1].src == src for h in a._held), HOLD_PER_SOURCE)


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
        # It is carried further all the same: she may have a new Terminal, and we are not the one to know.
        self.assertGreater(len(self.heard(MessageType.BROADCAST)), 0)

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

    def test_message_or_code_that_is_not_sealed(self):
        """There is no such thing as a MSG in the clear any more, so nobody
        can pass one off as b's."""
        for msg_type in (MessageType.MSG, MessageType.APP_DATA):
            for payload in (b"", b"hi, it's b", bytes(40)):
                self.inject(self.forged(self.b.address, msg_type, payload, dst=self.a.address))
                self.inject(self.forged(self.b.address, msg_type, payload, dst=self.a.address), EVIL)
        self.assertEqual(self.a.inbox, [])

    def test_faked_acknowledgement(self):
        """'Help' must not look delivered because someone said so."""
        self.plc.detach(self.b.id)
        for signed in (False, True):
            msg = self.a.send_message(self.b.address, b"help", signed=signed)
            self.wait(2)
            for payload in (struct.pack(">I", msg.seq), struct.pack(">I", msg.seq) + bytes(16)):
                ack = self.forged(self.b.address, MessageType.ACK, payload, dst=self.a.address)
                self.inject(ack)
                self.inject(ack, EVIL)
        self.assertEqual(len(self.a.outbox), 2)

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
        self.a.auth.accept_conflict(self.b.address, self.a.auth.conflicts[self.b.address])
        self.wait(2 * OUTBOX_RETRY_INTERVAL)
        self.assertEqual([p.payload for p in self.a.inbox], [b"new module"])


class TestRelaying(AuthCase):
    def test_relay_does_not_decide_for_others_whose_key_is_right(self):
        """The bridge pinned a different key for a than c did. It carries what
        a signs anyway, but as a stranger's."""
        right = Medium("right", bitrate_bps=2400, rng=random.Random(2))
        a, bridge, c = self.node(1), self.node(2, wifi_medium=right), Node(self.sim, _addr(3), plc_medium=right)
        self.wait(2 * SETTLED)
        bridge.store.pins[a.address] = ed25519.public_key(EVIL)
        a.send_message(c.address, b"hi", signed=True)
        self.wait(6 * OUTBOX_RETRY_INTERVAL)
        self.assertEqual([p.payload for p in c.inbox], [b"hi"])
        self.assertIn(a.address, bridge.auth.conflicts)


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
        a._recent.clear()  # forgetting which copies it repeated must not matter
        self.plc.transmit(self.sim, "mallory", frame)
        self.wait(30)
        self.assertEqual(len(a.inbox), 1)

    def test_nor_after_a_reboot(self):
        a, b = self.node(1), self.node(2)
        self.wait(SETTLED)
        b.broadcast(b"fire")
        self.wait(ACQUAINTANCE_TICK)
        frame = next(f for f in self.captured if Packet.decode(f).type == MessageType.BROADCAST)
        self.plc.detach(a.id)
        rebooted = self.node(1, store=a.store)
        self.plc.transmit(self.sim, "mallory", frame)
        self.wait(30)
        self.assertEqual(rebooted.inbox, [])
        self.assertEqual(rebooted.store.pins[b.address], b.auth.public_key)

    def test_recorded_message_is_not_shown_again_after_a_reboot(self):
        a, b = self.node(1), self.node(2)
        self.wait(SETTLED)
        b.send_message(a.address, b"meet me at noon")
        self.wait(5)
        self.assertEqual(len(a.inbox), 1)
        frame = next(f for f in self.captured if Packet.decode(f).type == MessageType.MSG)
        for days in (0, 2, 8):
            self.wait(days * 24 * 3600)
            self.plc.detach(a.id)
            a = self.node(1, store=copy.deepcopy(a.store))
            self.wait(30)
            self.plc.transmit(self.sim, "mallory", frame)
            self.wait(30)
            self.assertEqual(a.inbox, [], days)

    def test_message_is_not_acknowledged_before_it_is_safe(self):
        """However often the power fails while it is being written down."""
        a, b = self.node(1), self.node(2)
        self.wait(SETTLED)
        attempts = []
        a.keep = lambda pkt, trust: attempts.append(pkt)
        b.send_message(a.address, b"the bridge is out")
        self.wait(5)
        for reboots in (1, 2):
            self.assertEqual((len(attempts), len(b.outbox)), (reboots, 1))
            self.plc.detach(a.id)
            a = self.node(1, store=copy.deepcopy(a.store))
            if reboots == 1:
                a.keep = lambda pkt, trust: attempts.append(pkt)
            self.wait(OUTBOX_RETRY_INTERVAL + 5)
        self.assertEqual([p.payload for p in a.inbox], [b"the bridge is out"])
        self.assertEqual(b.outbox, [])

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
        self.auth = Authenticator(_addr(1), Store(secret=bytes(32), pins={_addr(2): bytes(32)}))

    def check(self, seq, message=False):
        pkt = Packet(src=_addr(2), dst=_addr(1), seq=seq, type=MessageType.MSG)
        fresh = self.auth.freshness(pkt)
        if message:
            fresh = self.auth.message_freshness(pkt)
            if fresh is Freshness.NEW:
                self.auth.message_kept(pkt)
        return fresh

    def test_window(self):
        NEW, DUP, OLD = Freshness.NEW, Freshness.DUPLICATE, Freshness.OLD
        base = 10_000
        for seq, expected in [
            (base, NEW), (base, DUP), (base - 1, NEW), (base - 1, DUP), (base + 5, NEW), (base, DUP), (base + 4, NEW),
            (base + 5 - REPLAY_WINDOW, OLD), (base + 6 - REPLAY_WINDOW, NEW),
            (base + 5000, NEW), (base + 5, OLD), (base + 4999, NEW),
        ]:
            self.assertIs(self.check(seq), expected, seq)

    def hours(self, count):
        for _ in range(count):
            self.auth.tick()

    def test_late_messages_are_accepted_once_until_nobody_could_still_be_sending_them(self):
        week = MESSAGE_LIFETIME_HOURS
        NEW, DUP, OLD = Freshness.NEW, Freshness.DUPLICATE, Freshness.OLD
        self.check(100)
        self.hours(week - 1)  # until here it could have been sent just now
        self.check(50_000)
        self.hours(week)
        self.assertIs(self.check(90, message=True), NEW)
        self.assertIs(self.check(90, message=True), DUP)
        self.hours(1)
        self.assertIs(self.check(91, message=True), OLD)  # numbered below what we had seen a week ago
        self.assertIs(self.check(90, message=True), OLD)
        self.assertIs(self.check(50_001, message=True), NEW)

    def test_memory_of_messages_is_bounded_by_their_lifetime(self):
        for i in range(1, 3000):
            self.check(i, message=True)
            self.hours(1)
        self.assertLessEqual(len(self.auth._sources[_addr(2)].messages), 2 * MESSAGE_LIFETIME_HOURS)

    def test_conflicts_are_bounded(self):
        for unit in range(2, 40):
            secret = bytes([unit]) * 32
            self.auth.store.pins[_addr(unit)] = bytes(32)
            pkt = Packet(src=_addr(unit), dst=BROADCAST, seq=1, type=MessageType.IDENT, payload=ed25519.public_key(secret))
            self.assertIsNone(self.auth.judge(pkt.with_signature(ed25519.sign(secret, pkt.signed_content()))))
        self.assertEqual(list(self.auth.conflicts), [_addr(unit) for unit in range(40 - MAX_CONFLICTS, 40)])


class TestSealing(AuthCase):
    def setUp(self):
        super().setUp()
        self.a, self.b = self.node(1), self.node(2)
        self.wait(SETTLED)
        self.captured.clear()

    def test_nothing_on_the_wire_can_be_read(self):
        for msg_type in (MessageType.MSG, MessageType.APP_DATA):
            self.a.send_message(self.b.address, b"the key is under the mat", msg_type)
            self.wait(5)
        self.assertEqual([p.payload for p in self.b.inbox], [b"the key is under the mat"] * 2)
        self.assertEqual(self.a.outbox, [])
        self.assertGreaterEqual(len(self.captured), 4)
        self.assertFalse(any(b"mat" in f for f in self.captured))

    def test_sender_is_proven_without_a_signature(self):
        pkt = self.a.send_message(self.b.address, b"hi")
        self.wait(5)
        self.assertEqual(self.heard(MessageType.MSG)[0].signature, b"")
        self.assertIs(self.b.trust[pkt.key()], Trust.PINNED)

    def test_same_text_twice_looks_different(self):
        for _ in range(2):
            self.a.send_message(self.b.address, b"yes")
            self.wait(5)
        one, two = (p.payload for p in self.heard(MessageType.MSG))
        self.assertNotEqual(one, two)

    def test_never_in_the_clear_to_a_stranger(self):
        """Nothing goes out but the question, however long that takes."""
        self.a.send_message(_addr(77), b"for your eyes only")
        self.wait(10 * OUTBOX_RETRY_INTERVAL)
        self.assertEqual(self.heard(MessageType.MSG), [])
        self.assertGreater(len(self.heard(MessageType.IDENT_REQ)), 5)
        late = self.node(77)
        self.wait(2 * SETTLED)
        self.assertEqual([p.payload for p in late.inbox], [b"for your eyes only"])

    def test_first_message_waits_for_the_keys_and_no_longer(self):
        self.a.store.pins.clear()
        self.b.store.pins.clear()
        self.a.send_message(self.b.address, b"pleased to meet you")
        self.wait(5)  # not the 30 s to the next retry
        self.assertEqual(len(self.b.inbox), 1)
        self.assertEqual(self.a.outbox, [])

    def test_only_one_of_several_messages_asks_for_the_key(self):
        for i in range(5):
            self.a.send_message(_addr(77), b"%d" % i)
        self.wait(OUTBOX_RETRY_INTERVAL - 1)
        self.assertEqual(len(self.heard(MessageType.IDENT_REQ)), 1)

    def test_our_own_questions_are_not_silenced_by_somebody_elses(self):
        """Mallory asks for the same key, addressed to nobody."""
        for _ in range(20):
            self.inject(Packet(src=_addr(66), dst=_addr(77), seq=1, type=MessageType.IDENT_REQ, next_hop=_addr(67)))
        self.captured.clear()
        self.a.send_message(_addr(77), b"hi")
        self.wait(2)
        self.assertEqual(len(self.heard(MessageType.IDENT_REQ)), 1)

    def test_altered_or_redirected(self):
        self.plc.detach(self.b.id)
        self.a.send_message(self.b.address, b"pay 10", signed=False)
        self.wait(5)
        real = self.heard(MessageType.MSG)[0]
        self.plc.attach(self.b.id, lambda frame: self.b._on_receive_raw(frame, self.plc))
        flipped = bytes([real.payload[4] ^ 9])
        for change in (
            {"payload": real.payload[:4] + flipped + real.payload[5:]}, {"seq": real.seq + 50},
            {"type": MessageType.APP_DATA}, {"src": _addr(3)}, {"payload": real.payload[:15]},
        ):
            self.inject(Packet(**{**real.__dict__, **change}))
        self.assertEqual(self.b.inbox, [])
        self.inject(real)
        self.assertEqual([p.payload for p in self.b.inbox], [b"pay 10"])

    def test_signature_cannot_be_peeled_off(self):
        self.plc.detach(self.b.id)
        self.a.send_message(self.b.address, b"hi", signed=True)
        self.wait(5)
        real = self.heard(MessageType.MSG)[0]
        self.b._on_receive_raw(real.with_signature(b"").encode(), self.plc)
        self.assertEqual(self.b.inbox, [])

    def test_replayed_message_is_shown_once_even_much_later(self):
        self.a.send_message(self.b.address, b"open the door")
        self.wait(5)
        frame = next(f for f in self.captured if Packet.decode(f).type == MessageType.MSG)
        for _ in range(3):
            self.wait(3600)
            self.plc.transmit(self.sim, "mallory", frame)
        self.wait(5)
        self.assertEqual(len(self.b.inbox), 1)

    def test_nonces_are_never_used_twice(self):
        """Across retries, both directions and a reboot: twice the same nonce
        with different text would give both texts away."""
        used = {}

        def check(node):
            seal = node.auth.seal

            def checked(pkt, signed=False):
                nonce, _ = node.auth._sealing_context(pkt, signed)
                self.assertEqual(used.setdefault(nonce, pkt.payload), pkt.payload)
                return seal(pkt, signed)

            node.auth.seal = checked

        check(self.a)
        check(self.b)
        for i in range(5):
            self.a.send_message(self.b.address, b"a%d" % i)
            self.b.send_message(self.a.address, b"b%d" % i)
            self.wait(35)
        self.plc.detach(self.a.id)
        rebooted = self.node(1, store=self.a.store)
        check(rebooted)
        for i in range(5):
            rebooted.send_message(self.b.address, b"after %d" % i)
            self.wait(35)
        self.assertEqual(len(self.b.inbox), 10)
        self.assertGreaterEqual(len(used), 30)

    def test_longest_message(self):
        for signed, limit in ((False, 214), (True, 150)):
            self.a.send_message(self.b.address, bytes(limit), signed=signed)
            self.wait(5)
            with self.assertRaises(ValueError):
                self.a.send_message(self.b.address, bytes(limit + 1), signed=signed)
        self.assertEqual(len(self.b.inbox), 2)
        self.assertEqual(max(map(len, self.captured)), 4 + 251)  # what the modem can take

    def test_distant_friend_with_a_new_key_is_a_conflict_not_a_silence(self):
        """b, two hops away, has had its module replaced. Its IDENT at boot
        does not reach a, whose messages to it nobody can open any more."""
        right = Medium("right", bitrate_bps=2400, rng=random.Random(2))
        self.node(3, wifi_medium=right)
        old = Node(self.sim, _addr(4), plc_medium=right)
        self.wait(2 * SETTLED)
        self.a.send_message(old.address, b"one")
        self.wait(200)
        self.assertEqual(len(old.inbox), 1)
        right.detach(old.id)
        new = Node(self.sim, _addr(4), plc_medium=right, station="new", store=Store(secret=b"\x04" * 32))
        self.wait(SETTLED)
        self.a.send_message(new.address, b"two")
        self.wait(300)
        self.assertEqual(new.inbox, [])
        self.assertEqual(self.a.auth.conflicts[new.address], new.auth.public_key)
        self.a.auth.accept_conflict(new.address, new.auth.public_key)
        self.wait(200)
        self.assertEqual([p.payload for p in new.inbox], [b"two"])
        self.assertEqual(self.a.outbox, [])


if __name__ == "__main__":
    unittest.main()
