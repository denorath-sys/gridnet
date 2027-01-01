# SPDX-License-Identifier: GPL-3.0-only
"""The frames of docs/console.md, against another implementation of them."""

import ctypes
import hashlib
import pathlib
import random
import re
import unittest

from test_against_simulator import CAddr, lib

from gridnet_sim.crc16 import crc16_ccitt_false

DOC = pathlib.Path(__file__).parents[2] / "docs" / "console.md"
MAX = 252
WRITE = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t)


class CLine(ctypes.Structure):
    _fields_ = [("len", ctypes.c_uint16), ("buf", ctypes.c_uint8 * (MAX + 3))]


lib.gn_wire_send.argtypes = [ctypes.c_char_p, ctypes.c_size_t, WRITE, ctypes.c_void_p]
lib.gn_wire_send.restype = None
lib.gn_line_push.argtypes = [ctypes.POINTER(CLine), ctypes.c_uint8]
lib.gn_line_push.restype = ctypes.c_size_t
lib.gn_console_fingerprint.argtypes = [CAddr, ctypes.c_char_p, ctypes.c_char_p]
lib.gn_console_fingerprint.restype = None


def encode(frame):
    data = frame + crc16_ccitt_false(frame).to_bytes(2, "big")
    return b"\0" + b"".join(bytes([len(part) + 1]) + part for part in data.split(b"\0")) + b"\0"


def c_encode(frame):
    out = []
    lib.gn_wire_send(ctypes.create_string_buffer(frame, len(frame) + 2), len(frame),
                     WRITE(lambda _, data, size: out.append(bytes(data[:size]))), None)
    return b"".join(out)


def c_decode(line, data):
    frames = []
    for byte in data:
        size = lib.gn_line_push(ctypes.byref(line), byte)
        if size:
            frames.append(bytes(line.buf[:size]))
    return frames


def fingerprint(address, key):
    digest = hashlib.sha512(b"gridnet fingerprint v1" + address + key).digest()
    return " ".join("%04d" % (int.from_bytes(digest[i:i + 2], "big") % 10000) for i in range(0, 12, 2))


class TestConsole(unittest.TestCase):
    def frames(self, rng, count):
        for _ in range(count):
            size = rng.choice([2, 3, MAX - 1, MAX, rng.randint(2, MAX)])
            yield bytes(rng.choice([0, 0, 1, 255, rng.randrange(256)]) if rng.random() < 0.5
                        else rng.randrange(1, 256) for _ in range(size))

    def test_frames(self):
        rng, line = random.Random(1), CLine()
        for frame in self.frames(rng, 3000):
            wire = c_encode(frame)
            self.assertEqual(wire, encode(frame))
            self.assertEqual(wire.count(0), 2)
            self.assertEqual(c_decode(line, wire), [frame])
        self.assertEqual(c_decode(line, encode(b"") + encode(b"\x02")), [])  # no frame has less than two bytes
        full = bytes([1]) * MAX
        self.assertEqual(c_decode(line, c_encode(full)), [full])

    def test_after_a_damaged_frame_the_next_is_read(self):
        rng, line = random.Random(2), CLine()
        accepted = 0
        for frame in self.frames(rng, 3000):
            wire = bytearray(encode(frame))
            for _ in range(rng.randint(1, 3)):
                at = rng.randrange(1, len(wire))
                if rng.random() < 0.5:
                    wire[at] ^= rng.randrange(1, 256)
                else:
                    del wire[at]
            junk = bytes(rng.randrange(1, 256) for _ in range(rng.choice([0, 5, 700])))
            *damaged, good = c_decode(line, bytes(wire) + junk + encode(b"\x02\x07"))
            self.assertEqual(good, b"\x02\x07")
            accepted += damaged not in ([], [frame])
        self.assertLessEqual(accepted, 1)  # a CRC of 16 bits lets one in 65,536 through

    def test_examples_in_the_document(self):
        text = DOC.read_text(encoding="utf-8")
        examples = re.findall(r"^((?:[0-9A-F]{2} )+) +(→|←)", text, re.M)
        self.assertEqual(len(examples), 6)
        for example, _ in examples:
            wire, line = bytes.fromhex(example), CLine()
            [frame] = c_decode(line, wire)
            self.assertEqual(encode(frame), wire)

    def test_fingerprint(self):
        rng = random.Random(3)
        for _ in range(200):
            address, key = rng.randbytes(4), rng.randbytes(32)
            out = ctypes.create_string_buffer(12)
            lib.gn_console_fingerprint(CAddr((ctypes.c_uint8 * 4)(*address)), key, out)
            groups = [int.from_bytes(out.raw[i:i + 2], "big") for i in range(0, 12, 2)]
            self.assertEqual(" ".join("%04d" % g for g in groups), fingerprint(address, key))
        text = DOC.read_text(encoding="utf-8")
        self.assertIn(fingerprint(bytes([1, 3, 7, 12]), bytes(range(32))), text)


if __name__ == "__main__":
    unittest.main()
