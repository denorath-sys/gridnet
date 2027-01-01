# SPDX-License-Identifier: GPL-3.0-only
"""GRIDNET packet framing (docs/protocol.md).

Wire format:

    [AA AA AA] [55] [LEN 2B] [SRC 4B] [DST 4B] [NEXT 4B] [SEQ 4B] [TYPE 1B] [PAYLOAD] [SIG 64B?] [CRC16 2B]
     preamble    sync   len     source    dest    next hop    seq      type      data    if SIGNED   checksum

TYPE byte:  [7] SIGNED   [6] RELAYED   [5:0] type code

NEXT names the one station meant to act on this transmission: DST itself when
it is in earshot, a relay when it is not, or FF.FF.FF.FF for a flood. Like the
RELAYED flag it is rewritten at every hop, so neither may be signed.

LEN is the payload length and does not count the signature. CRC16 is computed
over everything from LEN through the signature inclusive. Multi-byte fields are
big-endian. firmware/src/protocol/ is the same thing in C, and firmware/tests/
holds the two to each other.

Preamble and sync are the link's business: on the powerline the modem sends its
own, and what it is handed is LEN through CRC16. It takes 251 bytes of that at
most, which is where the payload limits come from.

A signature covers LEN, SRC, DST, SEQ, TYPE with RELAYED clear, and PAYLOAD.
This module only carries it; auth.py makes and judges them.
"""

from __future__ import annotations

import hashlib
import struct
from dataclasses import dataclass, field, replace
from enum import IntEnum
from typing import Optional

from .address import BROADCAST, Address
from .crc16 import crc16_ccitt_false

PREAMBLE = b"\xaa\xaa\xaa"
SYNC = b"\x55"
SIGNATURE_SIZE = 64
KEY_SIZE = 32
TAG_SIZE = 16  # what sealing adds to a payload
HEADER_SIZE = 19  # LEN + SRC + DST + NEXT + SEQ + TYPE
MAX_BODY = 251  # LEN through CRC16: the ST7580's PHY_DataIndication (UM0932 table 39)
MAX_PAYLOAD = MAX_BODY - HEADER_SIZE - 2
MAX_SIGNED_PAYLOAD = MAX_PAYLOAD - SIGNATURE_SIZE
TYPE_OFFSET = len(PREAMBLE) + len(SYNC) + HEADER_SIZE - 1  # of the TYPE byte within a frame

FLAG_SIGNED = 0x80
FLAG_RELAYED = 0x40
TYPE_CODE_MASK = 0x3F


class MessageType(IntEnum):
    MSG = 0x01
    ACK = 0x02
    BROADCAST = 0x03
    ROUTE = 0x04
    IDENT = 0x05
    IDENT_REQ = 0x06
    BEACON = 0x07
    APP_DATA = 0x10
    GAME_STATE = 0x11
    GAME_ACTION = 0x12


class PacketError(ValueError):
    """Raised on malformed framing or a CRC mismatch."""


# Encrypted between sender and recipient, always (docs/threat-model.md D10).
SEALED_TYPES = frozenset({MessageType.MSG, MessageType.APP_DATA})


@dataclass
class Packet:
    src: Address
    dst: Address
    seq: int
    type: MessageType
    payload: bytes = field(default=b"")
    signature: bytes = field(default=b"")  # empty, or exactly SIGNATURE_SIZE bytes
    relayed: bool = False
    next_hop: Address = BROADCAST  # BROADCAST means flood

    def __post_init__(self) -> None:
        if not 0 <= self.seq <= 0xFFFFFFFF:
            raise ValueError(f"seq={self.seq} out of range 0..2**32-1")
        if len(self.signature) not in (0, SIGNATURE_SIZE):
            raise ValueError(f"signature is {len(self.signature)} bytes, must be 0 or {SIGNATURE_SIZE}")
        limit = MAX_SIGNED_PAYLOAD if self.signature else MAX_PAYLOAD
        if len(self.payload) > limit:
            raise ValueError(f"payload is {len(self.payload)} bytes, max is {limit}")

    def as_relayed(self, next_hop: Address = BROADCAST) -> "Packet":
        """The copy a relay transmits: only the per-hop fields differ."""
        return replace(self, relayed=True, next_hop=next_hop)

    def with_signature(self, signature: bytes) -> "Packet":
        return replace(self, signature=signature)

    def signed_content(self) -> bytes:
        """What a signature covers: everything a relay does not rewrite."""
        return (
            struct.pack(">H", len(self.payload)) + self.src.to_bytes() + self.dst.to_bytes()
            + struct.pack(">IB", self.seq, int(self.type) | FLAG_SIGNED) + self.payload
        )

    @property
    def is_sealed(self) -> bool:
        """Is the payload encrypted? A MSG or APP_DATA always is, so there is
        no flag to clear, and the ACK of one is told by its length."""
        if self.type == MessageType.ACK:
            return len(self.payload) == 4 + TAG_SIZE
        return self.type in SEALED_TYPES

    @property
    def is_presence(self) -> bool:
        """A call to everybody that says nothing: only that its sender is there."""
        return self.type == MessageType.BROADCAST and len(self.payload) == KEY_SIZE

    def offered_key(self) -> Optional[bytes]:
        """The public key a packet brings along: IDENT is nothing else, and a
        BROADCAST carries one in front of its text because an emergency is a
        bad moment to have to ask for it."""
        if self.type not in (MessageType.IDENT, MessageType.BROADCAST) or len(self.payload) < KEY_SIZE:
            return None
        return self.payload[:KEY_SIZE]

    def encode(self) -> bytes:
        type_byte = int(self.type)
        if self.signature:
            type_byte |= FLAG_SIGNED
        if self.relayed:
            type_byte |= FLAG_RELAYED
        body = (
            struct.pack(">H", len(self.payload))
            + self.src.to_bytes()
            + self.dst.to_bytes()
            + self.next_hop.to_bytes()
            + struct.pack(">I", self.seq)
            + struct.pack("B", type_byte)
            + self.payload
            + self.signature
        )
        crc = crc16_ccitt_false(body)
        return PREAMBLE + SYNC + body + struct.pack(">H", crc)

    @classmethod
    def decode(cls, data: bytes) -> "Packet":
        if len(data) < len(PREAMBLE) + len(SYNC) + HEADER_SIZE + 2:
            raise PacketError(f"frame too short: {len(data)} bytes")
        if data[: len(PREAMBLE)] != PREAMBLE:
            raise PacketError("bad preamble")
        offset = len(PREAMBLE)
        if data[offset : offset + 1] != SYNC:
            raise PacketError("bad sync byte")
        offset += 1

        (payload_len,) = struct.unpack_from(">H", data, offset)
        offset += 2
        src = Address.from_bytes(data[offset : offset + 4])
        offset += 4
        dst = Address.from_bytes(data[offset : offset + 4])
        offset += 4
        next_hop = Address.from_bytes(data[offset : offset + 4])
        offset += 4
        (seq,) = struct.unpack_from(">I", data, offset)
        offset += 4
        (type_byte,) = struct.unpack_from("B", data, offset)
        offset += 1

        body_start = len(PREAMBLE) + len(SYNC)
        payload_end = offset + payload_len
        body_end = payload_end + (SIGNATURE_SIZE if type_byte & FLAG_SIGNED else 0)
        if body_end + 2 != len(data):
            raise PacketError("length field does not match frame size")
        if body_end + 2 - body_start > MAX_BODY:
            raise PacketError("frame too long")
        payload = data[offset:payload_end]
        signature = data[payload_end:body_end]

        body = data[body_start:body_end]
        (crc_received,) = struct.unpack_from(">H", data, body_end)
        crc_computed = crc16_ccitt_false(body)
        if crc_received != crc_computed:
            raise PacketError(
                f"CRC mismatch: got {crc_received:#06x}, expected {crc_computed:#06x}"
            )

        try:
            msg_type = MessageType(type_byte & TYPE_CODE_MASK)
        except ValueError:
            raise PacketError(f"unknown message type {type_byte & TYPE_CODE_MASK:#04x}") from None

        return cls(
            src=src, dst=dst, seq=seq, type=msg_type, payload=payload,
            signature=signature, relayed=bool(type_byte & FLAG_RELAYED), next_hop=next_hop,
        )

    def key(self) -> tuple:
        """What the sender calls this packet."""
        return (self.src, self.seq)

    def fingerprint(self) -> tuple:
        """Identity used for duplicate suppression. Includes the contents:
        going by (src, seq) alone, anyone could send junk under a number the
        real sender is about to use and have the real packet dropped."""
        digest = hashlib.sha256(self.signed_content() + self.signature).digest()[:8]
        return (self.src, self.seq, digest)

    def __str__(self) -> str:
        return (
            f"{self.type.name} {self.src}->{self.dst} seq={self.seq} "
            f"({len(self.payload)}B)"
        )
