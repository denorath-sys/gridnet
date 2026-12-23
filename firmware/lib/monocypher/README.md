# Monocypher 4.0.3

Ed25519, X25519, ChaCha20-Poly1305 and SHA-512, unmodified from
<https://github.com/LoupVaillant/Monocypher>, tag `4.0.3`, commit
`ab2b16dd619ad5f6979a4fbe69cfa324a6fcc35f` (`src/` and `src/optional/`).
2-clause BSD or CC0, see `LICENCE.md`.

Do not go below 4.0.3: it fixes a timing leak in Ed25519 signatures.

```
f1f838cdd483bdebe0df0ff5c5ed60535e496f769c6a2f933ac4c0b114207123  monocypher.c
fcaf6ed771358bb4f40fba016f6518ae86ec02b1b877d2cc35ad92d3a26fd7b3  monocypher.h
ce0d2f8e32ca8f66398ba5b3456cc74327c3eff14e7b950ce7d57be9025cc453  monocypher-ed25519.c
3a3035181f991a158d0e1c7567258f0bae8ba0f1f23c5512b4a1db1b3c9730ce  monocypher-ed25519.h
```
