# Pinned liblzma subset

`pristine/src/` holds the files of liblzma from XZ Utils 5.8.5 that its raw LZMA, LZMA2, delta and branch decoders need, copied
unmodified from `xz-5.8.5.tar.xz` (SHA-256 `753b33d20371fc0765e202763ef7771000b255fcb0b73951cf8c2baa86be47d2`, from the
[v5.8.5 release](https://github.com/tukaani-project/xz/releases/tag/v5.8.5)); each is also the same as in the git tag. Every file is
pinned by SHA-256 in `pins.json`. liblzma is under the BSD Zero Clause License (`COPYING.0BSD`); nothing of the package's GPL and LGPL
parts (scripts, getopt_long, the build system) is here.

`config.h` is ours: decoders only, no threads, no encoder and no reader of .xz files.

The game's archive reader (`runtime/mod_archive_read.c`) uses it through libarchive's 7z reader, in a process of its own
(`runtime/mod_archive.h`). `tools/libarchive_units.py` builds both. XCX Setup's `xcx-unpack` doesn't have it: Setup names a 7z and
doesn't read it.

`python tools/xz_units.py` downloads the release archive, checks it against `archive_sha256` and compares every pinned file with it.
To move to a newer release: `python tools/xz_units.py --update VERSION --sha256 HASH` (the hash from the release page), then
`python tests/mod_archive_test.py`, once with `XCX_ARCHIVE_DAMAGED=10000`. Don't edit pristine files; what the build needs changed
goes in `config.h`.
