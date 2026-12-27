# Pinned WABT subset

`pristine/` holds the files of WABT 1.0.42 that its `wasm2c` needs, and the runtime files the C it writes includes
(`wasm2c/wasm-rt*`), copied unmodified from `wabt-1.0.42.tar.xz` (SHA-256
`a76cda3c174a43097863a07fc0b0c202f770f53e21806ea2636f167d1ffb1e30`, from the
[1.0.42 release](https://github.com/WebAssembly/wabt/releases/tag/1.0.42)). Every file is pinned by SHA-256 in `pins.json`;
`tools/check_wabt_pins.py` compares each with the release itself, as CI does.

`wabt/` is ours: `config.h`, what WABT's CMake would write for our two targets with clang, and `older_libstdcxx.h`, one
function of C++20 that the C++ library of the Linux sysroot lacks.

`tools/build_wasm2c.py` checks every pin, then builds one `wasm2c` that needs nothing beside it. WABT's own release needs
OpenSSL's libcrypto and Microsoft's C++ runtime on Windows, which a player's PC may not have.

```sh
python tools/build_wasm2c.py --cc clang++
python tests/wasm2c_test.py
```

To update: put the new release's files over the old ones and write their hashes, the version and the archive's SHA-256 (from the
release page) into `pins.json`, set `VERSION` in `tools/build_wasm2c.py` and `WASM2C_VERSION` in `runtime/wasm_check.h`, then run both commands above and `python tools/check_wabt_pins.py`. The step limit of mods
reads the C this version writes, so check that against the new `src/c-writer.cc` too.
