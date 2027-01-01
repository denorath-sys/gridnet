# SPDX-License-Identifier: GPL-3.0-only
"""Holds firmware/src/pairing to the simulator's. The simulator's tests are run
with the C code on both sides and on either, and in lockstep the two have to
send the same frames."""

import ctypes
import importlib.util
import random
import unittest

from c_pairing import CAdapter, CLink, CTerminal
from test_against_simulator import HERE, lib

from gridnet_sim import pairing
from gridnet_sim.address import Address
from gridnet_sim.pairing import Adapter, Link, Result, Terminal

path = HERE.parents[1] / "tools" / "protocol-sim" / "tests" / "test_pairing.py"
spec = importlib.util.spec_from_file_location("simulator_pairing", path)
theirs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(theirs)


class TestBothInC(theirs.TestPairing):
    make_adapter, make_terminal = CAdapter, CTerminal


class TestAdapterInC(theirs.TestPairing):
    make_adapter = CAdapter


class TestTerminalInC(theirs.TestPairing):
    make_terminal = CTerminal


class Twin:
    """The same thing in Python and in C. Whatever one does, the other must."""

    def __init__(self, test, seed, make):
        self.test, self.did = test, ([], [])
        self.sides = [make[i](self.did[i], random.Random(seed)) for i in (0, 1)]

    def do(self, action):
        for log in self.did:
            log.clear()
        answers = [action(side) for side in self.sides]
        self.test.assertEqual(self.did[0], self.did[1])
        self.test.assertEqual(answers[0], answers[1])
        return answers[0], list(self.did[0])


def adapter(kind):
    def make(log, rng):
        return kind(bytes(range(32)), None, lambda f: log.append(("send", f)), rng.randbytes,
                    lambda *what: (log.append(("keep", what)), what[2][0] % 8 != 0)[1], 5000)
    return make


def terminal(kind):
    def make(log, rng):
        return kind(Address(1, 2, 3, 4), rng.randbytes(32), lambda f: log.append(("send", f)), rng.randbytes,
                    lambda *what: log.append(("found", what)), lambda *what: log.append(("result", what)))
    return make


class TestTogether(unittest.TestCase):
    def test_lockstep(self):
        """Frames arrive, get lost, come late, come damaged or cut short, and
        the user does this and that."""
        paired = wrong = 0
        for seed in range(200):
            r, now = random.Random(seed), 5000
            a = Twin(self, seed, (adapter(Adapter), adapter(CAdapter)))
            t = Twin(self, 1000 + seed, (terminal(Terminal), terminal(CTerminal)))
            here = lambda: a.sides[0].id
            self.assertEqual(here(), a.sides[1].id)
            old = [b"", b"GNP1"]
            to_a, to_t = [], []
            for _ in range(150):
                now += r.choice([0, 20, 20, 20, 500, 1000, 1000]) if r.random() < 0.99 else r.randrange(200000)
                action, did = r.random(), []
                if action < 0.35 and to_a:
                    frame = to_a.pop()
                    did = a.do(lambda x: x.receive(frame, now))[1]
                elif action < 0.7 and to_t:
                    frame = to_t.pop()
                    did = t.do(lambda x: x.receive(frame, now))[1]
                elif action < 0.8:
                    frame = r.choice(old)
                    if r.random() < 0.5 and frame:
                        at = r.randrange(len(frame))
                        frame = frame[:at] + bytes([r.randrange(256)]) + frame[at + 1:]
                    if r.random() < 0.2:
                        frame = frame[:r.randrange(len(frame) + 1)] + r.randbytes(r.choice([0, 0, 1, 90]))
                    did = a.do(lambda x: x.receive(frame, now))[1] + t.do(lambda x: x.receive(frame, now))[1]
                elif action < 0.82:
                    over = r.random() < 0.5
                    did = r.choice([lambda: t.do(lambda x: x.seek(now)), lambda: t.do(lambda x: x.stop()),
                                    lambda: t.do(lambda x: x.choose(here(), over, now)),
                                    lambda: t.do(lambda x: x.choose(here(), over, now))])()[1]
                elif action < 0.9:
                    code = "".join(map(str, a.sides[0]._code)) if r.random() < 0.7 else r.choice(["1234", "3333", "77", ""])
                    did = t.do(lambda x: x.enter(code, now))[1]
                else:
                    did = t.do(lambda x: x.run(now))[1]
                self.assertEqual(t.sides[0].next(), t.sides[1].next())
                self.assertEqual(a.sides[0].tries, a.sides[1].tries)
                a.do(lambda x: x.light(now))
                for what, data in did:
                    paired += what == "result" and data[0] is Result.PAIRED
                    wrong += what == "result" and data[0] is Result.WRONG_CODE
                    if what == "send":
                        (to_t if data[4] in (pairing.HERE, pairing.SHOWING, pairing.ANSWER, pairing.GRANT) else to_a
                         ).append(data)
                        old.append(data)
        self.assertGreater(paired, 30)
        self.assertGreater(wrong, 10)

    def test_light(self):
        for seed in range(20):
            twin = Twin(self, seed, (adapter(Adapter), adapter(CAdapter)))
            ask = pairing._frame(pairing.ASK, twin.sides[0].id, bytes(16))
            twin.do(lambda x: x.receive(ask, 5000))
            for now in range(5000, 5000 + pairing.CODE_LIFETIME + 1000, 10):
                twin.do(lambda x: x.light(now))


class TestParts(unittest.TestCase):
    def generator(self, password, channel, sid):
        out = ctypes.create_string_buffer(32)
        lib.gn_cpace_generator(out, password, len(password), channel, len(channel), sid, len(sid))
        return out.raw

    def key(self, sid, secret, theirs, ya, yb, ad_a, ad_b):
        out = ctypes.create_string_buffer(64)
        good = lib.gn_cpace_key(out, sid, len(sid), secret, theirs, ya, yb, ad_a, len(ad_a), ad_b, len(ad_b))
        return out.raw if good else None

    def test_vectors_of_the_draft(self):
        v = theirs.VECTOR
        self.assertEqual(self.generator(v["PRS"], v["CI"], v["sid"]), v["g"])
        for secret, point in ((v["ya"], v["Yb"]), (v["yb"], v["Ya"])):
            self.assertEqual(self.key(v["sid"], secret, point, v["Ya"], v["Yb"], v["ADa"], v["ADb"]), v["ISK"])
        for point in theirs.LOW_ORDER:
            self.assertIsNone(self.key(b"", bytes(range(32)), point, point, point, b"", b""))

    def test_other_generators(self):
        r = random.Random(1)
        for _ in range(300):
            parts = [r.randbytes(r.choice([0, 4, 8, 32, 100, 117, 118, 119, 127])) for _ in range(3)]
            self.assertEqual(self.generator(*parts), pairing.cpace_generator(*parts))

    def test_links(self):
        r = random.Random(1)
        for _ in range(200):
            array, count, links = (CLink * 4)(), 0, []
            for _ in range(10):
                n = r.randrange(6)
                new = Link(Address(1, 1, 1, n), bytes([n]) * 32, r.randbytes(16))
                count, links = lib.gn_pairing_add_link(array, count, CLink.of(new)), pairing.add_link(links, new)
                self.assertEqual([entry.link() for entry in array[:count]], links)
                name, phrase = ctypes.create_string_buffer(17), ctypes.create_string_buffer(33)
                lib.gn_pairing_wifi(CLink.of(new), name, phrase)
                self.assertEqual((name.value.decode(), phrase.value.decode()), (new.network, new.passphrase))


if __name__ == "__main__":
    unittest.main()
