# Monocypher 4.0.2, vendored

`src/monocypher.c` and `src/monocypher.h`, and `monocypher-ed25519.c` and
`.h` from the archive's `src/optional/`, unmodified, from
<https://github.com/LoupVaillant/Monocypher/archive/refs/tags/4.0.2.tar.gz>
(SHA-256 of the archive as fetched on 2026-12-23:
`bc1ca30b1b2654e4e7daf2492c0d204200e55137f23fda6b7142fd7d523bd6b4`).
Licence: BSD-2-Clause or CC0-1.0, `LICENCE.md`.

| File | SHA-256 |
|---|---|
| `src/monocypher.c` | `02174117935699d418443c75a558a287deb06ef8cf7c1adced61d9047d2f323d` |
| `src/monocypher.h` | `fcaf6ed771358bb4f40fba016f6518ae86ec02b1b877d2cc35ad92d3a26fd7b3` |
| `src/monocypher-ed25519.c` | `97d581639dfa72be08a6d57deb7d79b736be001cb416819cab196d22559d242b` |
| `src/monocypher-ed25519.h` | `3a3035181f991a158d0e1c7567258f0bae8ba0f1f23c5512b4a1db1b3c9730ce` |

Used by `lib/ha_esphome`: X25519, ChaCha20 (IETF nonce), Poly1305, the
constant-time compare and the wipe. Used by `lib/update`: the Ed25519
signature check and BLAKE2b. The linker drops the rest. To update: replace the
files and this table, then run `pio test -e native` and
`tools/ha/run.sh`.
