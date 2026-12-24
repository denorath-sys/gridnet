# SPDX-License-Identifier: GPL-3.0-only
"""Runs build/keyboard.bin on a stand-in for the CH32V203K8T6 with the keys wired to it, and
gives what comes out of its UART to the driver of the GD32VF103.

The registers behave as far as the program uses them, and the test stops where the program
would do something that the chip or the wiring does not allow. Time passes only when registers are used.
"""
import ctypes
import random
import re
import subprocess
import sys
import unittest
from pathlib import Path

from unicorn import UC_ARCH_RISCV, UC_HOOK_CODE, UC_MODE_RISCV32, Uc
from unicorn.riscv_const import UC_RISCV_REG_PC

HERE = Path(__file__).parent
MS = 8000  # cycles
ROW_PINS = range(8)
COLUMN_PINS = [("B", 0), ("B", 1), ("B", 3), ("B", 4), ("B", 5), ("B", 6), ("B", 7), ("A", 8)]
RISE = 15 * 8  # cycles until a pull-up has brought a row up: 50 kOhm and 100 pF, three times over
FALL = 2 * 8

wfi = [int(m[1], 16) for m in re.finditer(r"^\s*(\w+):\s+10500073\s", subprocess.run(
    ["riscv64-unknown-elf-objdump", "-d", HERE / "build/keyboard.elf"], capture_output=True, text=True, check=True).stdout, re.M)]


class Keyboard(ctypes.Structure):
    _fields_ = [("seen", ctypes.c_int64), ("repeat_at", ctypes.c_int64), ("repeats", ctypes.c_uint32), ("down", ctypes.c_uint32 * 2),
                ("fresh", ctypes.c_uint32 * 2), ("first", ctypes.c_uint8), ("last", ctypes.c_uint8)]


lib = ctypes.CDLL(str(HERE / "../tests/build/libgridnet.so"))
lib.gn_keyboard_push.restype = lib.gn_keyboard_run.restype = ctypes.c_uint32
lib.gn_keyboard_push.argtypes = [ctypes.c_void_p, ctypes.c_uint8, ctypes.c_int64]
lib.gn_keyboard_run.argtypes = [ctypes.c_void_p, ctypes.c_int64]


class Chip:
    def __init__(self, contacts):
        """contacts: [(cycle, key, closed)], in order"""
        self.contacts = list(contacts)
        self.now = 0
        self.closed = set()
        self.sent = []  # (cycle when it has arrived, byte)
        self.resets = 0
        self.stopped = 0  # cycles in Stop
        self.lsi = 40000
        image = (HERE / "build/keyboard.bin").read_bytes()
        for at in wfi:  # the stand-in does it itself
            image = image[:at] + bytes.fromhex("13000000") + image[at + 4:]
        self.image = image

    # ------------------------------------ pins -----------------------------------
    def config(self, port, pin):
        return self.gpio[port][pin // 8] >> pin % 8 * 4 & 15

    def low_columns(self):
        low = set()
        for i, (port, pin) in enumerate(COLUMN_PINS):
            if self.clocked and self.config(port, pin) != 4:
                assert self.config(port, pin) == 6, "a column that is not an open output"
                if not self.gpio[port][3] >> pin & 1:
                    low.add(i)
        return low

    def update(self):
        """After every change of a key or an output"""
        low = self.low_columns()
        for row in ROW_PINS:
            level = not any(key // 8 == row and key % 8 in low for key in self.closed)
            if level != self.level[row]:
                self.level[row] = level
                self.changed[row] = self.now
                if not level and self.exti["fall"] >> row & 1 and self.exti["event"] >> row & 1:
                    self.event = True

    def pass_time(self, cycles):
        self.now += cycles
        while self.contacts and self.contacts[0][0] <= self.now:
            _, key, closed = self.contacts.pop(0)
            (self.closed.add if closed else self.closed.discard)(key)
            self.update()
        if self.bite is not None:
            assert self.now < self.bite, "the watchdog bites while the program runs"

    # ---------------------------------- registers --------------------------------
    def read(self, _, offset, size, base):
        address = base + offset
        assert size == 4
        self.pass_time(4)
        if address == 0xE000F008:
            assert self.systick & 1
            self.pass_time(16)
            return (self.now - self.started) * (1 if self.systick & 4 else 0) & 0xFFFFFFFF
        if address == 0x40013800:
            return (0x80 if self.now >= self.free - self.byte_time else 0) | (0x40 if self.now >= self.free else 0)
        if address == 0x40010808:
            for row in ROW_PINS:
                assert self.config("A", row) == 8 and self.gpio["A"][3] >> row & 1, "a row without its pull-up"
                needs = RISE if self.level[row] else FALL
                assert self.now - self.changed[row] >= needs or self.shaking(), "a row is read before it is steady"
            assert len(self.low_columns()) in (1, 8)
            return sum(1 << row for row in ROW_PINS if self.level[row]) | 0xFF00
        for port, start in (("A", 0x40010800), ("B", 0x40010C00)):
            if start <= address < start + 0x10:
                return self.gpio[port][(address - start) // 4]
        raise AssertionError(f"read of {address:#x}")

    def shaking(self):
        return self.now - self.last_contact < 30 * 8

    @property
    def last_contact(self):
        return max([t for t, *_ in self.all if t <= self.now], default=-1000000)

    def write(self, _, offset, size, value, base):
        address = base + offset
        assert size == 4
        self.pass_time(4)
        if base in (0x40010000, 0x40013000):
            assert self.clocked, "a device without its clock"
        if address == 0x40003000:
            if value == 0xCCCC or (value == 0xAAAA and self.bite is not None):
                self.bite = self.now + self.period()
            self.unlocked = value == 0x5555
        elif address in (0x40003004, 0x40003008):
            assert self.unlocked
            self.watchdog[(address - 0x40003004) // 4] = value
        elif address == 0x40021018:
            assert value & 0x400D == 0x400D
            self.clocked = True
        elif address == 0x4002101C:
            self.power_clocked = bool(value >> 28 & 1)
        elif address == 0x40007000:
            assert self.power_clocked and value == 1
            self.power = value
        elif address == 0xE000F000:
            self.systick, self.started = value, self.now
        elif address == 0xE000ED10:
            if value & 0x20:
                self.event = True
            self.sctlr = value
        elif address == 0x40010404:
            self.exti["event"] = value
        elif address == 0x4001040C:
            self.exti["fall"] = value
        elif address == 0x40010004:
            assert value == 0x02000000
        elif address == 0x40013808:
            self.byte_time = 10 * value
            assert abs(8000000 / value / 115200 - 1) < 0.015
        elif address == 0x4001380C:
            assert value == 0x2008
        elif address == 0x40013804:
            assert self.now >= self.free - self.byte_time, "the UART cannot take a byte yet"
            assert self.config("A", 9) == 10
            self.free = max(self.free, self.now) + self.byte_time
            self.sent.append((self.free, value & 0xFF))
        else:
            for port, start in (("A", 0x40010800), ("B", 0x40010C00)):
                if start <= address < start + 0x18:
                    registers, n = self.gpio[port], (address - start) // 4
                    if n == 4:
                        registers[3] = registers[3] & ~(value >> 16) | value & 0xFFFF
                    elif n == 5:
                        registers[3] &= ~value
                    else:
                        registers[n] = value
                    if port == "A" and n == 1:
                        assert value & 0x0FF00000 == 0x08800000, "the pins for debugging"
                    self.update()
                    return
            raise AssertionError(f"write to {address:#x}")

    def period(self):
        assert self.watchdog[0] == 4
        return int(self.watchdog[1] * 64 / self.lsi * 8000000)

    def wait(self, *_):
        assert self.sctlr & 8, "it waits for an interrupt, and there are none"
        if self.event:
            self.event = False
            return
        assert self.sctlr & 4 and self.power == 1, "it sleeps without Stop"
        assert self.low_columns() == set(range(8)), "a key could not wake it"
        assert self.now >= self.free, "the UART stops in the middle of a byte"
        start = self.now
        while not self.event:
            if not self.contacts and self.end < self.bite:
                self.now = self.end
                break
            if not self.contacts or self.contacts[0][0] >= self.bite:
                self.now, self.bite = self.bite, None
                self.bitten = True
                break
            self.now = max(self.now, self.contacts[0][0])
            self.pass_time(0)
        self.stopped += self.now - start
        if self.event:
            self.event = False
            self.pass_time(100)  # the oscillator starts
            self.started += self.now - start  # its counter stood still
        else:
            self.uc.emu_stop()

    # ------------------------------------ all ------------------------------------
    def run(self, end):
        self.end = end
        self.all = list(self.contacts)
        while self.now < end:
            self.gpio = {p: [0x44444444, 0x48844444 if p == "A" else 0x44444444, 0, 0x2000 if p == "A" else 0] for p in "AB"}
            self.exti = {"event": 0, "fall": 0}
            self.level, self.changed = [True] * 8, [-10**9] * 8
            self.clocked = self.power_clocked = self.event = self.unlocked = self.bitten = False
            self.sctlr = self.systick = self.power = self.free = 0
            self.watchdog, self.bite, self.byte_time = [0, 0xFFF], None, 0
            self.failure = None
            self.uc = uc = Uc(UC_ARCH_RISCV, UC_MODE_RISCV32)
            uc.mem_map(0, 0x10000)
            uc.mem_write(0, self.image)
            uc.mem_map(0x20000000, 0x5000)
            uc.mem_write(0x20000000, random.randbytes(0x5000))
            for base, size in ((0x40003000, 0x1000), (0x40007000, 0x1000), (0x40010000, 0x1000), (0x40013000, 0x1000),
                               (0x40021000, 0x1000), (0xE000E000, 0x1000), (0xE000F000, 0x1000)):
                uc.mmio_map(base, size, self.guard(self.read), base, self.guard(self.write), base)
            for at in wfi:
                uc.hook_add(UC_HOOK_CODE, self.guard(self.wait), begin=at, end=at)
            pc = 0
            while self.now < end and not self.bitten and not self.failure:
                uc.emu_start(pc, 0xFFFF, count=200000)
                pc = uc.reg_read(UC_RISCV_REG_PC)
            if self.failure:
                raise self.failure
            self.resets += self.bitten
        return self

    def guard(self, function):
        def guarded(*arguments):
            try:
                return function(*arguments)
            except BaseException as e:  # unicorn would swallow it
                self.failure = self.failure or e
                self.uc.emu_stop()
                return 0
        return guarded

    def typed(self):
        """What the driver on the other side makes of it, without repetitions"""
        k, keys = Keyboard(), []
        lib.gn_keyboard_init(ctypes.byref(k))
        at = 0
        for when, byte in self.sent:
            when //= MS
            while at < when:
                at = min(at + 50, when)
                lib.gn_keyboard_run(ctypes.byref(k), at)
            key = lib.gn_keyboard_push(ctypes.byref(k), byte, when)
            if key:
                keys.append(key)
        return keys

    def reports(self):
        data = [b for _, b in self.sent]
        assert all(a ^ b == 0xFF for a, b in zip(data[::2], data[1::2]))
        return [(t, a & 63, a >> 6 & 1) for (t, a), _ in zip(self.sent[::2], self.sent[1::2])]


    def changes(self):
        """The reports without those that only say again that a key is down"""
        down, changes = set(), []
        for t, key, d in self.reports():
            if (key in down) != bool(d):
                (down.add if d else down.discard)(key)
                changes.append((t, key, d))
        return changes


def bounce(at, key, closed, r):
    """A contact bounces for up to 4 ms"""
    times = sorted(r.sample(range(at, at + 4 * MS), 2 * r.randrange(4)))
    return [(at, key, closed)] + [(t, key, closed ^ (i % 2 == 0)) for i, t in enumerate(times)]


class Test(unittest.TestCase):
    def test_every_key(self):
        """Each is the one of docs/keyboard.md, is reported once, soon, and nothing else is."""
        r = random.Random(1)
        contacts = []
        for key in range(64):
            contacts += bounce((20 + 60 * key) * MS, key, True, r) + bounce((50 + 60 * key) * MS, key, False, r)
        chip = Chip(contacts).run(4000 * MS)
        reports = chip.changes()
        self.assertEqual([(k, d) for _, k, d in reports], [(k, d) for k in range(64) for d in (1, 0)])
        for (t, k, d) in reports:
            late = t / MS - (20 + 60 * k + (0 if d else 30))
            self.assertTrue(4 < late < 12, late)
        self.assertGreater(chip.stopped, 1000 * MS)

    def test_typing(self):
        """Fast, with the next key down before the last is up"""
        layout = "qwertyuıopğüasdfghjklşi\r^zxcvbnmöç."
        text = "gridnet çalışıyor.ığdır şöför" * 3
        r, contacts, at = random.Random(2), [], 30
        for c in text:
            key = 38 if c == " " else layout.index(c)
            contacts += bounce(at * MS, key, True, r) + bounce((at + 45) * MS, key, False, r)
            at += r.randrange(30, 80)
        chip = Chip(sorted(contacts)).run((at + 100) * MS)
        self.assertEqual("".join(map(chr, chip.typed())), text)

    def test_shift_and_many(self):
        """Shift is held, ten keys more at once, and none seems to be down that is not."""
        keys = [0, 1, 8, 9, 2, 10, 17, 63, 54, 45]
        contacts = [(20 * MS, 24, True)] + [((40 + 10 * i) * MS, k, True) for i, k in enumerate(keys)]
        contacts += [((400 + 10 * i) * MS, k, False) for i, k in enumerate(keys + [24])]
        chip = Chip(contacts).run(700 * MS)
        reports = chip.reports()
        self.assertEqual({k for _, k, _ in reports}, {24, *keys})
        self.assertEqual("".join(map(chr, chip.typed()))[:2], "QW")
        for key in keys + [24]:  # again once in 100 ms
            times = [t / MS for t, k, d in reports if k == key and d]
            self.assertTrue(all(0 < b - a < 110 for a, b in zip(times, times[1:])))
            self.assertGreaterEqual(len(times), 3)

    def test_all_at_once(self):
        chip = Chip([(20 * MS, k, True) for k in range(64)] + [(300 * MS, k, False) for k in range(64)]).run(600 * MS)
        last = {k: d for _, k, d in chip.reports()}
        self.assertEqual(last, {k: 0 for k in range(64)})

    def test_held(self):
        """Longer than the watchdog waits"""
        chip = Chip([(20 * MS, 35, True), (7000 * MS, 35, False)]).run(7100 * MS)
        self.assertEqual([d for _, _, d in chip.changes()], [1, 0])
        self.assertEqual(chip.resets, 0)

    def test_nights(self):
        """It stops, the watchdog starts it anew, and a key is seen at any moment, also while it goes to sleep."""
        for lsi in (30000, 40000, 60000):
            r = random.Random(lsi)
            contacts, at = [], 0
            for _ in range(40):
                at += r.choice((r.randrange(20 * MS, 80 * MS), r.randrange(20 * MS, 20000 * MS)))
                contacts += [(at, 38, True), (at + 30 * MS, 38, False)]
                at += 30 * MS
            chip = Chip(contacts)
            chip.lsi = lsi
            chip.run(at + 100 * MS)
            self.assertEqual([d for _, _, d in chip.changes()], [1, 0] * 40)
            self.assertGreater(chip.resets, 10)
            self.assertGreater(chip.stopped, 0.95 * chip.now)

    def test_going_to_sleep(self):
        """A key that goes down within the few µs in which it stops"""
        one = Chip([(20 * MS, 5, True), (60 * MS, 5, False)]).run(100 * MS)
        released = one.reports()[-1][0]
        for shift in range(-12000, 6000, 97):
            at = released + shift
            chip = Chip([(20 * MS, 5, True), (60 * MS, 5, False), (at, 12, True), (at + 30 * MS, 12, False)]).run(at + 60 * MS)
            self.assertEqual([(k, d) for _, k, d in chip.changes() if k == 12], [(12, 1), (12, 0)], shift)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0], "-v", *sys.argv[1:]])
