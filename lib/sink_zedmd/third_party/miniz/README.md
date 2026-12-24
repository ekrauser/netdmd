# miniz (vendored)

`miniz.c`, `miniz.h` and `LICENSE` are unmodified copies from the miniz 3.1.2
release archive. Licence: MIT (`LICENSE`). Git stores `LICENSE` with LF line
endings; the archive has CRLF.

| | |
|---|---|
| Source | <https://github.com/richgel999/miniz/releases/download/3.1.2/miniz-3.1.2.zip> |
| Fetched | 2026-12-23 |
| Archive SHA-256 | `f0446d863f9c19926ad9483c523fdc42e42b8d4a6a431d27e09d49c79a140d9a` |
| `miniz.c` SHA-256 | `e2c1aeb66eef9191d8c3feb164db2def2335a61d039bf04ed849f6b042433b30` |
| `miniz.h` SHA-256 | `b53b62ed122e559b8f679e3cb787a0b0035fe87a58f909da0e44931678f4e85f` |

Why it is here: a ZeDMD host compresses each zone chunk with miniz
(`mz_compress`, a zlib stream), and the real ZeDMD firmware decompresses with
miniz. netdmd uses the same decompressor.

How it is built: these files are outside the library's `src/` and are not
compiled by themselves. `../../src/miniz_tinfl.c` includes `miniz.c` after
`../../src/miniz_config.h` has switched off everything except the inflater
(no file I/O, no archive code, no compressor, no heap). Only
`tinfl_decompress` is called, from `../../src/inflate.cpp`.

To update: replace the three files with those of a newer release archive,
update the table, and run `pio test -e native` and `tools/pinball/run.sh`.
