# SPDX-License-Identifier: GPL-3.0-only
import unittest

from gridnet_sim import ed25519, sealing

SUNSCREEN = (b"Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, "
             b"sunscreen would be it.")


class TestPrimitives(unittest.TestCase):
    """The built-in implementation always, and whichever one is in use."""

    def test_x25519_rfc7748_section_6_1(self):
        a = bytes.fromhex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a")
        b_public = bytes.fromhex("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f")
        shared = bytes.fromhex("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742")
        self.assertEqual(sealing.pure_x25519(a, b_public), shared)
        self.assertEqual(sealing.x25519(a, b_public), shared)

    def test_chacha20_poly1305_rfc8439_section_2_8_2(self):
        key, nonce = bytes(range(0x80, 0xA0)), bytes.fromhex("070000004041424344454647")
        aad, tag = bytes.fromhex("50515253c0c1c2c3c4c5c6c7"), bytes.fromhex("1ae10b594f09e26a7e902ecbd0600691")
        for encrypt, decrypt in ((sealing.encrypt, sealing.decrypt), (sealing.pure_encrypt, sealing.pure_decrypt)):
            sealed = encrypt(key, nonce, SUNSCREEN, aad)
            self.assertEqual(sealed[:16], bytes.fromhex("d31a8d34648e60db7b86afbc53ef7ec2"))
            self.assertEqual(sealed[-16:], tag)
            self.assertEqual(decrypt(key, nonce, sealed, aad), SUNSCREEN)
            self.assertIsNone(decrypt(key, nonce, sealed, aad + b"x"))
            self.assertIsNone(decrypt(key, nonce, b"\x00" + sealed[1:], aad))
            self.assertIsNone(decrypt(key, nonce, sealed[-15:], aad))

    def test_both_ends_get_the_same_key_and_nobody_else_does(self):
        a, b, c = (bytes([i]) * 32 for i in (1, 2, 3))
        pub = ed25519.public_key
        self.assertEqual(sealing.pair_key(a, pub(b)), sealing.pair_key(b, pub(a)))
        self.assertNotEqual(sealing.pair_key(a, pub(b)), sealing.pair_key(c, pub(b)))

    def test_exchange_key_matches_the_signing_key(self):
        import hashlib
        secret = b"\x05" * 32
        base = (9).to_bytes(32, "little")
        self.assertEqual(sealing.pure_x25519(hashlib.sha512(secret).digest()[:32], base),
                         sealing.exchange_public(ed25519.public_key(secret)))

    def test_keys_anyone_could_compute_are_refused(self):
        for y in (1, 0, 2**255 - 20):
            self.assertIsNone(sealing.pair_key(b"\x01" * 32, y.to_bytes(32, "little")))


if __name__ == "__main__":
    unittest.main()
