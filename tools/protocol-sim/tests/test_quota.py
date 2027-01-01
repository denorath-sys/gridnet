# SPDX-License-Identifier: GPL-3.0-only
import hashlib
import random
import unittest
from dataclasses import replace

from gridnet_sim import ed25519, quota
from gridnet_sim.address import BROADCAST, Address
from gridnet_sim.auth import (
    ACQUAINTED_AFTER,
    MAX_PINS,
    MAX_REMEMBERED,
    MESSAGES_FROM_ACQUAINTANCE,
    MESSAGES_FROM_STRANGERS,
    Authenticator,
    Freshness,
    Store,
)
from gridnet_sim.medium import Medium
from gridnet_sim.node import Node
from gridnet_sim.packet import MessageType, Packet
from gridnet_sim.quota import MAX_ACCOUNTS, Allowance, Quotas
from gridnet_sim.routing import (
    MAX_ASKED,
    MAX_DESTINATIONS,
    MAX_STRANGE_NEIGHBOURS,
    MAX_STRANGE_ROUTES,
    pack_route_entries,
)
from gridnet_sim.simulator import Simulator

HOUR = 3600.0


def _addr(unit, building=1):
    return Address(1, 1, building, unit)


class TestAllowance(unittest.TestCase):
    def test_burst_then_rate(self):
        quotas, allowance = Quotas(), Allowance(burst=3, rate=0.1)
        self.assertEqual([quotas.spend("a", allowance, 1, 0) for _ in range(4)], [True, True, True, False])
        self.assertTrue(quotas.spend("b", allowance, 1, 0))
        self.assertFalse(quotas.spend("a", allowance, 1, 9))
        self.assertTrue(quotas.spend("a", allowance, 1, 10))
        self.assertEqual([quotas.spend("a", allowance, 1, 10**6) for _ in range(4)], [True, True, True, False])

    def test_accounts_are_bounded_and_forgetting_one_gives_away_little(self):
        quotas, allowance = Quotas(), Allowance(burst=3, rate=0.1)
        for i in range(MAX_ACCOUNTS):
            self.assertTrue(quotas.spend((False, "plc", _addr(i)), allowance, 3 if i else 1, 0))
        self.assertTrue(quotas.spend((False, "plc", _addr(200)), allowance, 1, 0))
        self.assertEqual(len(quotas._full_at), MAX_ACCOUNTS)
        for i in range(1, MAX_ACCOUNTS):  # who has used it up still has
            self.assertFalse(quotas.spend((False, "plc", _addr(i)), allowance, 1, 0))


class QuotaCase(unittest.TestCase):
    """bridge joins two segments; mallory sits on the near one."""

    def setUp(self):
        self.sim = Simulator()
        self.sim.log_events = False
        self.near = Medium("near", bitrate_bps=2400, rng=random.Random(1))
        self.far = Medium("far", bitrate_bps=2400, rng=random.Random(2))
        self.a = Node(self.sim, _addr(1), plc_medium=self.near)
        self.bridge = Node(self.sim, _addr(2), plc_medium=self.near, wifi_medium=self.far)
        self.c = Node(self.sim, _addr(3), plc_medium=self.far)
        self.near.attach("mallory", lambda frame: None)
        self.sim.run(1200)
        self.count = 0

    def acquaint(self, *nodes):
        for node in nodes:
            for addr in node.store.pins:
                node.store.hours[addr] = ACQUAINTED_AFTER

    def stranger(self, msg_type, payload=b"", key_first=False, **kwargs):
        """A signed packet from somebody nobody has ever heard of."""
        self.count += 1
        secret = hashlib.sha256(b"%d" % self.count).digest()
        if key_first:
            payload = ed25519.public_key(secret) + payload
        fields = dict(dst=BROADCAST, seq=1)
        fields.update(kwargs)
        pkt = Packet(src=Address(9, 9, self.count >> 8, self.count & 255), type=msg_type, payload=payload, **fields)
        return pkt.with_signature(ed25519.sign(secret, pkt.signed_content()))

    def flood(self, make, times, every=2.0):
        """Transmit make() `times` times; seconds of airtime that cost others,
        on (near, far)."""
        before, own = [sum(m.airtime_by_type.values()) for m in (self.near, self.far)], 0.0
        for _ in range(times):
            frame = make().encode()
            own += self.near.airtime(frame)
            self.near.transmit(self.sim, "mallory", frame)
            self.sim.run(self.sim.now + every)
        now = [sum(m.airtime_by_type.values()) for m in (self.near, self.far)]
        return now[0] - before[0] - own, now[1] - before[1]


class TestStrangers(QuotaCase):
    def test_broadcasts_under_ever_new_names_share_one_allowance(self):
        _, far = self.flood(lambda: self.stranger(MessageType.BROADCAST, b"spam" * 10, key_first=True), 100)
        # Two nodes repeat onto the far segment. Not `far`, which includes
        # the bridge announcing its new neighbours there.
        ceiling = 2 * (quota.BROADCAST_STRANGERS.burst + 200 * quota.BROADCAST_STRANGERS.rate)
        self.assertGreater(far, 0)
        self.assertLessEqual(self.far.airtime_by_type[MessageType.BROADCAST], ceiling)

    def test_they_do_not_cost_an_acquaintance_its_emergency(self):
        self.acquaint(self.a, self.bridge, self.c)
        self.flood(lambda: self.stranger(MessageType.BROADCAST, b"spam" * 10, key_first=True), 50)
        self.a.broadcast(b"fire")
        self.sim.run(self.sim.now + 60)
        self.assertIn(b"fire", [p.payload for p in self.c.inbox])

    def test_refused_broadcast_is_still_shown(self):
        """The allowance is for our airtime, not for the user's attention."""
        self.flood(lambda: self.stranger(MessageType.BROADCAST, b"spam" * 10, key_first=True), 20)
        self.assertEqual(len(self.bridge.inbox), 20)

    def test_forwarding_for_them(self):
        def packet():
            return self.stranger(MessageType.MSG, bytes(160), dst=self.c.address, next_hop=self.bridge.address)

        _, far = self.flood(packet, 200)
        ceiling = quota.RELAY_STRANGERS.burst + 400 * quota.RELAY_STRANGERS.rate
        self.assertLess(far, ceiling + 10)  # c asks who that was, and answers

    def test_unsigned_packets_share_one_whatever_name_is_on_them(self):
        """Otherwise borrowing twenty names would be worth twenty allowances."""
        names = [_addr(i, building=5) for i in range(20)]
        for name in names:
            self.bridge.store.pins[name] = bytes(32)
        self.acquaint(self.bridge)

        def packet():
            self.count += 1
            return Packet(src=names[self.count % 20], dst=_addr(200), seq=self.count, type=MessageType.MSG,
                          payload=bytes(160))

        _, far = self.flood(packet, 200)
        self.assertLess(far, quota.RELAY_UNSIGNED.burst + 400 * quota.RELAY_UNSIGNED.rate + 5)

    def test_acquaintance_gets_a_signed_message_through_all_that(self):
        self.acquaint(self.a, self.bridge, self.c)

        def noise():
            self.count += 1
            if self.count % 2:
                return self.stranger(MessageType.MSG, bytes(160), dst=_addr(200), next_hop=self.bridge.address)
            return Packet(src=self.a.address, dst=_addr(200), seq=self.count, type=MessageType.MSG, payload=bytes(160),
                          next_hop=BROADCAST)

        self.flood(noise, 300)
        self.a.send_message(self.c.address, b"signed", signed=True)
        self.sim.run(self.sim.now + 5)
        self.assertEqual([p.payload for p in self.c.inbox], [b"signed"])

    def test_questions_cannot_be_used_to_make_a_node_talk(self):
        for path in (MessageType.IDENT_REQ, MessageType.MSG):
            def packet():
                self.count += 1
                src = Address(9, 9, self.count >> 8, self.count & 255)
                if path == MessageType.IDENT_REQ:
                    return Packet(src=src, dst=self.a.address, seq=1, type=path, next_hop=self.a.address)
                return Packet(src=src, dst=src, seq=1, type=path, next_hop=self.a.address)

            near, _ = self.flood(packet, 100, every=6)
            self.assertLess(near, 7, path)

    def test_many_people_far_away_can_each_get_a_key(self):
        """One answer in earshot serves everyone; these need one each, and
        being told to wait five minutes costs them their messages."""
        answered = []
        self.a._send_routed = lambda pkt, **kw: answered.append(pkt.dst) or True
        askers = [_addr(i, building=7) for i in range(20)]
        for src in askers:
            ask = Packet(src=src, dst=self.a.address, seq=1, type=MessageType.IDENT_REQ, relayed=True)
            self.a._on_receive_raw(ask.encode(), self.near)
        self.assertEqual(answered, askers)

    def test_junk_signatures_do_not_make_everyone_ask(self):
        def packet():
            return Packet(src=self.stranger(MessageType.BEACON).src, dst=BROADCAST, seq=1, type=MessageType.BEACON,
                          signature=bytes(64))

        before = self.near.airtime_by_type.get(MessageType.IDENT_REQ, 0)
        self.flood(packet, 300)
        requests = (self.near.airtime_by_type[MessageType.IDENT_REQ] - before) / self.near.airtime(bytes(25))
        self.assertLessEqual(requests, 2 * (quota.IDENT_REQUESTS.burst + 600 * quota.IDENT_REQUESTS.rate))


class TestTables(QuotaCase):
    def test_bounded(self):
        self.acquaint(self.a)
        friends = set(self.a.store.pins)
        for _ in range(MAX_PINS + 50):
            self.a._on_receive_raw(self.stranger(MessageType.IDENT, key_first=True).encode(), self.near)
        self.assertEqual(len(self.a.store.pins), MAX_PINS)
        self.assertLessEqual(friends, set(self.a.store.pins))
        self.assertLessEqual(len(self.a.auth._sources), MAX_PINS)
        strange = [n for n in self.a.router.interfaces[0].neighbours if n not in friends]
        self.assertEqual(len(strange), MAX_STRANGE_NEIGHBOURS)

    def test_acquaintances_are_never_forgotten_for_a_newcomer(self):
        """A forgotten address belongs to whoever is heard under it next."""
        for i in range(MAX_PINS):
            self.a.store.pins.setdefault(Address(5, 5, i >> 8, i & 255), bytes(32))
            if len(self.a.store.pins) == MAX_PINS:
                break
        self.acquaint(self.a)
        before = dict(self.a.store.pins)
        self.a._on_receive_raw(self.stranger(MessageType.IDENT, key_first=True).encode(), self.near)
        self.assertEqual(self.a.store.pins, before)

    def test_a_stranger_changing_its_story_cannot_fill_memory(self):
        """Every route it announces and takes back leaves a lost destination
        behind, whose poison is repeated for 11 minutes."""
        router, iface = self.a.router, self.a.router.interfaces[0]
        self.a.attach_wifi(Medium("mesh", bitrate_bps=250_000, rng=random.Random(1), hop_cost=1))
        beacon = self.stranger(MessageType.BEACON)
        router.on_receive(beacon, self.near)
        most = 0
        for batch in range(40):
            for i in range(33):
                router._learn(Address(8, 8, batch, i), 5, beacon.src, iface)
            self.sim.run(self.sim.now + 31)  # long enough to be advertised on the mesh
            for i in range(33):
                router._unlearn(Address(8, 8, batch, i), beacon.src, iface)
            known = set(router.table).union(*(
                {*i.neighbours, *i.advertised, *i.withdrawn, *i.wanted, *i.pending, *i.answers} for i in router.interfaces))
            most = max(most, len(known))
            self.sim.run(self.sim.now + 31)
        self.assertEqual(most, MAX_DESTINATIONS)
        router._learn(_addr(77), 5, beacon.src, iface)
        self.assertIsNotNone(router.path_to(_addr(77)))

    def test_only_so_many_questions_are_remembered(self):
        for i in range(100):
            self.a.router.query(Address(8, 8, 8, i))
            self.a.router.refuse(Address(8, 8, 8, i), self.near)
        self.assertLessEqual(len(self.a.router._last_query), MAX_ASKED)
        self.assertLessEqual(len(self.a.router._last_refusal), MAX_ASKED)

    def test_a_stranger_cannot_fill_the_routing_table(self):
        self.acquaint(self.a)
        secret, src = b"\x01" * 32, _addr(9)
        self.a.store.pins[src] = ed25519.public_key(secret)
        for seq in range(1, 13):
            entries = [(Address(8, 8, seq, i), 1) for i in range(33)]
            pkt = Packet(src=src, dst=BROADCAST, seq=seq, type=MessageType.ROUTE, payload=pack_route_entries(entries))
            self.a._on_receive_raw(pkt.with_signature(ed25519.sign(secret, pkt.signed_content())).encode(), self.near)
        lies = [e for e in self.a.router.table.values() if e.next_hop == src]
        self.assertEqual(len(lies), MAX_STRANGE_ROUTES)
        self.a.router._learn(_addr(77), 4, self.bridge.address, self.a.router.interfaces[0])
        self.assertIsNotNone(self.a.router.path_to(_addr(77)))


def take(auth, pkt):
    """What a node does with a message, as many hours later as it takes."""
    while (fresh := auth.message_freshness(pkt)) is Freshness.LATER:
        auth.tick()
    if fresh is Freshness.NEW:
        auth.message_kept(pkt)
    return fresh


class TestMessages(unittest.TestCase):
    """Each one kept wears out the flash."""

    def setUp(self):
        self.friend = _addr(2)
        self.auth = Authenticator(_addr(1), Store(secret=bytes(32), pins={_addr(i): bytes(32) for i in range(2, 50)},
                                                  hours={self.friend: ACQUAINTED_AFTER}))
        self.seq = 0

    def takes(self, src):
        """How many it will have now."""
        for count in range(10_000):
            self.seq += 1
            pkt = Packet(src=src, dst=_addr(1), seq=self.seq, type=MessageType.MSG)
            self.auth.freshness(pkt)
            if self.auth.message_freshness(pkt) is Freshness.LATER:
                return count
            self.auth.message_kept(pkt)

    def test_strangers_share_and_an_acquaintance_has_its_own(self):
        self.assertEqual(self.takes(_addr(3)), MESSAGES_FROM_STRANGERS[0])
        self.assertEqual(self.takes(_addr(4)), 0)
        self.assertEqual(self.takes(self.friend), MESSAGES_FROM_ACQUAINTANCE[0])
        self.auth.tick()
        self.assertEqual(self.takes(_addr(4)), MESSAGES_FROM_STRANGERS[1])
        self.assertEqual(self.takes(self.friend), MESSAGES_FROM_ACQUAINTANCE[1])

    def test_one_that_was_put_off_is_new_later_and_one_that_was_kept_is_still_acknowledged(self):
        self.takes(_addr(3))
        kept = Packet(src=_addr(3), dst=_addr(1), seq=self.seq - 1, type=MessageType.MSG)
        put_off = replace(kept, seq=self.seq)
        self.assertIs(self.auth.message_freshness(kept), Freshness.DUPLICATE)
        self.assertIs(self.auth.message_freshness(put_off), Freshness.LATER)
        self.auth.tick()
        self.assertIs(self.auth.message_freshness(put_off), Freshness.NEW)


class TestAcquaintance(QuotaCase):
    def test_takes_a_day_of_being_heard_and_survives_a_reboot(self):
        self.sim.run((ACQUAINTED_AFTER - 1) * HOUR)
        self.assertFalse(self.a.auth.is_acquaintance(self.bridge.address))
        self.sim.run((ACQUAINTED_AFTER + 1) * HOUR)
        self.assertTrue(self.a.auth.is_acquaintance(self.bridge.address))
        self.assertTrue(Authenticator(self.a.address, self.a.store).is_acquaintance(self.bridge.address))

    def test_a_burst_of_packets_is_one_hour(self):
        for seq in range(1000, 1100):
            self.a.auth.freshness(Packet(src=self.bridge.address, dst=BROADCAST, seq=seq, type=MessageType.BEACON))
        for _ in range(3):
            self.a.auth.tick()  # and two in which it was silent
        self.assertEqual(self.a.store.hours[self.bridge.address], 1)

    def test_new_key_starts_over(self):
        self.acquaint(self.a)
        self.a.auth.accept_conflict(self.bridge.address, bytes(32))
        self.assertFalse(self.a.auth.is_acquaintance(self.bridge.address))

    def test_delivered_message_memory_is_bounded_and_still_refuses_replays(self):
        auth = Authenticator(_addr(1), Store(secret=bytes(32), pins={_addr(2): bytes(32)}))

        def check(seq):
            pkt = Packet(src=_addr(2), dst=_addr(1), seq=seq, type=MessageType.MSG)
            auth.freshness(pkt)
            return take(auth, pkt)

        for seq in range(1, 3 * MAX_REMEMBERED):
            self.assertIs(check(seq), Freshness.NEW)
        self.assertLessEqual(len(auth._sources[_addr(2)].messages), MAX_REMEMBERED)
        for seq in (1, MAX_REMEMBERED, 3 * MAX_REMEMBERED - 1):
            self.assertIsNot(check(seq), Freshness.NEW)

    def test_strangers_do_not_crowd_out_what_we_remember_of_acquaintances(self):
        friend = _addr(2)
        auth = Authenticator(_addr(1), Store(secret=bytes(32), pins={_addr(i): bytes(32) for i in range(2, 200)},
                                             hours={friend: ACQUAINTED_AFTER}))

        def check(src, seq):
            pkt = Packet(src=src, dst=_addr(1), seq=seq, type=MessageType.MSG)
            auth.freshness(pkt)
            return take(auth, pkt)

        for seq in range(1, 1000, 2):
            check(friend, seq)
        for seq in range(1, 20):
            for i in range(3, 200):
                check(_addr(i), seq)
        self.assertEqual(sum(len(s.messages) for s in auth._sources.values()), MAX_REMEMBERED)
        self.assertIs(check(friend, 2), Freshness.NEW)
        self.assertIs(check(friend, 1), Freshness.DUPLICATE)

    def test_hours_go_with_the_key(self):
        """They would count for whoever takes the address next."""
        self.a.auth.freshness(Packet(src=self.bridge.address, dst=BROADCAST, seq=9000, type=MessageType.BEACON))
        self.a.auth.accept_conflict(self.bridge.address, bytes(32))
        self.a.auth.tick()
        self.assertEqual(self.a.store.hours.get(self.bridge.address, 0), 0)


if __name__ == "__main__":
    unittest.main()
