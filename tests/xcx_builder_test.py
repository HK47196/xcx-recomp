"""Tests for tools/xcx_builder (Rust) and tools/build_builder.py: the crate's own tests, and the built program merging a
made-up base game and update. No game data and no real keys: the few NCA fields the program reads are written here."""
import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import build_builder  # noqa: E402

BLOCK = 0x1000
IMAGE = 5 * BLOCK          # where level 5, the RomFS image, starts in a section; levels 0 to 4 take a block each
RELOC, SUBSEC = 0x8000, 0x10000   # the two tables in the update's section
UPDATE_SECTION = 0x18000
BASE_ID = 0x0100453019AA8000
HEADER_KEY, AREA_KEY = bytes(range(32)), bytes(range(50, 66))
BASE_KEY, UPDATE_KEY = bytes(range(100, 116)), bytes(range(150, 166))
BASE_COUNTER, UPDATE_COUNTER = bytes([1] * 8), bytes([2] * 8)


def no_cargo(test):
    if os.environ.get('GITHUB_ACTIONS'):
        test.fail('no cargo: on CI this test must run')
    test.skipTest('no cargo')


def ctr(key, upper, at, data):
    """data as stored at this offset of a section, which starts right after the NCA's header; the counter counts from the
    NCA's start."""
    return Cipher(algorithms.AES(key), modes.CTR(upper + struct.pack('>Q', 0xc00 + at >> 4))).encryptor().update(data)


def romfs(contents):
    """A RomFS image with these files in its root."""
    names = b''
    entries, data, at = b'', b'', 0
    for i, (name, body) in enumerate(contents):
        name = name.encode()
        size = 32 + (len(name) + 3 & ~3)
        after = at + size if i + 1 < len(contents) else 0xffffffff
        entries += struct.pack('<IIQQII', 0, after, len(data), len(body), 0xffffffff, len(name)) + name.ljust(size - 32, b'\0')
        data += body
        at += size
    folder = struct.pack('<IIIIII', 0, 0xffffffff, 0xffffffff, 0, 0xffffffff, 0)
    dirs = 80
    files = dirs + len(folder)
    start = files + len(entries) + 15 & ~15
    head = struct.pack('<10Q', 80, 80, 0, dirs, len(folder), files, 0, files, len(entries), start)
    return (head + names + folder + entries).ljust(start, b'\0') + data


def levels_of(image):
    """(the section's plain bytes, its master hash): levels 0 to 4 in a block each, then the image."""
    levels, level = [], image
    for _ in range(5):
        level = b''.join(hashlib.sha256(level[i:i + BLOCK].ljust(BLOCK, b'\0')).digest() for i in range(0, len(level), BLOCK))
        levels.insert(0, level)
    return b''.join(x.ljust(BLOCK, b'\0') for x in levels) + image, hashlib.sha256(levels[0].ljust(BLOCK, b'\0')).digest(), \
        [len(x) for x in levels] + [len(image)]


def nca(section, fs, key):
    """An NCA3 Program NCA with one section; section is its bytes as stored."""
    section = section.ljust(len(section) + 511 & ~511, b'\0')
    head = bytearray(0xc00)
    head[0x200:0x204] = b'NCA3'
    struct.pack_into('<QQ', head, 0x208, 0xc00 + len(section), BASE_ID)
    struct.pack_into('<II', head, 0x240, 6, 6 + len(section) // 512)
    head[0x280:0x2a0] = hashlib.sha256(fs).digest()
    head[0x320:0x330] = Cipher(algorithms.AES(AREA_KEY), modes.ECB()).encryptor().update(key)
    head[0x400:0x600] = fs
    stored = b''.join(Cipher(algorithms.AES(HEADER_KEY), modes.XTS(i.to_bytes(16, 'big'))).encryptor()
                      .update(bytes(head[i * 512:i * 512 + 512])) for i in range(6))
    return stored + section


def fs_header(crypto, master, sizes, counter):
    fs = bytearray(512)
    fs[0:5] = bytes([2, 0, 0, 3, crypto])
    struct.pack_into('<4sIII', fs, 8, b'IVFC', 0x20000, 32, 7)
    for i, size in enumerate(sizes):
        struct.pack_into('<QQII', fs, 0x18 + i * 24, i * BLOCK, size, 12, 0)
    fs[0xc8:0xe8] = master
    if crypto == 4:
        struct.pack_into('<QQ4s', fs, 0x100, RELOC, 0x8000, b'BKTR')
        struct.pack_into('<QQ4s', fs, 0x120, SUBSEC, 0x8000, b'BKTR')
    fs[0x140:0x148] = counter[::-1]
    return bytes(fs)


def nsp(data):
    name = b'program.nca\0'
    return struct.pack('<4sIII', b'PFS0', 1, len(name), 0) + struct.pack('<QQII', 0, len(data), 0, 0) + name + data


def table(entries, total=0):
    """A relocation or subsection table with one bucket."""
    return (struct.pack('<IIQ', 0, 1, total).ljust(0x4000, b'\0')
            + struct.pack('<IIQ', 0, len(entries), total) + b''.join(entries)).ljust(0x8000, b'\0')


class MergeTests(unittest.TestCase):
    """The program as the release ships it: toolchain/builder's when it is of these sources, else built here."""

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        out = ROOT / 'toolchain' / 'builder'
        stamp = out / 'identity.txt'
        cls.exe = out / build_builder.EXE
        if not cls.exe.is_file() or not stamp.is_file() or stamp.read_text().strip() != build_builder.identity():
            cls.exe = None
            if build_builder.find_cargo():
                out = Path(cls.tmp.name) / 'builder'
                subprocess.run([sys.executable, str(ROOT / 'tools' / 'build_builder.py'), '--out', str(out)], check=True,
                               capture_output=True)
                cls.exe = out / build_builder.EXE

    def setUp(self):
        if self.exe is None:
            no_cargo(self)
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)
        noise = b''.join(hashlib.sha256(struct.pack('<I', i)).digest() for i in range(1200))
        self.base_image = romfs([('a.bin', noise[:20000]), ('b.bin', noise[20000:])])
        changed = bytearray(self.base_image)
        # the update changes the image from its block 3 to the middle of block 5
        self.cut = IMAGE + 3 * BLOCK, IMAGE + 5 * BLOCK + 0x800
        for i in range(self.cut[0] - IMAGE, self.cut[1] - IMAGE):
            changed[i] ^= 0x5a
        self.image = bytes(changed)
        self.base_plain, self.base_master, self.sizes = levels_of(self.base_image)
        self.plain, self.master, _ = levels_of(self.image)
        end = len(self.plain)
        # (offset in the merged section, offset in the file it is from, from the update)
        self.relocs = [[0, 0, 1], [IMAGE, IMAGE, 0], [self.cut[0], IMAGE, 1], [self.cut[1], self.cut[1], 0]]
        self.total = end
        self.subsecs = [(0, 5), (IMAGE, 9), (IMAGE + BLOCK, 12)]
        (self.dir / 'keys').write_text(f'header_key = {HEADER_KEY.hex()}\nkey_area_key_application_00 = {AREA_KEY.hex()}\n')

    def write(self, base_flip=None, update_flip=None):
        """The two game files; base_flip and update_flip: the section offset of a byte to damage."""
        base = bytearray(ctr(BASE_KEY, BASE_COUNTER, 0, self.base_plain))
        patch = self.plain[:IMAGE] + self.plain[self.cut[0]:self.cut[1]]
        stored = bytearray(UPDATE_SECTION)
        ends = [at for at, _ in self.subsecs[1:]] + [len(patch)]
        for (at, value), end in zip(self.subsecs, ends):
            stored[at:end] = ctr(UPDATE_KEY, UPDATE_COUNTER[:4] + struct.pack('>I', value), at, patch[at:end])
        for at, entries in ((RELOC, table([struct.pack('<QQI', *r) for r in self.relocs], self.total)),
                            (SUBSEC, table([struct.pack('<QII', at, 0, value) for at, value in self.subsecs]))):
            stored[at:at + len(entries)] = ctr(UPDATE_KEY, UPDATE_COUNTER, at, entries)
        for data, flip in ((base, base_flip), (stored, update_flip)):
            if flip is not None:
                data[flip] ^= 1
        (self.dir / 'base.nsp').write_bytes(nsp(nca(bytes(base), fs_header(3, self.base_master, self.sizes, BASE_COUNTER), BASE_KEY)))
        (self.dir / 'update.nsp').write_bytes(nsp(nca(bytes(stored), fs_header(4, self.master, self.sizes, UPDATE_COUNTER), UPDATE_KEY)))

    def merge(self, **damage):
        self.write(**damage)
        out = self.dir / 'out' / 'romfs'
        r = subprocess.run([str(self.exe), 'merge-romfs', '--base', str(self.dir / 'base.nsp'), '--update',
                            str(self.dir / 'update.nsp'), '--keys', str(self.dir / 'keys'), '--output', str(out),
                            '--progress'], capture_output=True, text=True, timeout=60)   # a merge that hangs fails here
        self.assertEqual([p.name for p in out.parent.glob('*')] if out.parent.is_dir() else [],
                         ['romfs'] if r.returncode == 0 else [])
        return r, out

    def fails(self, text, **damage):
        r, _ = self.merge(**damage)
        self.assertEqual(r.returncode, 1, r.stderr)
        self.assertIn(f'xcx-builder error: {text}', r.stderr)

    def test_the_update_goes_onto_the_base_game(self):
        r, out = self.merge()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual((out / 'romfs.bin').read_bytes(), self.image)
        index = json.loads((out / 'index.json').read_text())
        self.assertEqual((index['romfs_size'], index['romfs_sha256']), (len(self.image), hashlib.sha256(self.image).hexdigest()))
        self.assertEqual([(f['path'], f['size']) for f in index['files']], [('a.bin', 20000), ('b.bin', 1200 * 32 - 20000)])

    def test_a_table_that_points_at_the_end_of_the_section(self):
        self.relocs[2][1] = UPDATE_SECTION   # once read nothing there for ever
        self.fails('update file: BKTR patch read out of bounds')

    def test_a_table_with_an_offset_twice(self):
        self.relocs[3][0] = self.relocs[2][0]
        self.fails('update file: BKTR relocation table out of order')

    def test_a_table_that_points_at_other_sound_data_of_the_base_game(self):
        self.relocs[1][1] ^= 2 * BLOCK
        self.fails('update file: IVFC level 5 block 0 failed')

    def test_damaged_files_are_named(self):
        self.fails('base file: IVFC level 5 block 1 failed', base_flip=IMAGE + BLOCK + 7)
        self.fails('update file: IVFC level 5 block 3 failed', update_flip=IMAGE + 7)
        self.fails('update file: IVFC level 0 block 0 failed', update_flip=3)
        # block 5 is from both files: the base game's own hashes tell which one is damaged
        self.fails('base file: IVFC level 5 block 5 failed', base_flip=IMAGE + 5 * BLOCK + 0x900)
        self.fails('update file: IVFC level 5 block 5 failed', update_flip=IMAGE + 2 * BLOCK + 7)

    def test_sha256_matches_hashlib(self):
        p = self.dir / 'sample.bin'
        data = b'Xenoblade Chronicles X Recomp\n' * 50000
        p.write_bytes(data)
        r = subprocess.run([str(self.exe), 'sha256', str(p), '--progress'], capture_output=True, text=True, check=True)
        self.assertEqual(r.stdout.strip(), hashlib.sha256(data).hexdigest())
        self.assertIn('"event":"progress"', r.stderr)

    def test_the_program_needs_no_visual_c_runtime(self):
        self.assertNotIn(b'vcruntime', self.exe.read_bytes().lower())


class SourceTests(unittest.TestCase):
    def test_the_crates_own_tests(self):
        cargo = build_builder.find_cargo()
        if cargo is None:
            no_cargo(self)
        r = subprocess.run([str(cargo), 'test', '--locked', '--manifest-path', str(build_builder.CRATE / 'Cargo.toml')],
                           capture_output=True, text=True, encoding='utf-8', errors='replace')
        self.assertEqual(r.returncode, 0, r.stdout[-3000:] + r.stderr[-3000:])

    def test_identity_is_deterministic(self):
        self.assertEqual(build_builder.identity(), build_builder.identity())
        self.assertEqual(len(build_builder.identity()), 64)


if __name__ == '__main__':
    unittest.main()
