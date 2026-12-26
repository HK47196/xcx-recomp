"""Checks deps/wabt against WABT's own release: every pinned file byte for byte, and every pin.

    python tools/check_wabt_pins.py                     download the release named in pins.json and compare
    python tools/check_wabt_pins.py --archive FILE      compare with a release archive on disk instead

The archive is checked against the SHA-256 in pins.json before anything is read from it. That hash is the one thing this
script trusts: at an update, take it from WABT's release page and have the reviewer compare it there.
"""
import argparse
import hashlib
import json
import sys
import tarfile
import tempfile
import urllib.request
from pathlib import Path

import build_wasm2c as W

URL = 'https://github.com/WebAssembly/wabt/releases/download/{v}/{a}'


def check(archive, pins):
    got = hashlib.sha256(Path(archive).read_bytes()).hexdigest()
    if got != pins['archive_sha256']:
        raise ValueError(f'{Path(archive).name} has SHA-256 {got}, pins.json says {pins["archive_sha256"]}')
    want = {f'wabt-{pins["version"]}/{name.removeprefix("pristine/")}': name for name in pins['files']}
    with tarfile.open(archive, 'r|xz') as tar:   # in one pass: a lookup by name can start over each time
        release = {want[m.name]: tar.extractfile(m).read() for m in tar if m.name in want and m.isfile()}
    bad = [f'{name}: not the release\'s' for name in pins['files'] if release.get(name) != (W.DEP / name).read_bytes()]
    if bad:
        raise ValueError('\n'.join(bad))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--archive', type=Path, help='a release archive on disk (default: download it)')
    a = ap.parse_args()
    pins = json.loads((W.DEP / 'pins.json').read_text(encoding='utf-8'))
    try:
        W.check_pins()
        with tempfile.TemporaryDirectory() as tmp:
            archive = a.archive or Path(tmp) / pins['archive']
            if not a.archive:
                url = URL.format(v=pins['version'], a=pins['archive'])
                with urllib.request.urlopen(urllib.request.Request(url, headers={'User-Agent': 'xcx-pins-check'}), timeout=120) as r:
                    archive.write_bytes(r.read(64 << 20))
            check(archive, pins)
    except (OSError, ValueError, tarfile.TarError) as e:
        sys.exit(str(e))
    print(f'{len(pins["files"])} files match WABT {pins["version"]} byte for byte, and every pin is right')


if __name__ == '__main__':
    main()
