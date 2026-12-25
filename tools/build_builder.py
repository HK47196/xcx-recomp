"""Build xcx-builder: toolchain/builder/xcx-builder[.exe] from tools/xcx_builder (Rust).

Compiles the parallel Switch NSP/XCI/BKTR RomFS merger and hardware SHA-256 binary in release mode
and copies it to toolchain/builder/ where tools/extract.py, tools/make_release.py and
tools/make_release_linux.py pick it up. Beside it goes LICENSES.txt, the licence texts of the crates linked into it,
which the releases ship.

  python tools/build_builder.py [--out DIR]
"""

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CRATE = ROOT / 'tools' / 'xcx_builder'
WIN = os.name == 'nt'
EXE = 'xcx-builder.exe' if WIN else 'xcx-builder'


def identity():
    """sha256 over the Rust crate's manifest, lockfile and sources."""
    h = hashlib.sha256()
    files = [Path(__file__).resolve(), CRATE / 'Cargo.toml']
    if (CRATE / 'Cargo.lock').is_file():
        files.append(CRATE / 'Cargo.lock')
    files.extend(sorted((CRATE / 'src').rglob('*.rs')))
    for f in files:
        h.update(f'{f.relative_to(ROOT).as_posix()}\0{hashlib.sha256(f.read_bytes()).hexdigest()}\n'.encode())
    return h.hexdigest()


def find_cargo():
    found = shutil.which('cargo')
    if found:
        return Path(found)
    home = Path.home() / '.cargo' / 'bin' / ('cargo.exe' if WIN else 'cargo')
    if home.is_file():
        return home
    return None


def find_vcvars():
    if not WIN or shutil.which('link.exe'):
        return None
    for base in (Path(r'C:\Program Files\Microsoft Visual Studio'),
                 Path(r'C:\Program Files (x86)\Microsoft Visual Studio')):
        if not base.is_dir():
            continue
        for vc in sorted(base.glob('*/*/VC/Auxiliary/Build/vcvars64.bat'), reverse=True):
            return vc
    return None


MIT = '''Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
'''


def licenses(cargo):
    """The licence texts of what is linked into the binary: the Rust standard library and every crate but the ones that
    only run at compile time. A crate under a choice of licences is taken under MIT."""
    def ask(*command):
        return subprocess.run([str(cargo), *command, '--locked', '--manifest-path', str(CRATE / 'Cargo.toml')],
                              check=True, capture_output=True, text=True, encoding='utf-8').stdout
    linked = {tuple(line.split()[:2]) for line in
              ask('tree', '-e', 'normal,no-proc-macro', '--prefix', 'none', '-f', '{p}').splitlines() if line.strip()}
    parts = [f'The Rust standard library (MIT OR Apache-2.0)\nhttps://github.com/rust-lang/rust\n\n'
             f'Copyright (c) The Rust Project Contributors\n\n{MIT}']
    for p in sorted(json.loads(ask('metadata', '--format-version', '1'))['packages'], key=lambda p: p['name']):
        if p['source'] is None or (p['name'], 'v' + p['version']) not in linked:
            continue
        folder = Path(p['manifest_path']).parent
        texts = next((found for pattern in ('LICENSE-MIT*', 'LICENSE*', 'COPYING*')
                      if (found := sorted(folder.glob(pattern)))), None)
        if not texts or 'MIT' not in (p['license'] or ''):
            sys.exit(f'build_builder: {p["name"]} {p["version"]} ({p["license"]}): no MIT licence text in {folder}')
        parts.append(f'{p["name"]} {p["version"]} ({p["license"]})\n{p["repository"]}\n\n'
                     + '\n'.join(t.read_text(encoding='utf-8') for t in texts))
    return ('\n' + '-' * 100 + '\n\n').join(part.rstrip() + '\n' for part in parts)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--out', type=Path, default=ROOT / 'toolchain' / 'builder')
    a = ap.parse_args()

    cargo = find_cargo()
    if not cargo:
        sys.exit('build_builder: cargo not found on PATH or in ~/.cargo/bin')

    manifest = CRATE / 'Cargo.toml'
    # the C runtime goes into the exe: a PC without the Visual C++ runtime has no VCRUNTIME140.dll to start it with
    env = dict(os.environ, CARGO_TARGET_X86_64_PC_WINDOWS_MSVC_RUSTFLAGS='-C target-feature=+crt-static')
    vcvars = find_vcvars()
    if vcvars:
        cmd = f'call "{vcvars}" >nul && "{cargo}" build --release --locked --manifest-path "{manifest}"'
        subprocess.run(cmd, shell=True, check=True, env=env)
    else:
        subprocess.run([str(cargo), 'build', '--release', '--locked', '--manifest-path', str(manifest)], check=True,
                       env=env)

    built = CRATE / 'target' / 'release' / EXE
    if not built.is_file():
        sys.exit(f'build_builder: expected binary not found at {built}')

    a.out.mkdir(parents=True, exist_ok=True)
    dst = a.out / EXE
    shutil.copy2(built, dst)
    (a.out / 'LICENSES.txt').write_text(licenses(cargo), encoding='utf-8')
    (a.out / 'identity.txt').write_text(identity() + '\n', encoding='utf-8')
    print(f'build_builder: wrote {dst} ({dst.stat().st_size / (1 << 20):.2f} MiB)')


if __name__ == '__main__':
    main()
