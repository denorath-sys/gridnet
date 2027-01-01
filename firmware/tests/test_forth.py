# SPDX-License-Identifier: GPL-3.0-only
"""Holds firmware/src/forth to tools/forth-vm: the prototype's own tests with the
C code in its place, and random programs side by side."""

import random
import unittest
from unittest import mock

from c_forth import NO_ROOM, STORAGE, CForth, Disk, app_name, unwrap, wrap

from forth_vm.gridnet import GridnetVM, SandboxViolation
from forth_vm.vm import ForthError, ForthVM, StepLimitExceeded
from test_against_simulator import HERE

CORNER_SHOP = """
: HEADER
  0 0 S" ╔═══════════════╗" WRITE
  0 1 S" ║  CORNER SHOP  ║" WRITE
  0 2 S" ╚═══════════════╝" WRITE ;
: ORDER
  HEADER
  0 4 S" 1. Bread  2. Milk" WRITE
  KEY? IF KEY S" 01.03.07.99" SEND-MSG THEN ;
: MAIN BEGIN ORDER 1000 WAIT AGAIN ;
MAIN
"""


def dotted(dst):
    return dst if dst.startswith("F") else ".".join(f"{int(p):02d}" for p in dst.split("."))


def outcome(vm, text):
    try:
        vm.run(text)
        return "done"
    except StepLimitExceeded:
        return "endless"
    except SandboxViolation:
        return "forbidden"
    except ForthError as error:
        return str(error) if str(error).startswith("? ") else "error"


def state(vm):
    return (vm.output, vm.stack, vm.screen.render(), round(vm.now * 1000),
            [(m.src, dotted(m.dst), m.payload, round(m.timestamp * 1000)) for m in vm.outbox], vm.files)


NUMBERS = ("0", "1", "2", "3", "7", "-1", "80", "-128", "127", "128", "1000", "65536", "2147483647", "-2147483648")
STRINGS = ('S" "', 'S" hi"', 'S" ığ╔ ü"', 'S" 1.2.3.4"', 'S" FF.FF.FF.FF"', f'S" {"long " * 30}"', "BROADCAST")
TWO = ("+", "-", "*", "/", "MOD", "=", "<>", "<", ">", "<=", ">=", "AND", "OR", "XOR")
OTHER = ("INVERT", "NEGATE", "DUP", "DROP", "SWAP", "OVER", "ROT", "@", "!", "I", ".", "EMIT", "CR", "WRITE", "PAGE",
         "KEY", "KEY?", "WAIT", "SEND-MSG", "ALLOT", "GET-MSG", "GET-MSG", "MSG?", "LENGTH", "CHAR-AT",
         "JOIN", "PART", "POSITION", ">TEXT", ">CHAR", ">NUMBER", "LINES", "GET-LINE", "PUT-LINE", "ERASE")
CONTROL = ("IF", "ELSE", "THEN", "BEGIN", "UNTIL", "WHILE", "REPEAT", "AGAIN", "DO", "LOOP", ";", ":", "VARIABLE",
           "CONSTANT", "(", ")", "\\", "\n", '."', '"', "(x)", "1.5", "+7", "2147483648", "x" * 32, "dup")


class Writer:
    """Programs that are mostly right, so that they get somewhere."""

    def __init__(self, rng):
        self.rng, self.words, self.variables = rng, [], []

    def number(self):
        kind = self.rng.random()
        if kind < 0.7:
            return self.rng.choice(NUMBERS)
        if kind < 0.85 and self.variables:
            return f"{self.rng.choice(self.variables)} @"
        return f"{self.rng.choice(NUMBERS)} {self.rng.choice(NUMBERS)} {self.rng.choice(TWO)}"

    def piece(self, depth):
        rng, inner = self.rng, lambda: self.body(depth + 1)
        kinds = ["print"] * 4 + ["string"] * 2 + ["store", "write", "send", "any", "call", "emit", "stack", "wait"] + ["message", "file", "text"] * 3
        kind = rng.choice(kinds + (["if", "ifelse", "do", "until", "while"] if 0 < depth < 4 else []))
        if kind == "print":
            return f"{self.number()} {self.number()} {rng.choice(TWO)} . "
        if kind == "string":
            return rng.choice((f'." {rng.choice(("a", "ş b", ""))}"', f"{rng.choice(STRINGS)} .",
                               f"{rng.choice(STRINGS)} {rng.choice(STRINGS)} {rng.choice(('=', '<>'))} ."))
        if kind == "store" and self.variables:
            return f"{rng.choice((self.number(), rng.choice(STRINGS)))} {rng.choice(self.variables)} !"
        if kind == "write":
            return f"{rng.randint(-10, 85)} {rng.randint(-2, 26)} {rng.choice(STRINGS)} WRITE"
        if kind == "send":
            return f"{rng.choice((*STRINGS, '65', '287'))} {rng.choice(STRINGS[3:5])} SEND-MSG 300 WAIT"
        if kind == "any":
            return rng.choice(OTHER) if rng.random() < 0.2 else "KEY? IF KEY . THEN" if depth else "KEY? ."
        if kind == "call" and self.words:
            return rng.choice(self.words)
        if kind == "file":
            file = rng.choice(('S" A"', 'S" a"', 'S" LOG-2"', 'S" F"') * 5 + ('S" no way"',))
            line = rng.choice((rng.choice(STRINGS), "7 >TEXT"))
            return rng.choice((f"{line} {file} DUP LINES SWAP PUT-LINE", f"{line} {file} DUP LINES SWAP PUT-LINE",
                               f"{file} LINES IF {line} 0 {file} PUT-LINE THEN" if depth else f"{file} LINES .",
                               f"{file} LINES 0 DO I {file} GET-LINE . LOOP" if depth else f"{file} LINES .",
                               f"{file} ERASE" if rng.random() < 0.3 else f"{file} LINES .",
                               f"20 0 DO I >TEXT {file} DUP LINES SWAP PUT-LINE LOOP" if depth else "CR"))
        if kind == "text":
            one, two = rng.choice(STRINGS), rng.choice(STRINGS)
            return rng.choice((f"{one} {two} JOIN .", f"{one} {rng.randint(0, 5)} {rng.randint(0, 9)} PART .",
                               f"{one} 1 1 PART {one} SWAP POSITION .", f"{one} {two} POSITION .",
                               f"{self.number()} >TEXT DUP . >NUMBER . .", f"{one} >NUMBER . .",
                               f"{rng.choice((65, 286, 9731, 128512))} >CHAR {one} JOIN DUP LENGTH . ."))
        if kind == "message":
            use = rng.choice((". .", "SEND-MSG", "DROP DUP LENGTH . .", 'S" 01.02.03.04" = . 1 CHAR-AT .',
                              "SWAP 2 3 ROT WRITE ."))
            if self.variables and rng.random() < 0.5:
                use = f"DROP {rng.choice(self.variables)} ! {rng.choice(self.variables)} @ ."
            return f"MSG? IF GET-MSG {use} THEN" if depth else "MSG? ."
        if kind == "emit":
            return f"{rng.choice((65, 286, 9731, 128512))} EMIT"
        if kind == "stack":
            return rng.choice(("1 2 3 ROT . . .", 'S" x" 5 OVER . . .', '4 S" y" SWAP . .', "9 DUP . ."))
        if kind == "wait":
            return f"{rng.choice((0, 1, 999, 1000))} WAIT"
        if kind == "if":
            return f"{self.number()} IF {inner()} THEN"
        if kind == "ifelse":
            return f"{self.number()} IF {inner()} ELSE {inner()} THEN"
        if kind == "do":
            return f"{rng.randint(-2, 4)} {rng.randint(-2, 2)} DO I . {inner()} LOOP"
        if kind == "until":
            return f"3 BEGIN {inner()} 1 - DUP 0 = UNTIL DROP"
        if kind == "while":
            return f"0 BEGIN DUP 2 < WHILE {inner()} 1 + REPEAT DROP"
        return "CR"

    def body(self, depth):
        return " ".join(self.piece(depth) for _ in range(self.rng.randint(1, 4)))

    def program(self):
        parts = []
        for _ in range(self.rng.randint(3, 10)):
            kind = self.rng.random()
            if kind < 0.2:
                name = self.rng.choice("PQRS")
                parts.append(f"VARIABLE {name}" + (" 3 ALLOT" if self.rng.random() < 0.3 else ""))
                self.variables.append(name)
            elif kind < 0.3:
                parts.append(f"{self.rng.choice(NUMBERS + STRINGS)} CONSTANT K K .")
            elif kind < 0.7:
                name = self.rng.choice(("A", "B", "C", "D", "E", "MOD", "."))
                parts.append(f": {name} {self.body(1)} ;")
                self.words.append(name)
            else:
                parts.append(self.body(0))
        return "\n".join(parts)


class SideBySide(unittest.TestCase):
    def compare(self, seed, texts, keys=""):
        rng = random.Random(seed)
        python = GridnetVM("01.02.03.04", allow_broadcast=seed % 2 == 0, step_limit=3000)
        # How the steps are divided, and a radio that is busy, must not matter.
        c = CForth("01.02.03.04", allow_broadcast=seed % 2 == 0, step_limit=100000, steps=rng.choice((1, 7, 1000)),
                   refuse=lambda: rng.random() < 0.3)
        python.feed_keys(keys)
        c.feed_keys(keys)
        outcomes = []
        for text in texts:
            for _ in range(rng.choice((0, 1, 3))):
                message = rng.choice((rng.randbytes(rng.randint(0, 206)), "2 süt, 1 ekmek ╔😀".encode(), b"x" * 206,
                                      rng.randbytes(3), bytes(rng.choices(b"\xf0\x9f\x98\x80\xe2\x95\xc4\xb1\xc0a", k=30))))
                source = f"1.2.{rng.choice((3, 100))}.4"
                python.feed_message(source, message)
                c.feed_message(source, message)
            expected = outcome(python, text)
            if expected == "endless":
                break
            self.assertEqual(outcome(c, text), expected, text)
            self.assertEqual(state(c), state(python), text)
            outcomes.append(expected)
        return outcomes

    def test_programs(self):
        done = 0
        for seed in range(1500):
            rng = random.Random(seed)
            writer = Writer(rng)
            done += self.compare(seed, [writer.program() for _ in range(3)], "a1ş").count("done")
        self.assertGreater(done, 1000)

    def test_any_words_in_any_order(self):
        found = set()
        for seed in range(4000):
            rng = random.Random(seed)
            texts = []
            for _ in range(4):
                words = [rng.choice((*NUMBERS, *STRINGS, *TWO, *OTHER, *CONTROL, "A", "B", "A", "B"))
                         for _ in range(rng.randint(1, 12))]
                if rng.random() < 0.2:
                    words.append(rng.choice(('1 BROADCAST SEND-MSG', 'S" x" S" 1.2.3.4" SEND-MSG ' * 6,
                                             f'S" {"x" * 135}" BROADCAST SEND-MSG', f'S" {"x" * 215}" S" 1.2.3.4" SEND-MSG')))
                text = " ".join(words)
                texts.append(f": {rng.choice('AB')} {text} ;" if rng.random() < 0.6 else text)
            found.update(self.compare(seed, texts, "xy"))
        self.assertLessEqual({"done", "error", "forbidden", "? A", "? 1.5"}, found)


class OnlyInC(unittest.TestCase):
    def test_texts_make_room_for_each_other(self):
        # An application that runs for weeks. It keeps the last 60 of 6000 orders.
        rng = random.Random(1)
        vm = CForth(steps=100000)
        vm.run("""VARIABLE T 59 ALLOT VARIABLE N
            : KEEP DROP T N @ 60 MOD + ! N @ 1 + N ! ;
            : ALL BEGIN MSG? WHILE GET-MSG KEEP REPEAT ;""")
        texts = []
        for _ in range(50):
            new = ["x" * rng.randint(0, 190) + str(rng.random()) for _ in range(120)]
            texts += new
            for text in new:
                vm.feed_message("1.2.3.4", text[:206].encode())
            vm.run("ALL")
            vm.run(": SHOW 60 0 DO T I + @ . CR LOOP ; SHOW")
            self.assertEqual(vm.output.splitlines(), [t[:206] for t in texts[-60:]])
            vm.clear_output()

    def test_a_file_survives_a_power_cut_at_any_moment(self):
        cuts = 0
        for seed in range(300):
            rng = random.Random(seed)
            disk, model = Disk(), {}
            for _ in range(40):
                name, vm = rng.choice("AB"), CForth(disk=disk)
                lines = model.get(name, [])
                after = dict(model)
                if rng.random() < 0.15:
                    after.pop(name, None)
                    text = f'S" {name}" ERASE'
                elif lines and rng.random() < 0.3:
                    i = rng.randrange(len(lines))
                    after[name] = lines[:i] + ["new"] + lines[i + 1:]
                    text = f'S" new" {i} S" {name}" PUT-LINE'
                else:
                    count = rng.choice((1, 1, 20, 50))
                    after[name] = lines + [str(i) for i in range(count)]
                    text = f': X {count} 0 DO I >TEXT S" {name}" DUP LINES SWAP PUT-LINE LOOP ; X'
                disk.cut = rng.randrange(6) if rng.random() < 0.3 else None
                try:
                    vm.run(text)
                    model = after
                except ForthError:
                    self.assertEqual(vm.public.error, STORAGE)
                    cuts += 1
                disk.cut = None
                found = self.read(disk, "AB")
                if found != model and "DO" in text:  # so many of the lines as were written
                    self.assertEqual(found[name], after[name][:len(found[name])])
                    self.assertGreaterEqual(len(found[name]), len(lines))
                    model = {**model, name: found[name]}
                elif found == {k: v for k, v in after.items() if v}:
                    model = after
                self.assertEqual(found, {k: v for k, v in model.items() if v})
        self.assertGreater(cuts, 500)

    def read(self, disk, names):
        found = {}
        for name in names:
            vm = CForth(disk=disk, steps=100000)
            vm.run(f': X S" {name}" LINES 0 DO I S" {name}" GET-LINE . CR LOOP ; X')
            if vm.output:
                found[name] = vm.output.splitlines()
        return found

    def test_applications_have_their_own_files(self):
        disk = Disk()
        shop, chess = CForth(app="SHOP", disk=disk), CForth(app="CHESS-64", disk=disk)
        shop.run('S" 2 bread" 0 S" ORDERS" PUT-LINE')
        chess.run('S" ORDERS" LINES . S" e4" 0 S" ORDERS" PUT-LINE S" ORDERS" ERASE')
        self.assertEqual(chess.output, "0")
        self.assertEqual(list(disk.files), ["/lfs/apps/SHOP/ORDERS.00"])

    def test_too_many_texts_are_an_error_and_not_the_end(self):
        vm = CForth(steps=100000)
        vm.run("VARIABLE T 999 ALLOT VARIABLE N : ALL BEGIN MSG? WHILE GET-MSG DROP T N @ + ! N @ 1 + N ! REPEAT ;")
        for _ in range(100):
            vm.feed_message("1.2.3.4", b"y" * 206)
        with self.assertRaises(ForthError):
            vm.run("ALL")
        self.assertEqual(vm.public.error, NO_ROOM)
        self.assertGreater(100 - len(vm.inbox), 60)
        left = len(vm.inbox)  # the one that found no room has not been lost
        vm.run("N @ .")
        self.assertEqual(int(vm.output), 100 - left)
        vm.run(": FORGET-ALL 1000 0 DO 0 T I + ! LOOP 0 N ! ; FORGET-ALL ALL N @ .")
        self.assertEqual(vm.inbox, [])

    def test_a_constant_keeps_its_text(self):
        vm = CForth(steps=100000)
        vm.feed_message("1.2.3.4", b"mine")
        vm.run("GET-MSG CONSTANT WHO CONSTANT WHAT")
        for _ in range(2000):
            vm.feed_message("9.9.9.9", b"z" * 200)
        vm.run(": ALL BEGIN MSG? WHILE GET-MSG DROP DROP REPEAT ; ALL WHO . WHAT .")
        self.assertEqual(vm.output, "01.02.03.04mine")

    def test_names_of_applications(self):
        self.assertEqual(app_name("shop.fth"), b"SHOP\0\0\0\0")
        self.assertEqual(app_name("CHESS-64"), b"CHESS-64")
        for wrong in ("", ".fth", "NINECHARS", "A B", "../X", "ŞOK"):
            self.assertIsNone(app_name(wrong))
        self.assertEqual(wrap(b"SHOP\0\0\0\0", b"x" * 206), b"SHOP\0\0\0\0" + b"x" * 206)
        self.assertEqual(unwrap(b"SHOP\0\0\0\0hi"), (b"SHOP\0\0\0\0", b"hi"))
        self.assertEqual(unwrap(b"CHESS-64"), (b"CHESS-64", b""))
        for wrong in (b"", b"SHOP", b"SHOP\0\0\0A..", b"shop\0\0\0\0", b"\0" * 9):
            self.assertIsNone(unwrap(wrong))

    def test_the_corner_shop_of_the_readme(self):
        vm = CForth("01.03.07.11", step_limit=2000)
        vm.feed_keys("12")
        with self.assertRaises(StepLimitExceeded):
            vm.run(CORNER_SHOP)
        self.assertEqual([(m.dst, m.payload, m.timestamp) for m in vm.outbox],
                         [("01.03.07.99", b"1", 0), ("01.03.07.99", b"2", 1)])
        self.assertEqual(vm.screen.render().splitlines()[1], "║  CORNER SHOP  ║")

    def test_a_program_of_64_kb(self):
        # 2000 words, each of which calls the one before; more than the 2 KB of the
        # processor, and the calls go across all of it.
        lines = [": W0 0 ;"] + [f": W{i} W{i // 2} 1 + ; ( {'x' * 10} )" for i in range(1, 2000)]
        text = "\n".join(lines)
        self.assertGreater(len(text), 64000)
        vm = CForth()
        vm.run(text + " W1999 . VARIABLE A 9999 ALLOT 7 A 9999 + ! A 9999 + @ .")
        self.assertEqual(vm.output, "117")

    def test_full_memory_is_an_error_and_not_the_end(self):
        vm = CForth(memory=4096)
        with self.assertRaises(ForthError):
            vm.run(": LONG " + "1000 " * 2000 + ";")
        self.assertEqual(vm.public.error, NO_ROOM)
        vm.run(": SHORT 5 . ; SHORT")
        with self.assertRaises(ForthError):
            vm.run("VARIABLE A 1000 ALLOT")
        for i in range(1000):
            try:
                vm.run(f"VARIABLE V{i}")
            except ForthError:
                break
        self.assertEqual(vm.public.error, NO_ROOM)
        vm.run("SHORT")
        self.assertEqual(vm.output, "55")

    def test_says_where_the_error_is(self):
        vm = CForth()
        for text, line in (("1 .\n\nNOPE\n", 3), ('." a\nb" DROP', 2 + 3)):
            with self.assertRaises(ForthError):
                vm.run(text)
            self.assertEqual(vm.public.line, line)


def load_tests(loader, tests, pattern):
    """And the prototype's own tests, all but those of the tokenizer."""
    found = unittest.TestLoader().discover(str(HERE.parents[1] / "tools" / "forth-vm" / "tests"), pattern="test_*.py",
                                           top_level_dir=str(HERE.parents[1] / "tools" / "forth-vm"))

    def flatten(suite):
        for t in suite:
            yield from flatten(t) if isinstance(t, unittest.TestSuite) else (t,)

    count = 0
    for test in flatten(found):
        module = __import__(type(test).__module__, fromlist=["x"])
        if type(test).__name__ == "TestTokenizer" or test._testMethodName in (
                "test_unsupported_payload_type_rejected",):  # not expressible in Forth
            continue
        test.addCleanup(lambda: None)
        original = test.run

        def run(result=None, module=module, original=original):
            names = {n: CForth for n in ("ForthVM", "GridnetVM") if hasattr(module, n)}
            with mock.patch.multiple(module, **names):
                return original(result)

        test.run = run
        tests.addTest(test)
        count += 1
    assert count > 65, "the prototype's tests were not found"
    return tests


if __name__ == "__main__":
    unittest.main()
