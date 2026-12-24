#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Makes gridnet.bin, which the bootloader installs, from the firmware. The format is in
../src/boot/boot.h.

    pack.py key <file>                                 a new private key, if there is none yet
    pack.py header <private key>                       key.h for the bootloader
    pack.py sign <private key> <version> <zephyr.elf> <zephyr.bin> <gridnet.bin>
"""
import os
import pathlib
import struct
import sys
import zlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "tools" / "protocol-sim"))
from gridnet_sim import ed25519  # noqa: E402

HEAD = 128


def read_key(path):
    secret = bytes.fromhex(pathlib.Path(path).read_text())
    if len(secret) != ed25519.KEY_SIZE:
        raise SystemExit(f"{path} is no key")
    return secret


def new_key(path):
    try:
        f = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    except FileExistsError:
        return
    with os.fdopen(f, "w") as out:
        out.write(os.urandom(ed25519.KEY_SIZE).hex() + "\n")
    print(f"{path}: a new key. Whoever has it can make firmware for this bootloader. Without it nobody can.")


def number(version):
    parts = [int(p) for p in version.split(".")]
    if len(parts) != 3 or not 0 <= parts[0] < 4096 or not all(0 <= p < 256 for p in parts[1:]) or not any(parts):
        raise SystemExit(f"{version}: a version is like 1.2.3")
    return parts[0] << 16 | parts[1] << 8 | parts[2]


def pack(secret, version, start, program):
    """`program` begins with HEAD bytes that are left free."""
    if any(program[:HEAD]) and program[:HEAD] != b"\xff" * HEAD:
        raise SystemExit("the firmware leaves no room for the head")
    head = struct.pack("<4sIII", b"GNT1", len(program), number(version), start).ljust(HEAD - 64 - 4, b"\0")
    crc = zlib.crc32(program[HEAD:], zlib.crc32(head))
    signed = head + struct.pack("<I", crc) + program[HEAD:]
    return ed25519.sign(secret, signed) + signed


def main(args):
    if args[:1] == ["key"] and len(args) == 2:
        new_key(args[1])
    elif args[:1] == ["header"] and len(args) == 2:
        public = ed25519.public_key(read_key(args[1]))
        print("static const unsigned char key[32] = {" + ", ".join(f"0x{b:02X}" for b in public) + "};")
    elif args[:1] == ["sign"] and len(args) == 6:
        start = struct.unpack_from("<I", pathlib.Path(args[3]).read_bytes(), 24)[0]
        packed = pack(read_key(args[1]), args[2], start, pathlib.Path(args[4]).read_bytes())
        pathlib.Path(args[5]).write_bytes(packed)
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
