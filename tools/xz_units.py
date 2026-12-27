"""The liblzma files in deps/xz (XZ Utils, 0BSD) that the game's archive reader needs for 7z archives: the raw LZMA, LZMA2, delta and
branch decoders. tools/libarchive_units.py builds them beside libarchive's 7z reader; nothing else uses them.

    python tools/xz_units.py                                    download the release named in pins.json and compare the files with it
    python tools/xz_units.py --archive FILE                     compare with a release archive on disk instead
    python tools/xz_units.py --update VERSION --sha256 HASH     move to another release: copy the same files from it and write
                                                                pins.json again (--archive FILE works here too)

The archive is checked against the SHA-256 in pins.json before anything is read from it. That hash is the one thing this script trusts
and cannot check itself: take it from the release page or the signed .sig, never from the file just downloaded, and have the reviewer
compare it. The release archive of XZ Utils 5.6.0 and 5.6.1 was not what its git repository held, so before a move also compare the
copied files with the git tag's.
"""
import argparse
import hashlib
import io
import json
import shutil
import sys
import tarfile
import urllib.request
from pathlib import Path

DEP = Path(__file__).resolve().parent.parent / 'deps' / 'xz'
SRC = DEP / 'pristine' / 'src'
URL = 'https://github.com/tukaani-project/xz/releases/download/v{v}/xz-{v}.tar.xz'
API = SRC / 'liblzma' / 'api'
# Hidden, so that the system's liblzma, which other libraries load into the same process on Linux, never meets this part of one.
DEFINES = ['-DHAVE_CONFIG_H', '-fvisibility=hidden']
# DEP first: its config.h is the configuration.
INCLUDES = [DEP, API, *(SRC / 'liblzma' / d for d in ('common', 'check', 'lz', 'rangecoder', 'lzma', 'delta', 'simple')), SRC / 'common']


def is_unit(path):
    return Path(path).is_relative_to(SRC)


def check_pins():
    """Every pinned file has its hash and no unpinned file sits beside them; raises ValueError otherwise."""
    pins = json.loads((DEP / 'pins.json').read_text(encoding='utf-8'))
    for name, digest in pins['files'].items():
        path = DEP / name
        if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f'XZ Utils pin mismatch: {name}')
    extra = {p.relative_to(DEP).as_posix() for p in (DEP / 'pristine').rglob('*') if p.is_file()} - set(pins['files'])
    if extra:
        raise ValueError(f'XZ Utils files without a pin: {", ".join(sorted(extra))}')
    return pins


def units():
    """The C files to compile: all of those copied."""
    check_pins()
    return sorted(SRC.rglob('*.c'))


def copy_license(licenses):
    """liblzma's license into a release's licenses/."""
    Path(licenses).mkdir(parents=True, exist_ok=True)
    shutil.copy2(DEP / 'COPYING.0BSD', Path(licenses) / 'xz-COPYING.0BSD.txt')


def fetch(version):
    url = URL.format(v=version)
    print(f'downloading {url}', file=sys.stderr)
    with urllib.request.urlopen(urllib.request.Request(url, headers={'User-Agent': 'xcx-pins-check'}), timeout=120) as r:
        return r.read(64 << 20)


def read_release(data, version, sha, names):
    """{pinned name: bytes} from the release archive, whose SHA-256 must be sha."""
    got = hashlib.sha256(data).hexdigest()
    if got != sha:
        raise ValueError(f'the archive has SHA-256 {got}, not {sha}')
    want = {f'xz-{version}/' + name.removeprefix('pristine/'): name for name in names}
    out = {}
    with tarfile.open(fileobj=io.BytesIO(data), mode='r:xz') as tar:
        for m in tar:
            if m.name in want and m.isfile():
                out[want[m.name]] = tar.extractfile(m).read()
    missing = [n for n in names if n not in out]
    if missing:
        raise ValueError(f'{missing[0]}: not in the release')
    return out


def compare(data):
    pins = check_pins()
    for name, body in read_release(data, pins['version'], pins['archive_sha256'], pins['files']).items():
        if body != (DEP / name).read_bytes():
            raise ValueError(f'{name}: differs from the release')
    print(f'{len(pins["files"])} files match XZ Utils {pins["version"]} byte for byte')


def update(data, version, sha):
    pins = json.loads((DEP / 'pins.json').read_text(encoding='utf-8'))
    new = read_release(data, version, sha, pins['files'])   # the same files; one gone from the release stops here
    for name, body in new.items():
        (DEP / name).parent.mkdir(parents=True, exist_ok=True)
        (DEP / name).write_bytes(body)
    pins.update(version=version, archive=f'xz-{version}.tar.xz', archive_sha256=sha,
                files={k: hashlib.sha256(v).hexdigest() for k, v in sorted(new.items())})
    (DEP / 'pins.json').write_text(json.dumps(pins, indent=1) + '\n', encoding='utf-8', newline='\n')
    print(f'deps/xz now holds XZ Utils {version}; run tests/mod_archive_test.py, and update the version in THIRD_PARTY_NOTICES.md '
          'and deps/xz/README.md')


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--archive', type=Path, help='a release archive on disk (default: download it)')
    ap.add_argument('--update', metavar='VERSION', help='move deps/xz to this release')
    ap.add_argument('--sha256', help='with --update: the release archive\'s SHA-256, from its release page')
    args = ap.parse_args()
    if args.update and not args.sha256:
        ap.error('--update needs --sha256')
    try:
        version = args.update or check_pins()['version']
        data = args.archive.read_bytes() if args.archive else fetch(version)
        if args.update:
            update(data, version, args.sha256)
        else:
            compare(data)
    except (OSError, ValueError, tarfile.TarError) as e:
        sys.exit(str(e))


if __name__ == '__main__':
    main()
