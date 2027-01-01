# SPDX-License-Identifier: GPL-3.0-only
"""Holds firmware/src/auth to the simulator's Authenticator: the same packets
get the same verdict, and afterwards both remember the same. Their cryptography
is not the same code: Monocypher here, OpenSSL or plain Python there."""

import copy
import ctypes
import random
import unittest
from dataclasses import replace

from c_auth import CAuth
from test_against_simulator import c_addr, lib

from gridnet_sim import ed25519
from gridnet_sim.address import BROADCAST, Address
from gridnet_sim.auth import MAX_PINS, MAX_REMEMBERED, Authenticator, Freshness, Store, Trust
from gridnet_sim.packet import MAX_PAYLOAD, MAX_SIGNED_PAYLOAD, SEALED_TYPES, MessageType, Packet

ME = Address(1, 1, 1, 1)
SECRET = bytes(range(32))
# Points of small order, and encodings with y >= p: keys nobody honest has.
ODD_KEYS = [bytes.fromhex(k) for k in (
    "0100000000000000000000000000000000000000000000000000000000000000",
    "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
    "0000000000000000000000000000000000000000000000000000000000000000",
    "0000000000000000000000000000000000000000000000000000000000000080",
    "26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc05",
    "c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac037a",
    "0200000000000000000000000000000000000000000000000000000000000000",
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff",
)]


class Pair:
    def __init__(self, test):
        self.test = test
        self.py, self.c = Authenticator(ME, Store(secret=SECRET)), CAuth(ME, Store(secret=SECRET))

    def both(self, ask):
        results = ask(self.py), ask(self.c)
        self.test.assertEqual(results[1], results[0])
        return results[0]

    def compare(self):
        py, c = self.py, self.c
        records = {Address(*rec.addr.b): (slot, rec) for slot, rec in c._records()}
        self.test.assertEqual({a: bytes(rec.key) for a, (_, rec) in records.items()}, py.store.pins)
        self.test.assertEqual({a: rec.hours for a, (_, rec) in records.items() if rec.hours}, py.store.hours)
        self.test.assertEqual(list(c.conflicts.items()), list(py.conflicts.items()))
        self.test.assertEqual(c.store.week_hours, py.store.week_hours)
        self.test.assertEqual(
            {a: (rec.highest, rec.floor, rec.mark, set(c._numbers(slot))) for a, (slot, rec) in records.items()
             if rec.seen},
            {a: (s.highest, s.floor, s.mark, s.messages) for a, s in py._sources.items()})

    def receive(self, pkt):
        """What a node asks about a packet."""
        if pkt.src == ME:
            return self.both(lambda a: a.impersonates_us(pkt))
        trust = self.both(lambda a: a.judge(pkt))
        if trust in (Trust.FIRST_CONTACT, Trust.PINNED):
            self.both(lambda a: a.freshness(pkt))
            if pkt.type in SEALED_TYPES and pkt.dst == ME:
                fresh = self.both(lambda a: a.message_freshness(pkt))
                if fresh is Freshness.NEW:
                    self.both(lambda a: a.message_kept(pkt))
                self.both(lambda a: a.open(pkt))
                return trust, fresh
        return trust

    def reboot(self):
        old = copy.deepcopy(self.py.store)
        order = [addr for addr in self.c.store.pins]
        old.pins = {addr: old.pins[addr] for addr in order}  # which stranger goes first is not kept
        self.py, self.c = Authenticator(ME, old), CAuth(ME, copy.deepcopy(self.c.store))


class Somebody(Authenticator):
    def __init__(self, rng, address):
        super().__init__(address, Store(secret=rng.randbytes(32)))
        self.store.pins[ME] = ed25519.public_key(SECRET)
        self.seq = rng.choice([1, 1, 5000])


class TestTogether(unittest.TestCase):
    def some_packet(self, r, people, sender):
        kind = r.choice([MessageType.MSG] * 5 + [MessageType.IDENT] * 2 + list(MessageType))
        dst = ME if kind in SEALED_TYPES or r.random() < 0.3 else r.choice([BROADCAST, BROADCAST, people[0].address])
        sender.seq += r.choice([1, 1, 1, 2, 40, 300]) if r.random() < 0.9 else 1
        seq = max(1, sender.seq - r.choice([0, 0, 0, 1, 2, 200, 255, 256, 700, 5000]))
        body = r.randbytes(r.choice([0, 4, 20, 100]))
        if kind in (MessageType.IDENT, MessageType.BROADCAST):
            body = sender.public_key + (body if kind == MessageType.BROADCAST else b"")
        src = sender.address if r.random() < 0.98 else ME
        pkt = Packet(src=src, dst=dst, seq=seq, type=kind, payload=body, relayed=r.random() < 0.3)
        signed = r.random() < 0.6
        if kind in SEALED_TYPES or (kind == MessageType.ACK and r.random() < 0.7):
            pkt = sender.seal(pkt, signed) or pkt
        elif signed or kind in (MessageType.IDENT, MessageType.BROADCAST, MessageType.BEACON):
            pkt = sender.sign(pkt)
        if r.random() < 0.08:  # damaged on purpose
            field = r.choice(["payload", "signature", "seq", "dst", "type"])
            if field in ("payload", "signature") and getattr(pkt, field):
                data = bytearray(getattr(pkt, field))
                data[r.randrange(len(data))] ^= 1 << r.randrange(8)
                pkt = replace(pkt, **{field: bytes(data)})
            elif field == "seq":
                pkt = replace(pkt, seq=pkt.seq + 1)
            elif field == "dst":
                pkt = replace(pkt, dst=ME)
            elif len(pkt.payload) <= MAX_SIGNED_PAYLOAD:
                pkt = replace(pkt, signature=b"" if pkt.signature else bytes(64))
        return pkt

    def scenario(self, seed, count, steps, tick=0.05, reboot=0.0, compare=1):
        r, pair = random.Random(seed), Pair(self)
        people = [Somebody(r, Address(1, 1, 2 + i // 250, 1 + i % 250)) for i in range(count)]
        impostors = [Somebody(r, p.address) for p in people[:12]]
        heard, seen = [], set()
        for step in range(steps):
            action = r.random()
            if action < tick:
                for _ in range(r.choice([1, 1, 3, 30, 170])):
                    pair.both(lambda a: a.tick())
            elif action < tick + reboot:
                pair.reboot()
            elif action < tick + reboot + 0.01 and pair.py.conflicts:
                addr, key = r.choice(list(pair.py.conflicts.items()))
                pair.both(lambda a: a.accept_conflict(addr, key))
            elif r.random() < 0.01:
                other = r.choice(people + impostors)
                pair.both(lambda a: a.meet(other.address, other.public_key))
            elif action < 0.3 and heard:
                seen.add(pair.receive(r.choice(heard)))
            else:
                heard.append(self.some_packet(r, people, r.choice(people if r.random() < 0.9 else impostors)))
                seen.add(pair.receive(heard[-1]))
            if step % compare == 0:
                pair.compare()
        pair.compare()
        return pair, seen

    def test_few_people(self):
        seen = set()
        for seed in range(12):
            seen |= self.scenario(seed, 10, 500, reboot=0.02)[1]
        for expected in (None, False, True, Trust.UNSIGNED, Trust.UNKNOWN, Trust.FIRST_CONTACT, Trust.PINNED,
                         *((Trust.PINNED, f) for f in (Freshness.NEW, Freshness.DUPLICATE, Freshness.OLD))):
            self.assertIn(expected, seen)

    def test_more_people_than_keys_fit(self):
        for seed in range(100, 102):
            pair, _ = self.scenario(seed, 600, 3000, tick=0.02, compare=50)
            self.assertEqual(len(pair.py.store.pins), MAX_PINS)

    def test_more_messages_than_numbers_fit(self):
        r, pair = random.Random(3), Pair(self)
        people = [Somebody(r, Address(1, 1, 2, i)) for i in range(1, 7)]
        for p in people:
            pair.receive(p.sign(Packet(src=p.address, dst=BROADCAST, seq=1, type=MessageType.IDENT, payload=p.public_key)))
        for p in people[:3]:
            pair.py.store.hours[p.address] = pair.c.store.hours[p.address] = 24
        put_off = False
        for step in range(3 * MAX_REMEMBERED):
            p = r.choice(people[:1] * 4 + people[:3] if step < MAX_REMEMBERED else people)
            p.seq += 1
            seq = p.seq if r.random() < 0.8 else r.randint(1, p.seq)
            sealed = p.seal(Packet(src=p.address, dst=ME, seq=seq, type=MessageType.MSG))
            while pair.receive(sealed) == (Trust.PINNED, Freshness.LATER):
                put_off = True
                pair.both(lambda a: a.tick())
            if step % 100 == 0:
                pair.compare()
        pair.compare()
        self.assertTrue(put_off)
        self.assertEqual(sum(len(s.messages) for s in pair.c._sources.values()), MAX_REMEMBERED)

    def test_what_is_in_flash_is_what_is_remembered(self):
        """After every hour, a reboot changes nothing that matters."""
        pair, _ = self.scenario(7, 10, 800)
        pair.both(lambda a: a.tick())
        before = {a: (s.highest, s.floor, s.mark, s.messages) for a, s in pair.c._sources.items()}
        pins, hours = dict(pair.c.store.pins), dict(pair.c.store.hours)
        pair.reboot()
        self.assertEqual({a: (s.highest, s.floor, s.mark, s.messages) for a, s in pair.c._sources.items()}, before)
        self.assertEqual((dict(pair.c.store.pins), dict(pair.c.store.hours)), (pins, hours))


class TestFlash(unittest.TestCase):
    """What the firmware does and the simulator does not: it writes a peer only
    when something changed, and not whenever a stranger wants it to."""

    def setUp(self):
        self.r = random.Random(9)
        self.c = CAuth(ME, Store(secret=SECRET))
        self.writes = []
        store = self.c._store_peer
        self.c._callbacks.store_peer = type(self.c._callbacks.store_peer)(
            lambda *args: (self.writes.append(args[1]), store(*args))[1])
        # gn_auth_init() copied the callbacks, so start again with these.
        lib.gn_auth_init(self.c._a, c_addr(ME), SECRET, ctypes.byref(self.c._callbacks))

    def meet(self, unit):
        p = Somebody(self.r, Address(1, 1, 2 + unit // 250, 1 + unit % 250))
        self.c.judge(p.sign(Packet(src=p.address, dst=BROADCAST, seq=1, type=MessageType.IDENT, payload=p.public_key)))
        return p

    def beacon(self, p, seq):
        pkt = Packet(src=p.address, dst=BROADCAST, seq=seq, type=MessageType.BEACON)
        return self.c.freshness(pkt)

    def message(self, p, seq):
        pkt = Packet(src=p.address, dst=ME, seq=seq, type=MessageType.MSG)
        while (fresh := self.c.message_freshness(pkt)) is Freshness.LATER:
            self.c.tick()
        if fresh is Freshness.NEW:
            self.c.message_kept(pkt)
        return fresh

    def test_ever_new_keys_do_not_wear_it_out(self):
        for unit in range(100):
            self.meet(unit)
        self.assertEqual(len(self.writes), 32)
        self.c.tick()
        self.assertEqual(sorted(self.writes), sorted([*range(32), *range(32, 100)]))
        for unit in range(100, 150):
            self.meet(unit)
        self.assertEqual(len(self.writes), 132)

    def test_nothing_new_is_not_written(self):
        p = self.meet(1)
        self.c.store.hours[p.address] = 24
        self.beacon(p, 5)
        self.c.tick()
        self.writes.clear()
        self.c.tick()
        self.assertEqual(self.writes, [])
        self.beacon(p, 6)
        self.c.tick()
        self.assertEqual(len(self.writes), 1)
        self.assertEqual(CAuth(ME, copy.deepcopy(self.c.store))._sources[p.address].highest, 6)

    def test_what_overflowed_stays_refused_after_a_reboot(self):
        p = self.meet(1)
        self.c.store.hours[p.address] = 24
        self.beacon(p, 5000)
        self.c.tick()
        for seq in range(1, MAX_REMEMBERED + 11):
            self.assertIs(self.message(p, seq), Freshness.NEW)
        self.c.tick()
        self.assertEqual([len(seqs) for _, seqs in self.c.flash.values()], [MAX_REMEMBERED])
        for hour in (0, 1):
            self.c = CAuth(ME, copy.deepcopy(self.c.store))
            self.assertIs(self.message(p, 3), Freshness.OLD, hour)
            self.assertIs(self.message(p, MAX_REMEMBERED + 5), Freshness.DUPLICATE)
            self.c.tick()

    def test_user_is_asked_once_for_each_key(self):
        self.meet(1)
        for key in (1, 2):
            impostor = Somebody(self.r, Address(1, 1, 2, 2))
            pkt = impostor.sign(Packet(src=impostor.address, dst=BROADCAST, seq=1, type=MessageType.IDENT,
                                       payload=impostor.public_key))
            for _ in range(3):
                self.assertIsNone(self.c.judge(pkt))
            self.assertEqual(len(self.c.shown), key)


class TestCryptography(unittest.TestCase):
    def setUp(self):
        self.r = random.Random(5)
        self.pair = Pair(self)
        self.peer = Somebody(self.r, Address(1, 1, 2, 2))
        for a in (self.pair.py, self.pair.c):
            a.store.pins[self.peer.address] = self.peer.public_key

    def some(self, size, **fields):
        return Packet(**{**dict(src=ME, dst=self.peer.address, seq=self.r.getrandbits(32), type=MessageType.MSG,
                                payload=self.r.randbytes(size)), **fields})

    def test_every_length(self):
        for size in range(MAX_SIGNED_PAYLOAD + 1):
            self.pair.both(lambda a: a.sign(self.some(size, seq=1, payload=bytes(size))))
        for size in range(MAX_PAYLOAD - 16 + 1):
            pkt = self.some(size)
            for signed in (False, True)[:1 + (size <= MAX_SIGNED_PAYLOAD - 16)]:
                sealed = self.pair.both(lambda a: a.seal(pkt, signed))
                self.assertEqual(self.peer.open(sealed), pkt.payload)
                back = self.peer.seal(replace(pkt, src=self.peer.address, dst=ME), signed)
                self.assertEqual(self.pair.both(lambda a: a.open(back)), pkt.payload)

    def test_every_damaged_byte_is_noticed(self):
        pkt = Packet(src=self.peer.address, dst=ME, seq=77, type=MessageType.APP_DATA, payload=b"0123456789" * 3)
        sealed = self.peer.seal(pkt, signed=True)
        self.assertIs(self.pair.both(lambda a: a.judge(sealed)), Trust.PINNED)
        for field in ("payload", "signature"):
            for at in range(len(getattr(sealed, field))):
                data = bytearray(getattr(sealed, field))
                data[at] ^= 1 << self.r.randrange(8)
                self.assertIsNone(self.pair.both(lambda a: a.judge(replace(sealed, **{field: bytes(data)}))))
        for change in (dict(seq=78), dict(type=MessageType.MSG), dict(signature=b"")):
            self.assertIsNone(self.pair.both(lambda a: a.judge(replace(sealed, **change))))
            self.assertIsNone(self.pair.both(lambda a: a.open(replace(sealed, **change)))
                              if "signature" in change else None)

    def test_vectors_of_rfc_8032(self):
        for secret, public in (
            ("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
             "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"),
            ("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
             "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c"),
        ):
            self.assertEqual(CAuth(ME, Store(secret=bytes.fromhex(secret))).public_key.hex(), public)

    def test_keys_that_are_cut_short(self):
        stranger = Somebody(self.r, Address(1, 1, 2, 3))
        for sender in (self.peer, stranger):
            for kind in (MessageType.IDENT, MessageType.BROADCAST):
                for size in (0, 31):
                    for dst in (ME, BROADCAST, Address(9, 9, 9, 9)):
                        pkt = Packet(src=sender.address, dst=dst, seq=1, type=kind, payload=sender.public_key[:size])
                        self.pair.both(lambda a: a.judge(sender.sign(pkt)))
                        self.pair.both(lambda a: a.impersonates_us(sender.sign(pkt)))

    def test_keys_whose_secret_anybody_can_guess_are_refused(self):
        refused = 0
        for key in ODD_KEYS:
            for a in (self.pair.py, self.pair.c):
                a.store.pins[self.peer.address] = key
            refused += self.pair.both(lambda a: a.seal(self.some(5, seq=9, payload=b"hello"))) is None
        self.assertGreaterEqual(refused, 6)

    def test_a_signature_has_one_form(self):
        """S and S + L verify alike unless one is refused."""
        pkt = self.peer.sign(self.some(3, src=self.peer.address, dst=BROADCAST, type=MessageType.BEACON))
        s = int.from_bytes(pkt.signature[32:], "little") + ed25519._L
        twin = replace(pkt, signature=pkt.signature[:32] + s.to_bytes(32, "little"))
        self.assertIs(self.pair.both(lambda a: a.judge(pkt)), Trust.PINNED)
        self.assertIsNone(self.pair.both(lambda a: a.judge(twin)))


if __name__ == "__main__":
    unittest.main()
