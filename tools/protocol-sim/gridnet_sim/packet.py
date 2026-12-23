"""GRIDNET packet framing (docs/protocol.md).

Wire format:

    [AA AA AA] [55] [LEN 2B] [SRC 4B] [DST 4B] [NEXT 4B] [SEQ 4B] [TYPE 1B] [PAYLOAD] [SIG 64B?] [CRC16 2B]
     preamble    sync   len     source    dest    next hop    seq      type      data    if SIGNED   checksum

TYPE byte:  [7] SIGNED   [6] RELAYED   [5:0] type code

NEXT names the one station meant to act on this transmission: DST itself when
it is in earshot, a relay when it is not, or FF.FF.FF.FF for a flood. Like the
RELAYED flag it is rewritten at every hop, so neither may be signed.

LEN is the payload length and does not count the signature. CRC16 is computed
over everything from LEN through the signature inclusive (preamble/sync are
link-framing, not covered by the check — this is an assumption, see
gridnet_sim/crc16.py).

Signatures are carried, not computed: this module reserves the 64 bytes so
that airtime is right, and nothing here signs or verifies anything. That is
docs/threat-model.md's work.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, field, replace
from enum import IntEnum

from .address import BROADCAST, Address
from .crc16 import crc16_ccitt_false

PREAMBLE = b"\xaa\xaa\xaa"
SYNC = b"\x55"
MAX_PAYLOAD = 256
SIGNATURE_SIZE = 64
HEADER_SIZE = 19  # LEN + SRC + DST + NEXT + SEQ + TYPE
TYPE_OFFSET = len(PREAMBLE) + len(SYNC) + HEADER_SIZE - 1  # of the TYPE byte within a frame

FLAG_SIGNED = 0x80
FLAG_RELAYED = 0x40
TYPE_CODE_MASK = 0x3F


class MessageType(IntEnum):
    MSG = 0x01
    ACK = 0x02
    BROADCAST = 0x03
    ROUTE = 0x04
    BEACON = 0x07  # 0x05/0x06 are IDENT/IDENT_REQ, see docs/threat-model.md
    APP_DATA = 0x10
    GAME_STATE = 0x11
    GAME_ACTION = 0x12


class PacketError(ValueError):
    """Raised on malformed framing or a CRC mismatch."""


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
        if len(self.payload) > MAX_PAYLOAD:
            raise ValueError(
                f"payload is {len(self.payload)} bytes, max is {MAX_PAYLOAD}"
            )

    def as_relayed(self, next_hop: Address = BROADCAST) -> "Packet":
        """The copy a relay transmits: only the per-hop fields differ."""
        return replace(self, relayed=True, next_hop=next_hop)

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
        if body_end + 2 > len(data):
            raise PacketError("payload length exceeds frame size")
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
        """Identity used for flood dedup — a given (src, seq) is only ever repeated once."""
        return (self.src, self.seq)

    def __str__(self) -> str:
        return (
            f"{self.type.name} {self.src}->{self.dst} seq={self.seq} "
            f"({len(self.payload)}B)"
        )
