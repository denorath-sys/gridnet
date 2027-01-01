# SPDX-License-Identifier: GPL-3.0-only
"""Holds firmware/src/protocol to tools/protocol-sim: same packets, same bytes,
same verdict on damaged ones. Run through the Makefile, which builds the code."""

import ctypes
import pathlib
import random
import sys
import unittest

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "tools" / "protocol-sim"))

from gridnet_sim.address import Address  # noqa: E402
from gridnet_sim.crc16 import crc16_ccitt_false  # noqa: E402
from gridnet_sim.packet import (  # noqa: E402
    MAX_BODY, MAX_PAYLOAD, MAX_SIGNED_PAYLOAD, PREAMBLE, SYNC, MessageType, Packet, PacketError,
)

PREFIX = PREAMBLE + SYNC
ERR_LENGTH, ERR_CRC, ERR_TYPE, ERR_SPACE = -1, -2, -3, -4

lib = ctypes.CDLL(str(HERE / "build" / "libgridnet.so"))


class CAddr(ctypes.Structure):
    _fields_ = [("b", ctypes.c_uint8 * 4)]


class CPacket(ctypes.Structure):
    _fields_ = [
        ("src", CAddr), ("dst", CAddr), ("next", CAddr), ("seq", ctypes.c_uint32), ("type", ctypes.c_uint8),
        ("relayed", ctypes.c_bool), ("payload_len", ctypes.c_uint8),
        ("payload", ctypes.POINTER(ctypes.c_uint8)), ("signature", ctypes.POINTER(ctypes.c_uint8)),
    ]


class CStream(ctypes.Structure):
    _fields_ = [("len", ctypes.c_uint16), ("taken", ctypes.c_uint16), ("idle", ctypes.c_bool),
                ("buf", ctypes.c_uint8 * (4 + MAX_BODY))]


lib.gn_packet_encode.argtypes = [ctypes.POINTER(CPacket), ctypes.c_char_p, ctypes.c_size_t]
lib.gn_packet_signed_content.argtypes = lib.gn_packet_encode.argtypes
lib.gn_packet_decode.argtypes = [ctypes.POINTER(CPacket), ctypes.c_char_p, ctypes.c_size_t]
lib.gn_packet_relay.argtypes = [ctypes.c_char_p, ctypes.c_size_t, CAddr]
lib.gn_packet_relay.restype = None
lib.gn_stream_push.argtypes = [ctypes.POINTER(CStream), ctypes.c_uint8]
lib.gn_stream_next.argtypes = [ctypes.POINTER(CStream), ctypes.POINTER(CPacket)]
lib.gn_stream_next.restype = ctypes.c_bool


def c_addr(addr):
    return CAddr((ctypes.c_uint8 * 4)(*addr.to_bytes()))


def to_c(pkt):
    def pointer(data):
        return ctypes.cast(ctypes.create_string_buffer(data, len(data)), ctypes.POINTER(ctypes.c_uint8))

    return CPacket(
        c_addr(pkt.src), c_addr(pkt.dst), c_addr(pkt.next_hop), pkt.seq, int(pkt.type), pkt.relayed, len(pkt.payload),
        pointer(pkt.payload) if pkt.payload else None, pointer(pkt.signature) if pkt.signature else None,
    )


def from_c(c):
    return Packet(
        src=Address(*c.src.b), dst=Address(*c.dst.b), seq=c.seq, type=MessageType(c.type),
        payload=bytes(c.payload[:c.payload_len]), signature=bytes(c.signature[:64]) if c.signature else b"",
        relayed=c.relayed, next_hop=Address(*c.next.b),
    )


def c_encode(pkt, size=MAX_BODY, function=lib.gn_packet_encode):
    out = ctypes.create_string_buffer(size)
    n = function(ctypes.byref(to_c(pkt)), out, size)
    return out.raw[:n] if n >= 0 else n


def c_decode(body):
    buffer, c = ctypes.create_string_buffer(body, len(body)), CPacket()
    error = lib.gn_packet_decode(ctypes.byref(c), buffer, len(body))
    return error or from_c(c)


def sim_decode(body):
    try:
        return Packet.decode(PREFIX + body)
    except PacketError:
        return None


class Case(unittest.TestCase):
    def setUp(self):
        self.rng = random.Random(2024)

    def packet(self, max_payload=MAX_PAYLOAD):
        r = self.rng
        signature = r.randbytes(64) if r.random() < 0.5 else b""
        limit = min(max_payload, MAX_SIGNED_PAYLOAD if signature else MAX_PAYLOAD)
        size = r.choice([0, 1, limit, r.randint(0, limit)])
        return Packet(
            src=Address(*r.randbytes(4)), dst=Address(*r.randbytes(4)), next_hop=Address(*r.randbytes(4)),
            seq=r.choice([0, 1, 2**31, 2**32 - 1, r.getrandbits(32)]), type=r.choice(list(MessageType)),
            payload=r.randbytes(size), signature=signature, relayed=r.random() < 0.5,
        )


class TestPackets(Case):
    def test_example_in_the_specification(self):
        """docs/protocol.md, byte for byte."""
        pkt = Packet(src=Address.parse("01.03.07.12"), dst=Address.parse("01.03.07.15"), seq=258,
                     type=MessageType.GAME_STATE, payload=b"HI", next_hop=Address.parse("01.03.07.14"))
        spec = (HERE.parents[1] / "docs" / "protocol.md").read_text(encoding="utf-8")
        for body in (c_encode(pkt), pkt.encode()[4:]):
            self.assertTrue(body.hex(" ").upper() in spec, body.hex(" "))

    def test_same_bytes(self):
        for _ in range(5000):
            pkt = self.packet()
            self.assertEqual(PREFIX + c_encode(pkt), pkt.encode())

    def test_reads_what_the_simulator_writes(self):
        for _ in range(5000):
            pkt = self.packet()
            self.assertEqual(c_decode(pkt.encode()[4:]), pkt)

    def test_same_verdict_on_damaged_packets(self):
        r, accepted, seen = self.rng, 0, set()
        for _ in range(20000):
            body = bytearray(self.packet(max_payload=40).encode()[4:])
            for _ in range(r.randint(1, 3)):
                body[r.choice([0, 1, 18, r.randrange(len(body))])] = r.randrange(256)
            body = body[:len(body) + r.choice([0, 0, 0, -1, -30])] + bytes(r.choice([0, 0, 0, 1, 230]))
            if len(body) > 2 and r.random() < 0.8:
                body[-2:] = crc16_ccitt_false(bytes(body[:-2])).to_bytes(2, "big")
            ours, theirs = c_decode(bytes(body)), sim_decode(bytes(body))
            if theirs is None:
                self.assertIsInstance(ours, int, body.hex())
                seen.add(ours)
            else:
                self.assertEqual(ours, theirs)
                accepted += 1
        self.assertGreater(accepted, 500)
        self.assertEqual(seen, {ERR_LENGTH, ERR_CRC, ERR_TYPE})

    def test_relay_changes_only_what_it_may(self):
        for _ in range(2000):
            pkt, onward = self.packet(), Address(*self.rng.randbytes(4))
            frame = pkt.encode()[4:]
            buffer = ctypes.create_string_buffer(frame, len(frame))
            lib.gn_packet_relay(buffer, len(frame), c_addr(onward))
            self.assertEqual(PREFIX + buffer.raw, pkt.as_relayed(onward).encode())

    def test_same_bytes_are_signed(self):
        for _ in range(2000):
            pkt = self.packet(max_payload=MAX_SIGNED_PAYLOAD)
            for sent in (pkt, pkt.as_relayed(pkt.dst)):
                self.assertEqual(c_encode(sent, function=lib.gn_packet_signed_content), pkt.signed_content())

    def test_too_long_or_unknown_is_not_sent(self):
        pkt = to_c(Packet(src=Address(1, 1, 1, 1), dst=Address(1, 1, 1, 2), seq=1, type=MessageType.MSG,
                          payload=bytes(MAX_SIGNED_PAYLOAD), signature=bytes(64)))
        out = ctypes.create_string_buffer(400)
        self.assertEqual(lib.gn_packet_encode(ctypes.byref(pkt), out, 400), MAX_BODY)
        pkt.payload_len += 1
        self.assertEqual(lib.gn_packet_encode(ctypes.byref(pkt), out, 400), ERR_LENGTH)
        self.assertEqual(lib.gn_packet_signed_content(ctypes.byref(pkt), out, 400), ERR_LENGTH)
        pkt.payload_len = 0
        for bad in (0, 8, 0x0F, 0x13, 0x41, 0x81):
            pkt.type = bad
            self.assertEqual(lib.gn_packet_encode(ctypes.byref(pkt), out, 400), ERR_TYPE)


class TestStream(Case):
    def setUp(self):
        super().setUp()
        self.stream = CStream()
        lib.gn_stream_init(ctypes.byref(self.stream))

    def take(self):
        got, c = [], CPacket()
        while lib.gn_stream_next(ctypes.byref(self.stream), ctypes.byref(c)):
            got.append(from_c(c))
        return got

    def feed(self, data):
        got = []
        for byte in data:
            lib.gn_stream_push(ctypes.byref(self.stream), byte)
            got += self.take()
        return got

    def quiet(self):
        lib.gn_stream_idle(ctypes.byref(self.stream))
        return self.take()

    def test_each_packet_arrives_with_its_last_byte(self):
        for _ in range(300):
            pkt = self.packet()
            frame = pkt.encode()
            self.assertEqual(self.feed(frame[:-1]), [])
            self.assertEqual(self.feed(frame[-1:]), [pkt])

    def test_extra_preamble_bytes(self):
        pkt = self.packet()
        self.assertEqual(self.feed(b"\xaa" * 7 + pkt.encode()), [pkt])

    def test_lost_and_damaged_bytes_cost_only_their_own_packet(self):
        """The packets around it arrive, including those the receiver at first
        mistook for the rest of the damaged one."""
        r = self.rng
        for _ in range(300):
            before, victim, *after = [self.packet() for _ in range(4)]
            broken = bytearray(victim.encode())
            for _ in range(r.randint(1, 5)):
                if r.random() < 0.5:
                    del broken[r.randrange(len(broken))]
                else:
                    broken[r.randrange(len(broken))] ^= r.randint(1, 255)
            got = self.feed(before.encode() + broken + b"".join(p.encode() for p in after)) + self.quiet()
            self.assertEqual([p for p in got if p != victim], [before, *after])

    def test_impossible_length_is_not_waited_for(self):
        pkt = self.packet(max_payload=20)  # short, so that a full buffer does not hide it
        for length in (b"\xff\xff", b"\x00\xe7"):  # 65535, and one more than fits
            self.assertEqual(self.feed(PREFIX + length + pkt.encode()), [pkt])

    def test_packet_behind_a_truncated_one_is_there_once_the_line_is_quiet(self):
        long = Packet(src=Address(1, 1, 1, 1), dst=Address(1, 1, 1, 2), seq=1, type=MessageType.MSG, payload=bytes(230))
        short = Packet(src=Address(1, 1, 1, 1), dst=Address(1, 1, 1, 2), seq=2, type=MessageType.IDENT_REQ)
        self.assertEqual(self.feed(long.encode()[:50] + short.encode() + short.encode()), [])
        self.assertEqual(self.quiet(), [short, short])
        self.assertEqual(self.feed(short.encode()), [short])


if __name__ == "__main__":
    unittest.main()
