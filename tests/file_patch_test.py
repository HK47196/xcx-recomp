"""File patches (docs/file-patches.md): tools/file_patch.py makes them, runtime/file_patch.c puts them on the game's
copy. On made-up files: the two agree, a patch adds none of the game's bytes, and a patch for another copy of the file,
or a damaged one, is refused. file_patch_serve (tests/file_patch_serve_check.c): each file built and written once, opens
of other files never waiting on a build, outputs of an earlier start served without writing, damaged ones made again.
    python tests/file_patch_test.py        (needs clang: MSYS2 UCRT64, or XCX_CLANG=<path to clang>)
"""
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import file_patch  # noqa: E402


def clang():
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


def game_file(seed, n=20000):
    """A made-up game file: random words with repeats, as a script's tables have."""
    rnd = random.Random(seed)
    words = [bytes(rnd.randrange(256) for _ in range(rnd.randrange(3, 12))) for _ in range(300)]
    out = bytearray()
    while len(out) < n:
        out += rnd.choice(words) if rnd.random() < 0.7 else bytes(rnd.randrange(256) for _ in range(5))
    return bytes(out[:n])


def changed(src, seed):
    """src with a block inserted, one rewritten, one moved and data appended: what a script edit does."""
    rnd = random.Random(seed)
    d = bytearray(src)
    d[100:104] = b'\x01\x02\x03\x04'                                   # a header word rewritten
    d[5000:5000] = b'our own code ' * 20                               # inserted in the middle
    d[9000:9400] = d[15000:15400]                                      # a section moved
    d += bytes(rnd.randrange(256) for _ in range(700))                 # appended tables
    return bytes(d)


@unittest.skipUnless(clang(), 'needs clang (MSYS2 UCRT64, or XCX_CLANG)')
class FilePatch(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.dir = Path(cls.tmp.name)
        cls.exe = cls.dir / ('file_patch_check' + ('.exe' if os.name == 'nt' else ''))
        subprocess.run([clang(), '-O1', '-Wall', '-Werror', str(ROOT / 'tests/file_patch_check.c'), '-o', str(cls.exe)],
                       check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_c(self, src, patch):
        (self.dir / 'src').write_bytes(src)
        (self.dir / 'p').write_bytes(patch)
        r = subprocess.run([str(self.exe), str(self.dir / 'src'), str(self.dir / 'p'), str(self.dir / 'out')],
                           capture_output=True, text=True)
        return r.returncode, r.stdout.strip(), (self.dir / 'out').read_bytes() if r.returncode == 0 else None

    def test_the_runtime_makes_what_the_tool_made(self):
        for seed in range(4):
            with self.subTest(seed=seed):
                src = game_file(seed)
                dst = changed(src, seed)
                p = file_patch.make(src, dst)
                code, line, out = self.run_c(src, p)
                self.assertEqual((code, out), (0, dst), line)
                self.assertEqual(file_patch.apply(src, p), dst)

    def test_a_patch_holds_none_of_the_games_content(self):
        src = game_file(7)
        p = file_patch.make(src, changed(src, 7))
        self.assertLess(file_patch.longest_game_run(src, p), file_patch.MIN_COPY)
        self.assertLess(len(p), 2000)                                  # the game's 20,000 bytes are not in it

    def test_long_runs_of_one_byte_and_moved_blocks(self):
        src = bytes(3000) + game_file(11, 6000) + b'\xff' * 3000
        dst = src[6000:9000] + b'\x07' * 9 + src[:4000] + game_file(12, 500) + src[3000:6000]
        p = file_patch.make(src, dst)
        self.assertEqual(file_patch.apply(src, p), dst)
        self.assertLess(file_patch.longest_game_run(src, p), file_patch.MIN_COPY)

    def test_names_for_numbers(self):
        src = game_file(5)
        dst = bytearray(changed(src, 5))
        dst[200:200] = bytes.fromhex('0100A6F1') + bytes.fromhex('F1A60002') + src[4000:4100] + bytes.fromhex('0100A6F1')
        dst[9000:9002] = bytes.fromhex('5CF3')   # two bytes, in the middle of the game's own
        marks = {'F1A60001': '@flag:a/one', '0xF1A60002': '@flag:two', 'F35C': '@flag:a/one'}
        # two-byte marks turn up by chance in 20 KB, so this one is cleared from both copies first
        src = src.replace(b'\xf3\x5c', b'\0\0').replace(b'\x5c\xf3', b'\0\0')
        keep = bytes(dst[9000:9002])
        dst = bytearray(bytes(dst).replace(b'\xf3\x5c', b'\0\0').replace(b'\x5c\xf3', b'\0\0'))
        dst[9000:9002] = keep
        p = file_patch.make(src, bytes(dst), marks)
        self.assertEqual(p[4:8], b'\2\0\0\0')
        self.assertLess(file_patch.longest_game_run(src, p), file_patch.MIN_COPY)
        self.assertEqual([o for o in file_patch.ops_of(p) if o[0] == 3],
                         [(3, 4, 0, '@flag:a/one'), (3, 4, 1, '@flag:two'), (3, 4, 0, '@flag:a/one'),
                          (3, 2, 0, '@flag:a/one')])

        def with_numbers(one, two):
            out = bytearray(dst)
            out[200:204] = out[308:312] = struct.pack('<I', one)
            out[204:208] = struct.pack('>I', two)
            out[9000:9002] = struct.pack('<H', one)
            return bytes(out)
        code, line, out = self.run_c(src, p)   # the patch alone: 0 for each number
        self.assertEqual((code, out), (0, with_numbers(0, 0)), line)
        self.assertEqual(file_patch.apply(src, p), out)
        self.assertEqual(file_patch.apply(src, p, {'@flag:a/one': 0xC001, '@flag:two': 0xC123}),
                         with_numbers(0xC001, 0xC123))
        with self.assertRaisesRegex(ValueError, '"@flag:two" has no number'):
            file_patch.apply(src, p, {'@flag:a/one': 0xC001})
        with self.assertRaisesRegex(ValueError, "doesn't fit 2 bytes"):
            file_patch.apply(src, p, {'@flag:a/one': 0x10000, '@flag:two': 1})
        # a patch without names is the version every build reads
        self.assertEqual(file_patch.make(src, bytes(dst))[4:8], b'\1\0\0\0')

    def test_marks_that_cant_be_used(self):
        src = bytes(range(256)) * 4
        one = src + bytes.fromhex('F1A60001')
        for dst, marks, reason in (
                (one, {'F1A6': '@flag:a', 'F1A60001': '@flag:b'}, 'overlap'),
                (one, {'F1A60009': '@flag:a'}, 'not in the changed copy'),
                (one + bytes.fromhex('0100A6F1'), {'F1A60001': '@flag:a'}, 'both byte orders'),
                (one, {'04050607': '@flag:a'}, "in the game's copy"),
                (one, {'07060504': '@flag:a'}, "in the game's copy"),
                (one, {'ABCDCDAB': '@flag:a'}, 'the same in both byte orders'),
                (one, {'F1A600': '@flag:a'}, '4 or 8 hex digits'),
                (one, {'F1A60001': '@row:a'}, 'is not @flag:'),
                (one, {'F1A60001': '@flag:'}, 'is not @flag:'),
                (one, {'F1A60001': '@flag:a\nb'}, 'is not @flag:')):
            with self.subTest(marks=marks), self.assertRaisesRegex(ValueError, reason):
                file_patch.make(src, dst, marks)

    def test_the_command_line(self):
        src, out, p = self.dir / 'game', self.dir / 'changed', self.dir / 'cli.xpatch'
        src.write_bytes(game_file(6))
        out.write_bytes(game_file(6) + bytes.fromhex('0100A6F1'))

        def cli(*args):
            return subprocess.run([sys.executable, str(ROOT / 'tools/file_patch.py'), *map(str, args)],
                                  capture_output=True, text=True)
        r = cli('make', src, out, p, 'F1A60001=@flag:a=b')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('the number of @flag:a=b goes in 1 place(s)', r.stdout)
        self.assertEqual(cli('check', src, p).returncode, 0)
        for marks in (['F1A60001'], ['F1A60001=@flag:a', 'F1A60001=@flag:b']):
            r = cli('make', src, out, p, *marks)
            self.assertEqual((r.returncode, r.stderr), (1, ''), r.stdout)
        self.assertEqual(cli('make', src, out, p, 'F1A60001=@flag:a').returncode, 0)
        made = self.dir / 'made'
        self.assertEqual(cli('apply', src, p, made, '@flag:a=0xC005').returncode, 0)
        self.assertEqual(made.read_bytes(), game_file(6) + b'\x05\xc0\0\0')

    def test_patches_that_cant_be_used(self):
        src = game_file(3)
        p = file_patch.make(src, changed(src, 3))
        other = bytearray(src)
        other[10] ^= 1
        # a patch whose header names the result its operations would make if they were cut short: refused all the
        # same, by the tool as by the runtime
        head = lambda dst: b'XPAT' + struct.pack('<IIQIQ', 1, len(src), file_patch.fnv64(src), len(dst),
                                                 file_patch.fnv64(dst))
        cases = [
            ('made from another copy', 'another copy', bytes(other), p),
            ('cut short', 'damaged', src, p[:-3]),
            ('another tag', 'not a file patch', src, b'XPAX' + p[4:]),
            ('shorter than the header', 'not a file patch', src, p[:20]),
            ('a copy past the end of the game\'s copy', 'damaged', src,
             head(src[-100:]) + struct.pack('<BII', 1, len(src) - 100, 200)),
            ('an add past the end of the patch', 'damaged', src, head(b'abc') + struct.pack('<BI', 2, 10) + b'abc'),
            ('a cut-off operation', 'damaged', src, head(b'') + struct.pack('<B', 1) + b'\0\0'),
            ('a result past the largest', 'damaged', src,
             b'XPAT' + struct.pack('<IIQIQ', 1, len(src), file_patch.fnv64(src), 1 << 30, 0)),
            ('a later version', 'not a file patch', src, p[:4] + b'\3' + p[5:]),
            ('a name in a patch of version 1', 'damaged', src, head(bytes(4)) + b'\3\4\0\1a'),
        ]
        # with operations 3, the hash is the one the header would have if the runtime took them, so the operation itself is
        # what gets a patch refused
        head2 = lambda dst, named=b'': b'XPAT\2' + head(dst)[5:24] + struct.pack('<Q', file_patch.fnv64(named + dst))
        cases += [(what, 'damaged', src, head2(bytes(n), op) + op) for what, n, op in (
            ('a number of three bytes', 3, b'\3\3\0\1a'),
            ('an unknown byte order', 4, b'\3\4\2\1a'),
            ('a name without a letter', 4, b'\3\4\0\0'),
            ('a name past the end of the patch', 4, b'\3\4\0\5a'),
            ('a number cut off', 4, b'\3\4'),
            ('a name with a 0', 4, b'\3\4\0\3a\0b'),
            ('a name with a line break', 4, b'\3\4\0\3a\nb'),
            ('a number past the end of the result', 3, b'\3\4\0\1a'))]
        # a whole, right patch and then the start of one more operation that ends with the file
        sound = b'\3\4\0\7@flag:a'
        self.assertEqual(self.run_c(src, head2(bytes(4), sound) + sound)[0], 0)
        self.assertEqual(file_patch.apply(src, head2(bytes(4), sound) + sound), bytes(4))
        cases += [('a whole patch, then %s' % tail.hex(), 'damaged', src, head2(bytes(4), sound) + sound + tail)
                  for tail in (b'\3\4\0\7', b'\3\xc8\0\7', b'\3\4\0\xff', b'\1', b'\2', b'\3', b'\7',
                               b'\1\0\0\0\0\xff\xff\xff\xff', b'\2\1\0\0\0')]
        # one bit changed in a name or its byte order
        flips = head2(bytes(4), sound) + sound
        cases += [('a changed ' + what, 'damaged', src, flips[:-len(sound) + i] + bytes([flips[-len(sound) + i] ^ bit]) +
                   flips[len(flips) - len(sound) + i + 1:]) for what, i, bit in (('byte order', 2, 1), ('name', 10, 2))]
        for what, reason, s, patch in cases:
            with self.subTest(what):
                code, line, _ = self.run_c(s, patch)
                self.assertEqual(code, 1, line)
                self.assertIn(reason, line)
                with self.assertRaises(ValueError) as e:
                    file_patch.apply(s, patch)
                self.assertIn(reason, str(e.exception))


GAME_N = 4096   # as tests/file_patch_serve_check.c's made-up game files


@unittest.skipUnless(clang(), 'needs clang (MSYS2 UCRT64, or XCX_CLANG)')
class Serve(unittest.TestCase):
    def test_serve(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            exe = tmp / 'file_patch_serve_check.exe'
            plat = 'win32' if os.name == 'nt' else 'linux'
            libs = ['-lwinmm', '-lbcrypt'] if os.name == 'nt' else ['-lpthread', '-lm', '-ldl']
            rt = ROOT / 'runtime'
            sys.path.insert(0, str(ROOT / 'tests'))
            import tsan_util
            cc = clang()
            tsan = tsan_util.enabled()
            # no -Werror: the platform files' headers warn on some clang versions (as tests/romfs_mods_test.py)
            subprocess.run([cc, '-std=gnu11', '-O1', *tsan_util.compile_flags(tsan=tsan, opt=None), '-Wall',
                            f'-I{rt}', f'-I{rt / "platform"}', str(ROOT / 'tests/file_patch_serve_check.c'),
                            str(rt / f'platform/{plat}.c'), str(rt / 'platform/common.c'),
                            *tsan_util.link_flags(tsan=tsan), *libs, '-o', str(exe)], check=True)
            patches = tmp / 'patches'
            patches.mkdir()
            for i, key in [(i, f'k{i}') for i in range(300)] + [(7, 'slow'), (7, 'slow2'), (7, 'slow3'), (0, 'd/e/k'),
                                                                 (0, 'empty')]:
                game = bytes((i + j) & 255 for j in range(GAME_N))
                (patches / f'{key}.xpatch').parent.mkdir(parents=True, exist_ok=True)
                result = b'' if key == 'empty' else b'mod!' + game
                (patches / f'{key}.xpatch').write_bytes(file_patch.make(game, result))
            game0 = bytes(j & 255 for j in range(GAME_N))
            names = lambda body, marks: file_patch.make(game0, body, marks)
            named = b'mod!' + game0 + bytes.fromhex('0100A6F1') + bytes.fromhex('F1A60002')
            (patches / 'names.xpatch').write_bytes(names(named, {'F1A60001': '@flag:one', 'F1A60002': '@flag:two'}))
            (patches / 'noname.xpatch').write_bytes(names(named, {'F1A60001': '@flag:one', 'F1A60002': '@flag:gone'}))
            # as a later tool might write it: a kind of name this build gives no number for
            number = lambda width, name: (3, width, 0, name)
            by_hand = lambda ops, body: file_patch._join(ops, GAME_N, file_patch.fnv64(game0), len(body),
                                                         file_patch._result_hash(ops, body))
            (patches / 'kind.xpatch').write_bytes(by_hand([number(4, '@rowx:two')], bytes(4)))
            # 2-byte numbers, one of them the end of the result
            short = [number(2, '@flag:two'), (2, b'middle'), number(2, '@flag:one')]
            (patches / 'short.xpatch').write_bytes(by_hand(short, b'\0\0middle\0\0'))
            (patches / 'bad.xpatch').write_bytes(b'XPAT' + bytes(40))   # made from no copy of anything
            (patches / 'blocked.xpatch').write_bytes(file_patch.make(game0, b'mod!' + game0))   # its result can't be written
            (patches / 'loose.xpatch').write_bytes(file_patch.make(game0, b'mod!' + game0))   # a file the archive lacks
            env = tsan_util.run_env(tsan=tsan, cc=cc)
            run = subprocess.run(tsan_util.wrap_cmd([str(exe), str(tmp / 'profile'), str(patches)], tsan=tsan),
                                 capture_output=True, text=True, env=env, timeout=tsan_util.scale_s(60, tsan=tsan))
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertTrue(run.stdout.startswith('ok '), run.stdout)


if __name__ == '__main__':
    unittest.main()
