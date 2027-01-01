# SPDX-License-Identifier: GPL-3.0-only
import unittest

from gridnet_sim import ed25519

# RFC 8032 section 7.1: secret, public, message, signature
VECTORS = [
    ("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
     "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
     "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46b"
     "d25bf5f0595bbe24655141438e7a100b"),
    ("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
     "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
     "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c"
     "387b2eaeb4302aeeb00d291612bb0c00"),
]


class TestEd25519(unittest.TestCase):
    """The built-in implementation always, and whichever one is in use."""

    def test_rfc_vectors(self):
        for vector in VECTORS:
            secret, public, message, signature = map(bytes.fromhex, vector)
            self.assertEqual(ed25519.pure_public_key(secret), public)
            self.assertEqual(ed25519.pure_sign(secret, message), signature)
            self.assertTrue(ed25519.pure_verify(public, message, signature))
            self.assertEqual(ed25519.public_key(secret), public)
            self.assertEqual(ed25519.sign(secret, message), signature)
            self.assertTrue(ed25519.verify(public, message, signature))

    def test_anything_altered_is_rejected(self):
        secret, public, message, signature = map(bytes.fromhex, VECTORS[1])
        other = bytes.fromhex(VECTORS[0][1])
        flipped = signature[:40] + bytes([signature[40] ^ 1]) + signature[41:]
        for check in (ed25519.verify, ed25519.pure_verify):
            self.assertFalse(check(public, b"\x73", signature))
            self.assertFalse(check(public, message, flipped))
            self.assertFalse(check(other, message, signature))
            self.assertFalse(check(b"\xff" * 32, message, signature))
            self.assertFalse(check(public, message, bytes(64)))


if __name__ == "__main__":
    unittest.main()
