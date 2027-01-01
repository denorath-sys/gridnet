# SPDX-License-Identifier: GPL-3.0-only
import unittest

from gridnet_sim.address import BROADCAST, Address
from gridnet_sim.crc16 import crc16_ccitt_false
from gridnet_sim.packet import MAX_BODY, MAX_PAYLOAD, MAX_SIGNED_PAYLOAD, MessageType, Packet, PacketError, PREAMBLE, SYNC


class TestAddress(unittest.TestCase):
    def test_parse_and_format_round_trip(self):
        addr = Address.parse("01.03.07.12")
        self.assertEqual(str(addr), "01.03.07.12")
        self.assertEqual(addr.to_bytes(), bytes([1, 3, 7, 12]))

    def test_from_bytes_round_trip(self):
        addr = Address.from_bytes(bytes([1, 3, 7, 12]))
        self.assertEqual(addr, Address.parse("01.03.07.12"))

    def test_broadcast_is_all_ff(self):
        self.assertEqual(BROADCAST.to_bytes(), b"\xff\xff\xff\xff")

    def test_ordering_matches_numeric_address(self):
        self.assertLess(Address.parse("01.03.07.11"), Address.parse("01.03.07.12"))
        self.assertLess(Address.parse("01.03.06.99"), Address.parse("01.03.07.01"))

    def test_out_of_range_component_rejected(self):
        with self.assertRaises(ValueError):
            Address(1, 3, 7, 256)


class TestPacket(unittest.TestCase):
    def setUp(self):
        self.src = Address.parse("01.03.07.11")
        self.dst = Address.parse("01.03.07.12")

    def test_encode_decode_round_trip(self):
        pkt = Packet(src=self.src, dst=self.dst, seq=42, type=MessageType.MSG, payload=b"hello")
        frame = pkt.encode()
        decoded = Packet.decode(frame)
        self.assertEqual(decoded.src, self.src)
        self.assertEqual(decoded.dst, self.dst)
        self.assertEqual(decoded.seq, 42)
        self.assertEqual(decoded.type, MessageType.MSG)
        self.assertEqual(decoded.payload, b"hello")

    def test_empty_payload_round_trips(self):
        pkt = Packet(src=self.src, dst=self.dst, seq=1, type=MessageType.ACK, payload=b"")
        decoded = Packet.decode(pkt.encode())
        self.assertEqual(decoded.payload, b"")

    def test_max_payload_round_trips(self):
        payload = bytes(range(MAX_PAYLOAD))
        pkt = Packet(src=self.src, dst=self.dst, seq=1, type=MessageType.APP_DATA, payload=payload)
        decoded = Packet.decode(pkt.encode())
        self.assertEqual(decoded.payload, payload)

    def test_payload_over_max_rejected(self):
        with self.assertRaises(ValueError):
            Packet(src=self.src, dst=self.dst, seq=1, type=MessageType.MSG, payload=b"x" * (MAX_PAYLOAD + 1))

    def test_longest_packets_fit_the_modem(self):
        """ST7580, UM0932 table 39: 251 bytes, without preamble and sync."""
        for payload, signature in ((MAX_PAYLOAD, b""), (MAX_SIGNED_PAYLOAD, bytes(64))):
            pkt = Packet(src=self.src, dst=self.dst, seq=1, type=MessageType.BROADCAST, payload=bytes(payload))
            self.assertEqual(len(pkt.with_signature(signature).encode()) - 4, MAX_BODY)
        with self.assertRaises(ValueError):
            Packet(src=self.src, dst=self.dst, seq=1, type=MessageType.MSG,
                   payload=bytes(MAX_SIGNED_PAYLOAD + 1), signature=bytes(64))

    def test_length_that_does_not_match_the_frame_is_rejected(self):
        """Including a LEN of thousands with a CRC to match, which used to get
        past the decoder's own checks and raise the wrong exception."""
        body = Packet(src=self.src, dst=self.dst, seq=1, type=MessageType.MSG, payload=b"hello").encode()[4:-2]
        long = (3000).to_bytes(2, "big") + body[2:19] + bytes(3000)
        for bad in (body + b"x", body[:-1], long):
            frame = PREAMBLE + SYNC + bad + crc16_ccitt_false(bad).to_bytes(2, "big")
            with self.assertRaises(PacketError):
                Packet.decode(frame)

    def test_corrupted_frame_fails_crc(self):
        pkt = Packet(src=self.src, dst=self.dst, seq=1, type=MessageType.MSG, payload=b"hello")
        frame = bytearray(pkt.encode())
        frame[-1] ^= 0xFF
        with self.assertRaises(PacketError):
            Packet.decode(bytes(frame))

    def test_bad_preamble_rejected(self):
        pkt = Packet(src=self.src, dst=self.dst, seq=1, type=MessageType.MSG, payload=b"hello")
        frame = bytearray(pkt.encode())
        frame[0] ^= 0xFF
        with self.assertRaises(PacketError):
            Packet.decode(bytes(frame))

    def test_seq_out_of_range_rejected(self):
        with self.assertRaises(ValueError):
            Packet(src=self.src, dst=self.dst, seq=2**32, type=MessageType.MSG)

    def test_seq_is_four_bytes(self):
        pkt = Packet(src=self.src, dst=self.dst, seq=0xDEADBEEF, type=MessageType.MSG)
        self.assertEqual(Packet.decode(pkt.encode()).seq, 0xDEADBEEF)

    def test_frame_overhead_matches_the_spec(self):
        """docs/routing.md: a beacon is 25 bytes on air, 89 signed."""
        beacon = Packet(src=self.src, dst=self.dst, seq=1, type=MessageType.BEACON)
        self.assertEqual(len(beacon.encode()), 25)
        signed = Packet(src=self.src, dst=self.dst, seq=1, type=MessageType.BEACON, signature=bytes(64))
        self.assertEqual(len(signed.encode()), 89)

    def test_flags_round_trip_and_do_not_disturb_the_type(self):
        sig = bytes(range(64))
        for signature in (b"", sig):
            pkt = Packet(src=self.src, dst=self.dst, seq=1, type=MessageType.GAME_ACTION,
                         payload=b"hello", signature=signature)
            for sent in (pkt, pkt.as_relayed(), pkt.as_relayed(self.dst)):
                self.assertEqual(Packet.decode(sent.encode()), sent)

    def test_truncated_signature_rejected(self):
        frame = Packet(src=self.src, dst=self.dst, seq=1, type=MessageType.BEACON, signature=bytes(64)).encode()
        with self.assertRaises(PacketError):
            Packet.decode(frame[:-10])

    def test_wrong_size_signature_rejected(self):
        with self.assertRaises(ValueError):
            Packet(src=self.src, dst=self.dst, seq=1, type=MessageType.MSG, signature=b"short")

    def test_key_is_src_and_seq(self):
        pkt = Packet(src=self.src, dst=self.dst, seq=7, type=MessageType.MSG)
        self.assertEqual(pkt.key(), (self.src, 7))


if __name__ == "__main__":
    unittest.main()
