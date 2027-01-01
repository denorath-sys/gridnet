# SPDX-License-Identifier: GPL-3.0-only
"""Encryption between two nodes that know each other's Ed25519 keys
(docs/threat-model.md D10): X25519 (RFC 7748) on the same keys, then
ChaCha20-Poly1305 (RFC 8439).

Like ed25519.py, this uses the `cryptography` package if it is there and plain
Python if not, with identical results. Not constant-time; not for firmware.
"""

from __future__ import annotations

import functools
import hashlib
import hmac
import struct
from typing import Optional

from . import ed25519
from .ed25519 import HAVE_CRYPTOGRAPHY

if HAVE_CRYPTOGRAPHY:
    from cryptography.exceptions import InvalidTag
    from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
    from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305

TAG_SIZE = 16
NONCE_SIZE = 12

_P = 2**255 - 19


# ---------------------------------------------------------------------- #
# X25519
# ---------------------------------------------------------------------- #

def pure_x25519(scalar: bytes, u: bytes) -> bytes:
    k = int.from_bytes(scalar, "little") & ((1 << 255) - 8) | (1 << 254)
    x1 = int.from_bytes(u, "little") & ((1 << 255) - 1)
    x2, z2, x3, z3, swap = 1, 0, x1, 1, 0
    for t in range(254, -1, -1):
        bit = k >> t & 1
        if swap ^ bit:
            x2, x3, z2, z3 = x3, x2, z3, z2
        swap = bit
        a, b, c, d = x2 + z2, x2 - z2, x3 + z3, x3 - z3
        aa, bb, da, cb = a * a % _P, b * b % _P, d * a % _P, c * b % _P
        e = aa - bb
        x3, z3 = (da + cb) ** 2 % _P, x1 * (da - cb) ** 2 % _P
        x2, z2 = aa * bb % _P, e * (aa + 121665 * e) % _P
    if swap:
        x2, z2 = x3, z3
    return (x2 * pow(z2, _P - 2, _P) % _P).to_bytes(32, "little")


def x25519(scalar: bytes, u: bytes) -> bytes:
    if not HAVE_CRYPTOGRAPHY:
        return pure_x25519(scalar, u)
    try:
        return X25519PrivateKey.from_private_bytes(scalar).exchange(X25519PublicKey.from_public_bytes(u))
    except ValueError:  # the all-zero result, which pair_key() refuses
        return bytes(32)


def exchange_public(ed_public: bytes) -> bytes:
    """The X25519 public key belonging to an Ed25519 one."""
    y = int.from_bytes(ed_public, "little") & ((1 << 255) - 1)
    return ((1 + y) * pow(1 - y, _P - 2, _P) % _P).to_bytes(32, "little")


@functools.lru_cache(maxsize=None)
def pair_key(secret: bytes, peer_public: bytes) -> Optional[bytes]:
    """The key `secret`'s owner shares with `peer_public`'s, or None if the
    peer offers one of the few keys whose shared secret anybody can guess."""
    shared = x25519(hashlib.sha512(secret).digest()[:32], exchange_public(peer_public))
    if shared == bytes(32):
        return None
    first, second = sorted((ed25519.public_key(secret), peer_public))
    return hashlib.sha512(b"gridnet sealing v1" + shared + first + second).digest()[:32]


# ---------------------------------------------------------------------- #
# ChaCha20-Poly1305
# ---------------------------------------------------------------------- #

def _chacha_block(key: bytes, counter: int, nonce: bytes) -> bytes:
    start = struct.unpack("<16I", b"expand 32-byte k" + key + struct.pack("<I", counter) + nonce)
    s = list(start)

    def quarter(a, b, c, d):
        for x, y, z, rot in ((a, b, d, 16), (c, d, b, 12), (a, b, d, 8), (c, d, b, 7)):
            s[x] = (s[x] + s[y]) & 0xFFFFFFFF
            v = s[z] ^ s[x]
            s[z] = (v << rot | v >> (32 - rot)) & 0xFFFFFFFF

    for _ in range(10):
        for i in range(4):
            quarter(i, 4 + i, 8 + i, 12 + i)
        for i in range(4):
            quarter(i, 4 + (i + 1) % 4, 8 + (i + 2) % 4, 12 + (i + 3) % 4)
    return struct.pack("<16I", *((x + y) & 0xFFFFFFFF for x, y in zip(s, start)))


def _chacha(key: bytes, nonce: bytes, data: bytes) -> bytes:
    stream = b"".join(_chacha_block(key, 1 + i, nonce) for i in range((len(data) + 63) // 64))
    return bytes(a ^ b for a, b in zip(data, stream))


def _poly1305_tag(key: bytes, nonce: bytes, ciphertext: bytes, aad: bytes) -> bytes:
    one_time = _chacha_block(key, 0, nonce)
    r = int.from_bytes(one_time[:16], "little") & 0x0FFFFFFC0FFFFFFC0FFFFFFC0FFFFFFF
    s = int.from_bytes(one_time[16:32], "little")
    pad = lambda b: b + bytes(-len(b) % 16)
    message = pad(aad) + pad(ciphertext) + struct.pack("<QQ", len(aad), len(ciphertext))
    acc = 0
    for i in range(0, len(message), 16):
        acc = (acc + int.from_bytes(message[i:i + 16] + b"\x01", "little")) * r % (2**130 - 5)
    return ((acc + s) & (2**128 - 1)).to_bytes(16, "little")


def pure_encrypt(key: bytes, nonce: bytes, plaintext: bytes, aad: bytes) -> bytes:
    ciphertext = _chacha(key, nonce, plaintext)
    return ciphertext + _poly1305_tag(key, nonce, ciphertext, aad)


def pure_decrypt(key: bytes, nonce: bytes, sealed: bytes, aad: bytes) -> Optional[bytes]:
    ciphertext, tag = sealed[:-TAG_SIZE], sealed[-TAG_SIZE:]
    if len(sealed) < TAG_SIZE or not hmac.compare_digest(tag, _poly1305_tag(key, nonce, ciphertext, aad)):
        return None
    return _chacha(key, nonce, ciphertext)


def encrypt(key: bytes, nonce: bytes, plaintext: bytes, aad: bytes) -> bytes:
    if HAVE_CRYPTOGRAPHY:
        return ChaCha20Poly1305(key).encrypt(nonce, plaintext, aad)
    return pure_encrypt(key, nonce, plaintext, aad)


def decrypt(key: bytes, nonce: bytes, sealed: bytes, aad: bytes) -> Optional[bytes]:
    """The plaintext, or None if this was not made with `key` for `aad`."""
    if not HAVE_CRYPTOGRAPHY:
        return pure_decrypt(key, nonce, sealed, aad)
    if len(sealed) < TAG_SIZE:
        return None
    try:
        return ChaCha20Poly1305(key).decrypt(nonce, sealed, aad)
    except InvalidTag:
        return None
