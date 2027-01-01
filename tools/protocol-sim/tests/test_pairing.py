# SPDX-License-Identifier: GPL-3.0-only
"""docs/pairing.md: a Terminal and an Adapter in a street full of others."""

import collections
import hashlib
import random
import unittest

from gridnet_sim import ed25519, pairing
from gridnet_sim.address import Address
from gridnet_sim.pairing import Light, Link, Result
from gridnet_sim.sealing import x25519

# From draft-irtf-cfrg-cpace, X25519 with SHA-512.
VECTOR = {name: bytes.fromhex(value) for name, value in {
    "PRS": "50617373776f7264", "CI": "0b415f696e69746961746f720b425f726573706f6e646572",
    "sid": "7e4b4791d6a8ef019b936c79fb7f2c57",
    "g": "d04bf6d41f6a289632a2e929fa29bebd51092512a7829fdde7d314b62f05a73f",
    "ya": "21b4f4bd9e64ed355c3eb676a28ebedaf6d8f17bdc365995b319097153044080", "ADa": "414461",
    "Ya": "1d13c89278cdadd826f6d8d7f887701430f8380ddc17611cdd6dc989ce0c9f32",
    "yb": "848b0779ff415f0af4ea14df9dd1d3c29ac41d836c7808896c4eba19c51ac40a", "ADb": "414462",
    "Yb": "248cccf6d5cdc3646f0ad593f9e6cef4e69d4945f8372e623512ecea32185623",
    "ISK": "6e19b875f7a561d6b3ca3dbb9ef42ac55de3e717881018204b8922b4d5e53bb2"
           "aa82c300bea7b65d2b671da71922ddf6472301b79bc270adfa8bf413285f2263"}.items()}
LOW_ORDER = [bytes.fromhex(point) for point in (
    "0000000000000000000000000000000000000000000000000000000000000000",
    "0100000000000000000000000000000000000000000000000000000000000000",
    "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
    "e0eb7a7c3b41b8ae1656e3faf19fc46ada098deb9c32b1fd866205165f49b800",
    "5f9c95bca3508c24b1d0b1559c83ef5b04445cc4581c8e86d8224eddd09f1157",
    "edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
    "eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f")]


class AdapterUnit:
    """An Adapter in a socket, and what it has in flash."""

    def __init__(self, street, number, make):
        self.street, self.make = street, make
        self.key = ed25519.public_key(bytes([number]) * 32)
        self.random = random.Random(number)
        self.own, self.met, self.flash_works = None, [], True
        self.plug_in()

    def plug_in(self):
        self.radio = self.make(self.key, self.own, lambda frame: self.street.send(self, frame), self.random.randbytes,
                               self.keep, self.street.now)

    def keep(self, own, terminal, key):
        if self.flash_works:
            self.own = own
            self.met.append((terminal, key))
        return self.flash_works

    def receive(self, frame):
        self.radio.receive(frame, self.street.now)

    def read_light(self):
        """What somebody who looks at it for a while types."""
        seen = [self.radio.light(self.street.now + ms) for ms in range(0, 75000, 50)]
        if Light.FREE in seen:
            return None
        runs = []
        for state in seen:
            if runs and runs[-1][0] is state:
                runs[-1][1] += 1
            else:
                runs.append([state, 1])
        digits, count, codes = "", 0, []
        for state, length in runs[:-1]:
            if state is Light.ON:
                count += 1
            elif length > 10:
                digits, count = digits + str(count), 0
                if length > 60:
                    codes.append(digits)
                    digits = ""
        assert len(set(codes[1:])) == 1, codes  # the first may have begun before we looked
        return codes[1]


class TerminalUnit:
    def __init__(self, street, number, make):
        self.street = street
        self.address, self.key = Address(1, 1, 1, number), ed25519.public_key(bytes([100 + number]) * 32)
        self.random = random.Random(100 + number)
        self.found, self.results, self.links = [], [], []
        self.radio = make(self.address, self.key, lambda frame: street.send(self, frame), self.random.randbytes,
                          lambda adapter, owned: self.found.append((adapter, owned)), self.on_result)

    def on_result(self, result, link):
        self.results.append(result)
        if link is not None:
            self.links = pairing.add_link(self.links, link)

    def receive(self, frame):
        self.radio.receive(frame, self.street.now)


class Street:
    def __init__(self, test, loss=0.0, seed=1):
        self.test, self.loss, self.random = test, loss, random.Random(seed)
        self.now, self.on_air, self.units, self.heard = 1000, collections.deque(), [], []

    def adapter(self, number=1):
        self.units.append(AdapterUnit(self, number, self.test.make_adapter))
        return self.units[-1]

    def terminal(self, number=1):
        self.units.append(TerminalUnit(self, number, self.test.make_terminal))
        return self.units[-1]

    def send(self, sender, frame):
        self.on_air.append((sender, frame))
        self.heard.append(frame)

    def run(self, ms):
        for _ in range(ms // 20):
            self.now += 20
            for unit in self.units:
                if isinstance(unit, TerminalUnit):
                    unit.radio.run(self.now)
            while self.on_air:
                sender, frame = self.on_air.popleft()
                for unit in self.units:
                    if unit is not sender and self.random.random() >= self.loss:
                        unit.receive(frame)

    def ask(self, terminal, adapter, take_over=False):
        terminal.radio.choose(adapter.radio.id, take_over, self.now,
                              pairing.free_number(terminal.address, terminal.links))
        self.run(8000 if self.loss else 100)
        assert terminal.results[-1] is Result.CODE_WANTED, terminal.results
        return adapter.read_light()

    def pair(self, terminal, adapter, take_over=False):
        code = self.ask(terminal, adapter, take_over)
        assert terminal.radio.enter(code, self.now)
        self.run(20000 if self.loss else 100)
        return terminal.results[-1]


class PairingCase(unittest.TestCase):
    make_adapter, make_terminal = pairing.Adapter, pairing.Terminal


class TestPairing(PairingCase):
    def test_first_time(self):
        street = Street(self)
        adapter, terminal = street.adapter(), street.terminal()
        terminal.radio.seek(street.now)
        street.run(100)
        self.assertEqual(terminal.found, [(adapter.radio.id, False)])
        self.assertIsNone(adapter.read_light())
        self.assertIs(street.pair(terminal, adapter), Result.PAIRED)
        self.assertEqual(terminal.links, [adapter.own])
        self.assertEqual((adapter.own.address, adapter.own.key), (Address(1, 1, 1, 129), adapter.key))
        self.assertEqual(adapter.met, [(terminal.address, terminal.key)])
        self.assertIsNone(adapter.read_light())
        self.assertIsNone(terminal.radio.next())
        terminal.radio.seek(street.now)
        street.run(100)
        self.assertEqual(terminal.found[-1], (adapter.radio.id, True))

    def test_bystanders_learn_nothing(self):
        street = Street(self)
        adapter, terminal = street.adapter(), street.terminal()
        code = street.ask(terminal, adapter)
        terminal.radio.enter(code, street.now)
        street.run(100)
        self.assertIs(terminal.results[-1], Result.PAIRED)
        everything = b"".join(street.heard)
        for secret in (bytes(map(int, code)), code.encode(), adapter.own.wifi, adapter.key, terminal.key,
                       terminal.address.to_bytes(), adapter.own.address.to_bytes()):
            self.assertNotIn(secret, everything)

    def test_lost_frames(self):
        for seed in range(30):
            street = Street(self, loss=0.3, seed=seed)
            adapter, terminal = street.adapter(seed), street.terminal()
            self.assertIs(street.pair(terminal, adapter), Result.PAIRED)
            self.assertEqual(terminal.links, [adapter.own])
            self.assertEqual(adapter.met, [(terminal.address, terminal.key)])

    def test_a_second_terminal_joins(self):
        street = Street(self)
        adapter, one, two = street.adapter(), street.terminal(1), street.terminal(2)
        street.pair(one, adapter)
        first = adapter.own
        self.assertIs(street.pair(two, adapter), Result.PAIRED)
        self.assertEqual(two.links, [first])
        self.assertEqual(adapter.own, first)

    def test_taking_over_locks_the_others_out(self):
        street = Street(self)
        adapter, one, two = street.adapter(), street.terminal(1), street.terminal(2)
        street.pair(one, adapter)
        self.assertIs(street.pair(two, adapter, take_over=True), Result.PAIRED)
        self.assertNotEqual(two.links[0].wifi, one.links[0].wifi)
        self.assertNotEqual(two.links[0].passphrase, one.links[0].passphrase)
        self.assertEqual(two.links[0].network, one.links[0].network)
        self.assertEqual(adapter.own.address, Address(1, 1, 1, 130))

    def test_each_adapter_of_a_terminal_has_its_own_address(self):
        street = Street(self)
        terminal = street.terminal(1)
        for number, unit in enumerate((129, 161, 193, 225, 129)):
            adapter = street.adapter(number + 1)
            self.assertIs(street.pair(terminal, adapter), Result.PAIRED)
            self.assertEqual(adapter.own.address, Address(1, 1, 1, unit))
            self.assertEqual(len({link.address for link in terminal.links}), len(terminal.links))

    def test_wrong_code_then_a_new_one(self):
        street = Street(self)
        adapter, terminal = street.adapter(), street.terminal()
        code = street.ask(terminal, adapter)
        terminal.radio.enter("1111" if code != "1111" else "2222", street.now)
        street.run(100)
        self.assertIs(terminal.results[-1], Result.WRONG_CODE)
        self.assertEqual(adapter.met, [])
        self.assertIsNone(adapter.read_light())
        self.assertNotEqual(street.ask(terminal, adapter), code)
        self.assertIs(street.pair(terminal, adapter), Result.PAIRED)

    def test_guessing_ends(self):
        street = Street(self)
        adapter, guesser, owner = street.adapter(), street.terminal(1), street.terminal(2)
        for _ in range(pairing.TRIES):
            code = street.ask(guesser, adapter)
            guesser.radio.enter("1234" if code != "1234" else "4321", street.now)
            street.run(100)
            self.assertIs(guesser.results[-1], Result.WRONG_CODE)
        guesser.radio.choose(adapter.radio.id, False, street.now)
        street.run(15000)
        self.assertIs(guesser.results[-1], Result.NO_ANSWER)
        guesser.found.clear()
        guesser.radio.seek(street.now)
        street.run(5000)
        self.assertEqual(guesser.found, [])
        adapter.plug_in()
        self.assertIs(street.pair(owner, adapter), Result.PAIRED)

    def test_pairing_costs_no_try(self):
        street = Street(self)
        adapter = street.adapter()
        for number in range(1, 9):
            self.assertIs(street.pair(street.terminal(number), adapter), Result.PAIRED)

    def test_only_for_some_minutes_after_getting_power(self):
        street = Street(self)
        adapter, early, late = street.adapter(), street.terminal(1), street.terminal(2)
        street.run(pairing.WINDOW - 2000)
        code = street.ask(early, adapter)
        street.run(10000)
        early.radio.enter(code, street.now)  # shown in time
        street.run(100)
        self.assertIs(early.results[-1], Result.PAIRED)
        late.radio.choose(adapter.radio.id, False, street.now)
        street.run(15000)
        self.assertEqual(late.results, [Result.NO_ANSWER])
        self.assertIsNone(adapter.read_light())
        adapter.plug_in()
        self.assertIs(street.pair(late, adapter), Result.PAIRED)

    def test_a_code_does_not_last(self):
        street = Street(self)
        adapter, terminal = street.adapter(), street.terminal()
        code = street.ask(terminal, adapter)
        street.run(pairing.CODE_LIFETIME)
        self.assertIsNone(adapter.read_light())
        terminal.radio.enter(code, street.now)
        street.run(15000)
        self.assertIs(terminal.results[-1], Result.NO_ANSWER)
        self.assertEqual(adapter.radio.tries, pairing.TRIES)

    def test_only_the_chosen_light_flashes(self):
        street = Street(self)
        adapters, terminal = [street.adapter(n) for n in range(1, 6)], street.terminal()
        terminal.radio.seek(street.now)
        street.run(100)
        self.assertEqual({a for a, _ in terminal.found}, {a.radio.id for a in adapters})
        street.ask(terminal, adapters[2])
        self.assertEqual([a.read_light() is not None for a in adapters], [False, False, True, False, False])
        self.assertIs(street.pair(terminal, adapters[3]), Result.PAIRED)  # it was the other one
        self.assertEqual([len(a.met) for a in adapters], [0, 0, 0, 1, 0])

    def test_flash_full(self):
        street = Street(self)
        adapter, terminal = street.adapter(), street.terminal()
        adapter.flash_works = False
        self.assertIs(street.pair(terminal, adapter), Result.CODE_WANTED)
        street.run(3000)
        adapter.flash_works = True
        street.run(2000)
        self.assertEqual(terminal.links, [adapter.own])

    def test_what_cannot_be_a_code(self):
        street = Street(self)
        adapter, terminal = street.adapter(), street.terminal()
        self.assertFalse(terminal.radio.enter("1234", street.now))
        street.ask(terminal, adapter)
        for text in ("", "123", "12345", "1237", "0123", "12 4", "abcd"):
            self.assertFalse(terminal.radio.enter(text, street.now))

    def test_points_that_give_the_key_away(self):
        for point in LOW_ORDER:
            street = Street(self)
            adapter, terminal = street.adapter(), street.terminal()
            street.ask(terminal, adapter)
            shown = next(f for f in street.heard if f[4] == pairing.SHOWING)
            street.heard.clear()
            adapter.receive(pairing._frame(pairing.TRY, shown[21:], point))
            self.assertEqual(street.heard, [])
            self.assertEqual(adapter.radio.tries, pairing.TRIES - 1)
            self.assertIsNone(adapter.read_light())
            # And for the Terminal, sealed with the key anybody can work out.
            fresh = street.ask(terminal, adapter)
            shown = [f for f in street.heard if f[4] == pairing.SHOWING][-1]
            street.units.remove(adapter)
            terminal.radio.enter(fresh, street.now)
            ours = [f for f in street.heard if f[4] == pairing.TRY][-1][21:]
            isk = hashlib.sha512(pairing._lv(b"CPace255_ISK", shown[5:], bytes(32), ours, b"", point, b"")).digest()
            known = hashlib.sha512(pairing.VERSION + isk).digest()[32:]
            terminal.receive(pairing._seal(known, 0, pairing._frame(pairing.ANSWER, shown[21:], point), b""))
            self.assertIs(terminal.results[-1], Result.WRONG_CODE)

    def test_one_guess_against_the_terminal_too(self):
        """Somebody who poses as the Adapter gets to try one code."""
        street = Street(self)
        adapter, terminal = street.adapter(), street.terminal()
        code = street.ask(terminal, adapter)
        nonce = next(f for f in street.heard if f[4] == pairing.SHOWING)[21:]
        street.units.remove(adapter)
        terminal.radio.enter(code, street.now)
        for _ in range(2):
            terminal.receive(pairing._frame(pairing.ANSWER, nonce, b"\x09" + bytes(31), bytes(16)))
        self.assertEqual(terminal.results, [Result.CODE_WANTED, Result.WRONG_CODE])
        self.assertEqual(terminal.links, [])

    def test_every_damaged_byte_is_noticed(self):
        for kind in range(pairing.SHOWING, pairing.GRANT + 1):
            size = 5 + pairing.LENGTH[kind]
            for at in range(5, size, 3):
                street = Street(self)
                adapter, terminal = street.adapter(), street.terminal()
                send = street.send

                def damage(sender, frame):
                    if frame[4] == kind:
                        frame = frame[:at] + bytes([frame[at] ^ 0x10]) + frame[at + 1:]
                    send(sender, frame)

                street.send = damage
                terminal.radio.choose(adapter.radio.id, False, street.now)
                street.run(100)
                code = adapter.read_light()
                if code and terminal.radio.enter(code, street.now):
                    street.run(100)
                self.assertNotIn(Result.PAIRED, terminal.results)
                self.assertEqual(terminal.links, [])

    def test_codes_are_evenly_spread(self):
        counts = collections.Counter()
        street = Street(self)
        adapter = street.adapter()
        for i in range(600):
            adapter.receive(pairing._frame(pairing.ASK, adapter.radio.id, i.to_bytes(16, "little")))
            counts.update(adapter.read_light())
        self.assertEqual(set(counts), set("123456"))
        self.assertLess(max(counts.values()) / min(counts.values()), 1.3)


class TestLinks(unittest.TestCase):
    def link(self, n, wifi=0):
        return Link(Address(1, 1, 1, n), bytes([n]) * 32, bytes([wifi]) * 16)

    def test_names(self):
        link = Link(Address(1, 1, 1, 129), bytes(32), bytes(range(16)))
        self.assertEqual(link.network, "GRIDNET-5046ADC1")
        self.assertEqual(link.passphrase, "000102030405060708090a0b0c0d0e0f")

    def test_the_oldest_goes(self):
        links = []
        for n in range(1, 6):
            links = pairing.add_link(links, self.link(n))
        self.assertEqual([link.address.unit for link in links], [2, 3, 4, 5])
        links = pairing.add_link(links, self.link(3, wifi=9))
        self.assertEqual([(link.address.unit, link.wifi[0]) for link in links], [(2, 0), (4, 0), (5, 0), (3, 9)])


class TestCPace(unittest.TestCase):
    def test_vectors_of_the_draft(self):
        v = VECTOR
        g = pairing.cpace_generator(v["PRS"], v["CI"], v["sid"])
        self.assertEqual(g, v["g"])
        self.assertEqual((x25519(v["ya"], g), x25519(v["yb"], g)), (v["Ya"], v["Yb"]))
        for secret, theirs in ((v["ya"], v["Yb"]), (v["yb"], v["Ya"])):
            self.assertEqual(pairing.cpace_key(v["sid"], secret, theirs, v["Ya"], v["Yb"], v["ADa"], v["ADb"]), v["ISK"])

    def test_low_order_points(self):
        for point in LOW_ORDER:
            self.assertIsNone(pairing.cpace_key(b"", bytes(range(32)), point, point, point))


if __name__ == "__main__":
    unittest.main()
