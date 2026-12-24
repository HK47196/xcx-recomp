"""The Mbed TLS files in deps/mbedtls that the co-op pair link (runtime/coop_link.c) is built with: the include
directories, the units to compile, and the check of every file against its pin. tools/build_game.py and
the co-op tests use it.

    python tools/mbedtls_units.py                   download the release named in pins.json and compare the files with it
    python tools/mbedtls_units.py --archive FILE    compare with a release archive on disk instead
    python tools/mbedtls_units.py --newer           print the pinned and newest 3.6.x versions when a newer one is out
    python tools/mbedtls_units.py --update VERSION  move deps/mbedtls to that 3.6.x release

The archive is checked against the SHA-256 in pins.json before anything is read from it. That hash is the one thing
this script trusts and cannot check itself: it comes from the sha256sum file Mbed TLS publishes on the release page,
and a reviewer compares it with theirs when it changes. --update reads it from that file (or takes --sha256 from the
release page), copies the same files from the new archive into pristine/, writes pins.json again and moves the version
in deps/mbedtls/README.md and THIRD_PARTY_NOTICES.md. The weekly Mbed TLS check (.github/workflows/mbedtls-check.yml)
runs --newer and opens an issue when a release is out.
"""
import argparse
import hashlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

DEP = Path(__file__).resolve().parent.parent / 'deps' / 'mbedtls'
URL = 'https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-{v}/mbedtls-{v}.tar.bz2'
SUMS = 'https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-{v}/mbedtls-{v}-sha256sum.txt'
RELEASES = 'https://api.github.com/repos/Mbed-TLS/mbedtls/releases?per_page=100'
BRANCH = '3.6'   # the long-term support branch the pin follows
NOTICES = DEP.parent.parent / 'THIRD_PARTY_NOTICES.md'
# DEP first: its mbedtls/mbedtls_config.h is the configuration, and the library's own is not copied.
INCLUDES = [DEP, DEP / 'pristine' / 'include']


def check_pins():
    """Every pinned file has its hash and no unpinned file sits beside them; raises ValueError otherwise."""
    pins = json.loads((DEP / 'pins.json').read_text(encoding='utf-8'))
    for name, digest in pins['files'].items():
        path = DEP / name
        if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f'Mbed TLS pin mismatch: {name}')
    extra = {p.relative_to(DEP).as_posix() for p in (DEP / 'pristine').rglob('*') if p.is_file()} - set(pins['files'])
    if extra:
        raise ValueError(f'Mbed TLS files without a pin: {", ".join(sorted(extra))}')


def units():
    """The library's C files, all of those copied."""
    check_pins()
    return sorted((DEP / 'pristine' / 'library').glob('*.c'))


def build(cc, work, env=None, extra_flags=()):
    """Compiles the library into `work` for a check that links runtime/coop_link.c: the objects, as strings."""
    work = Path(work)
    work.mkdir(parents=True, exist_ok=True)
    extra = list(extra_flags)

    def one(src):
        obj = str(work / f'mbedtls_{src.stem}.o')
        subprocess.run([cc, '-O2', '-w', '-std=gnu11', *extra, *(f'-I{d}' for d in INCLUDES), '-c', str(src), '-o', obj],
                       check=True, env=env)
        return obj

    with ThreadPoolExecutor() as pool:
        return list(pool.map(one, units()))


def copy_license(licenses):
    """Mbed TLS's licence into a release's licenses/."""
    Path(licenses).mkdir(parents=True, exist_ok=True)
    shutil.copy2(DEP / 'LICENSE', Path(licenses) / 'mbedtls-LICENSE.txt')


def compare(archive):
    """Every copied file against the release archive (its bytes); raises ValueError when one differs."""
    check_pins()
    pins = json.loads((DEP / 'pins.json').read_text(encoding='utf-8'))
    got = hashlib.sha256(archive).hexdigest()
    if got != pins['archive_sha256']:
        raise ValueError(f'the archive has SHA-256 {got}, pins.json says {pins["archive_sha256"]}')
    top = f'mbedtls-{pins["version"]}/'
    want = {top + name.removeprefix('pristine/'): name for name in pins['files']}
    with tarfile.open(fileobj=io.BytesIO(archive), mode='r:bz2') as tar:
        for m in tar:
            name = want.get(m.name)
            if name and m.isfile():
                if tar.extractfile(m).read() != (DEP / name).read_bytes():
                    raise ValueError(f'{name}: differs from the release')
                del want[m.name]
    if want:
        raise ValueError(f'{next(iter(want.values()))}: not in the release')
    print(f'{len(pins["files"])} files match Mbed TLS {pins["version"]} byte for byte')


def pinned():
    return json.loads((DEP / 'pins.json').read_text(encoding='utf-8'))['version']


def fetch(url, headers=None):
    """The bytes at url (at most 64 MiB)."""
    print(f'downloading {url}', file=sys.stderr)
    request = urllib.request.Request(url, headers={'User-Agent': 'xcx-pins-check', **(headers or {})})
    with urllib.request.urlopen(request, timeout=120) as r:
        return r.read(64 << 20)


def version_key(v):
    return tuple(int(n) for n in v.split('.'))


def newest():
    """The newest published (not draft, not pre-release) Mbed TLS release on the BRANCH line, as 'X.Y.Z'."""
    token = os.environ.get('GITHUB_TOKEN') or os.environ.get('GH_TOKEN')
    headers = {'Accept': 'application/vnd.github+json'}
    if token:
        headers['Authorization'] = f'Bearer {token}'
    found = []
    for rel in json.loads(fetch(RELEASES, headers)):
        m = re.fullmatch(r'mbedtls-(' + re.escape(BRANCH) + r'\.\d+)', rel.get('tag_name', ''))
        if m and not rel.get('draft') and not rel.get('prerelease'):
            found.append(m.group(1))
    if not found:
        raise ValueError(f'no Mbed TLS {BRANCH}.x release in the list')
    return max(found, key=version_key)


def archive_hash(version, sums):
    """The archive's SHA-256 from the release's own sha256sum file."""
    name = f'mbedtls-{version}.tar.bz2'
    for line in sums.decode('utf-8').splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[1].lstrip('*') == name and re.fullmatch(r'[0-9a-f]{64}', parts[0]):
            return parts[0]
    raise ValueError(f'{name} is not in the release\'s sha256sum file')


def update(version, archive=None, archive_sha=None):
    """Moves deps/mbedtls to Mbed TLS `version` on the BRANCH line: the same files, copied unmodified from its
    archive. Every new file and text is built and checked before the first write."""
    if not re.fullmatch(re.escape(BRANCH) + r'\.\d+', version):
        raise ValueError(f'{version}: expected a {BRANCH}.x version such as {BRANCH}.9 (another branch is a new port, '
                         f'not an update)')
    pins = json.loads((DEP / 'pins.json').read_text(encoding='utf-8'))
    old, old_hash = pins['version'], pins['archive_sha256']
    want_hash = archive_sha or archive_hash(version, fetch(SUMS.format(v=version)))
    if not re.fullmatch(r'[0-9a-f]{64}', want_hash):
        raise ValueError(f'--sha256 {want_hash}: expected 64 lowercase hex digits')
    data = archive.read_bytes() if archive else fetch(URL.format(v=version))
    got = hashlib.sha256(data).hexdigest()
    if got != want_hash:
        raise ValueError(f'the archive has SHA-256 {got}, the release says {want_hash}')

    top = f'mbedtls-{version}/'
    want = {top + name.removeprefix('pristine/'): name for name in pins['files']}
    new = {}
    with tarfile.open(fileobj=io.BytesIO(data), mode='r:bz2') as tar:
        for m in tar:
            name = want.get(m.name)
            if name and m.isfile():
                new[name] = tar.extractfile(m).read()
    gone = sorted(set(pins['files']) - set(new))
    changed = sorted(n for n, b in new.items() if (DEP / n).read_bytes() != b)

    def move(text):
        return text.replace(old_hash, want_hash).replace(f'mbedtls-{old}', f'mbedtls-{version}') \
                   .replace(f'Mbed TLS {old}', f'Mbed TLS {version}').replace(f'[{old} release]', f'[{version} release]')
    readme = DEP / 'README.md'
    readme_text = move(readme.read_text(encoding='utf-8'))
    lines = NOTICES.read_text(encoding='utf-8').split('\n')
    rows = [i for i, line in enumerate(lines) if line.startswith(f'| Mbed TLS {old}')]
    if len(rows) != 1:
        raise ValueError(f'THIRD_PARTY_NOTICES.md: expected one row starting "| Mbed TLS {old}", found {len(rows)}')
    lines[rows[0]] = move(lines[rows[0]])
    pins['version'] = version
    pins['archive'] = f'mbedtls-{version}.tar.bz2'
    pins['archive_sha256'] = want_hash
    pins['files'] = {n: hashlib.sha256(new[n]).hexdigest() for n in pins['files'] if n in new}
    out = {DEP / n: b for n, b in new.items()}
    out[DEP / 'pins.json'] = (json.dumps(pins, indent=1) + '\n').encode('utf-8')
    out[readme] = readme_text.encode('utf-8')
    out[NOTICES] = '\n'.join(lines).encode('utf-8')

    # Everything is read and checked: only now touch the tree, one whole file at a time.
    try:
        for path, body in out.items():
            tmp = path.with_name(path.name + '.update-tmp')
            tmp.write_bytes(body)
            os.replace(tmp, path)
        for name in gone:
            (DEP / name).unlink(missing_ok=True)
        check_pins()
        compare(data)
    except BaseException:
        for path in out:
            path.with_name(path.name + '.update-tmp').unlink(missing_ok=True)
        print('the update stopped partway: git checkout -- deps/mbedtls THIRD_PARTY_NOTICES.md puts the tree back',
              file=sys.stderr)
        raise

    print(f'Mbed TLS {old} -> {version}: {len(changed)} of {len(new)} files changed')
    for name in changed:
        print(f'  changed  {name}')
    for name in gone:
        print(f'  GONE     {name}: not in {version}; removed from pristine/ and pins.json')
    stale = re.compile(r'(?<![\d.])' + re.escape(old) + r'(?![\d])')
    if old != version:
        for where, text in (('deps/mbedtls/README.md', readme_text), ('THIRD_PARTY_NOTICES.md', lines[rows[0]])):
            if stale.search(text):
                print(f'  CHECK    {where} still names {old}: update it by hand')
    print('Next:')
    print('  - read the release notes and the diff of pristine/;')
    print('  - check that the two workarounds in docs/sim-online/link.md ("Two things the library needs from us") still')
    print('    hold, and move the version named there;')
    print('  - run  python tests/coop_link_test.py -v  (a file the new release needs in addition shows as a failed')
    print('    compile or link there).')


def main():
    ap = argparse.ArgumentParser(description='Compares deps/mbedtls with Mbed TLS\'s own release, or moves it to a '
                                             'newer one.')
    ap.add_argument('--archive', type=Path, help='a release archive on disk (default: download it); also with --update')
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument('--newer', action='store_true',
                      help=f'print "PINNED NEWEST" when the newest {BRANCH}.x release is newer than pins.json\'s, '
                           f'else nothing')
    mode.add_argument('--update', metavar='VERSION', help='move deps/mbedtls to this release')
    ap.add_argument('--sha256', help='with --update: the archive\'s SHA-256 as Mbed TLS publishes it (default: read '
                                     'from the release\'s sha256sum file)')
    args = ap.parse_args()
    if args.sha256 and not args.update:
        ap.error('--sha256 goes with --update')
    if args.archive and args.newer:
        ap.error('--archive does not go with --newer')
    try:
        if args.newer:
            have, top = pinned(), newest()
            if not re.fullmatch(re.escape(BRANCH) + r'\.\d+', have):
                raise ValueError(f'pins.json has {have}, off the {BRANCH} line this check follows: change BRANCH')
            print(f'pinned {have}, newest {BRANCH}.x {top}', file=sys.stderr)
            if version_key(top) > version_key(have):
                print(have, top)
        elif args.update:
            update(args.update, args.archive, args.sha256 and args.sha256.lower())
        else:
            compare(args.archive.read_bytes() if args.archive else fetch(URL.format(v=pinned())))
    except (OSError, ValueError, tarfile.TarError) as e:
        sys.exit(str(e))


if __name__ == '__main__':
    main()
