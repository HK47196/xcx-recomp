"""The archive reader's own process (runtime/mod_archive.c and mod_archive_read.c, xcx --mod-archive): it reads zip, RAR and
7z, refuses what an archive made to do harm brings, and a crash, a hang, too much memory, an answer that is a lie or a caller
that is gone end in a plain result with no process left behind.

    python tests/mod_archive_test.py
    XCX_ARCHIVE_DAMAGED=10000 python tests/mod_archive_test.py DamagedTest   (default 400 copies; with the address checker
                                                                              where the compiler has it)
"""
import io
import json
import lzma
import os
import random
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
import zipfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(ROOT / 'tests'), str(ROOT / 'tools')]
import libarchive_units  # noqa: E402
from archive_maker import LZMA2, head5, rar4, rar5, seven, seven_close, seven_open, vint, zip_raw  # noqa: E402
from build_unpack import fixture  # noqa: E402
from coop_addon_test import clang  # noqa: E402

OK, NO_START, STOPPED, SILENT = range(4)
WIN = os.name == 'nt'


def msvc_checker(work):
    """(compiler flags, linker command without its files) that turn on Visual Studio's address checker: on Windows the
    clang of the build has none of its own. None when Visual Studio isn't installed."""
    vs = sorted(Path(os.environ['ProgramFiles']).glob('Microsoft Visual Studio/*/*/VC/Tools/MSVC/*/lib/x64/clang_rt.asan-x86_64.lib'))
    kits = sorted(Path(os.environ.get('ProgramFiles(x86)', 'C:/')).glob('Windows Kits/10/Include/*/ucrt'))
    if not vs or not kits:
        return None
    tools, kit = vs[0].parents[2], kits[-1].parent
    # what our sources and libarchive's expect of mingw's headers and clang's own library
    (work / 'names.h').write_text('#pragma once\ntypedef long long ssize_t;\ntypedef int pid_t;\ntypedef unsigned short mode_t;\n')
    (work / 'strings.h').write_text('#pragma once\n#include <string.h>\n#define strcasecmp _stricmp\n#define strncasecmp _strnicmp\n')
    (work / 'names.c').write_text("""unsigned __int128 __udivti3(unsigned __int128 a, unsigned __int128 b) {
    unsigned __int128 q = 0, r = 0;
    for (int i = 127; i >= 0; i--) {
        r = r << 1 | (a >> i & 1);
        if (r >= b) r -= b, q |= (unsigned __int128)1 << i;
    }
    return q;
}
""")
    linker = work / 'lld-link.exe'   # the same program as ld.lld: its name says which linker it is
    shutil.copy2(Path(clang()).parent / 'ld.lld.exe', linker)
    libs = [tools / 'lib' / 'x64', *(kit.parents[1] / 'Lib' / kit.name / d / 'x64' for d in ('ucrt', 'um'))]
    # clang's own intrinsics (liblzma's SSE2), which Visual Studio's headers only declare
    inline = Path(subprocess.run([clang(), '-print-resource-dir'], capture_output=True, text=True, check=True).stdout.strip()) / 'include'
    flags = ['--target=x86_64-pc-windows-msvc', '-g', '-w', '-fsanitize=address', '-D_CRT_SECURE_NO_WARNINGS', '-include', str(work / 'names.h'),
             *(f'-isystem{i}' for i in (inline, tools / 'include', kit / 'ucrt', kit / 'um', kit / 'shared', work))]
    return flags, [str(linker), '/nologo', '/debug', '/defaultlib:libcmt', *(f'/libpath:{lib}' for lib in libs),
                   '/wholearchive:clang_rt.asan-x86_64.lib',
                   *(f'{n}.lib' for n in 'pdh bcrypt psapi shell32 winmm ntdll ws2_32 user32 advapi32 ole32'.split())]


def build(name, checker=False):
    """(program, environment) of tests/mod_archive_check.c with the reader. checker: with the address checker, None where
    there is none."""
    cc = clang()
    if not cc:
        if os.environ.get('XCX_REQUIRE_CLANG'):
            raise AssertionError('no clang (XCX_CLANG)')
        raise unittest.SkipTest('no clang')
    work = ROOT / 'build' / 'test' / name
    work.mkdir(parents=True, exist_ok=True)
    exe = work / (name + '_check' + ('.exe' if WIN else ''))
    env = dict(os.environ, XCX_ARCHIVE_FAULTS='1')
    if WIN:
        env['PATH'] = str(Path(cc).parent) + os.pathsep + env.get('PATH', '')
    libs = ['-lpdh', '-lbcrypt', '-lpsapi', '-lshell32', '-lwinmm', '-lntdll', '-lws2_32'] if WIN else ['-lpthread', '-ldl', '-lm']
    flags, link = ['-Wall', '-Werror'], [cc]
    sources = [ROOT / 'tests' / 'mod_archive_check.c', *(ROOT / 'runtime' / f for f in (
        'mod_archive.c', 'mod_archive_read.c', 'mod_zip.c', 'platform/common.c', 'platform/win32.c' if WIN else 'platform/linux.c'))]
    if checker:
        flags = ['-g', '-fsanitize=address']
        link += ['-fsanitize=address']
        if WIN:
            found = msvc_checker(work)
            if not found:
                return None
            flags, link = found
            libs = []
            sources.append(work / 'names.c')
        flags = [*flags, '-DMOD_ARCHIVE_MEMORY=(1ull<<46)']   # the checker's own memory is far more than the limit

    def one(src):
        obj = work / (src.stem + '.o')
        r = subprocess.run([cc, '-std=gnu11', '-O1', *flags, '-c', str(src), '-o', str(obj)], capture_output=True, text=True, env=env)
        if r.returncode:
            raise AssertionError(r.stdout + r.stderr)
        return str(obj)
    objects = [*map(one, sources), *libarchive_units.build(cc, work, flags, env)]
    out = [f'/out:{exe}'] if checker and WIN else ['-o', str(exe)]
    r = subprocess.run([*link, *out, *objects, *libs], capture_output=True, text=True, env=env)
    if r.returncode:
        if checker and not WIN and 'asan' in r.stderr:
            return None   # a clang without its checker's library
        raise AssertionError(r.stdout + r.stderr)
    return exe, env


class ModArchiveTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        exe, cls.env = build('mod_archive')
        # a program of this run's own name, so that running() never counts the readers of the same test elsewhere on the PC
        cls.exe = exe.with_name(f'mod_archive_{os.getpid()}{exe.suffix}')
        shutil.copy2(exe, cls.exe)

    @classmethod
    def tearDownClass(cls):
        for _ in range(40):   # Windows keeps the file until an ended process is cleared away
            try:
                return cls.exe.unlink()
            except PermissionError:
                time.sleep(0.1)

    def ask(self, request, quiet=5000, **env):
        t = time.monotonic()
        r = subprocess.run([str(self.exe), request, str(quiet)], capture_output=True, text=True, timeout=60, env=dict(self.env, **env))
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        result, code, answer = r.stdout.rstrip('\n').split(' ', 2)
        return int(result), int(code), answer, time.monotonic() - t

    def running(self):
        """How many of this run's readers there are, also one whose caller is gone."""
        if WIN:
            out = subprocess.run(['tasklist', '/FI', f'IMAGENAME eq {self.exe.name}', '/NH', '/FO', 'CSV'], capture_output=True, text=True).stdout
            return out.count(self.exe.name)
        return int(subprocess.run(['pgrep', '-cf', str(self.exe)], capture_output=True, text=True).stdout or 0)

    def gone(self):   # the system takes a moment to clear an ended process away
        for _ in range(40):
            if not self.running():
                return
            time.sleep(0.1)
        self.fail('the reader still runs')

    def test_answers(self):
        for _ in range(20):
            result, code, answer, _s = self.ask('ping')
            self.assertEqual((result, code), (OK, 0))
            self.assertTrue(json.loads(answer)['ok'])

    def test_an_answer_is_a_good_end(self):
        """The game closes stdin once it has the answer: that is no cancel, however late the process ends."""
        self.assertEqual(self.ask('linger')[:2], (OK, 0))

    def test_a_crash_is_an_answer(self):
        result, code, answer, took = self.ask('crash')
        self.assertEqual((result, answer), (STOPPED, ''))
        self.assertNotEqual(code, 0)
        self.assertLess(took, 5)   # no dialog, no wait

    def test_running_sees_a_reader(self):
        """Else gone() would pass whatever still runs."""
        p = subprocess.Popen([str(self.exe), 'hang', '3000'], stdout=subprocess.DEVNULL, env=self.env)
        time.sleep(1)
        self.assertEqual(self.running(), 2)   # the caller and its reader
        self.assertEqual(p.wait(20), 0)
        self.gone()

    def test_a_hang_is_ended(self):
        result, _code, answer, took = self.ask('hang', 500)
        self.assertEqual((result, answer), (SILENT, ''))
        self.assertLess(took, 5)
        self.gone()

    def test_a_reader_that_does_not_read_is_ended(self):
        """A request larger than the pipe holds is still being sent then."""
        result, _code, answer, took = self.ask('x' * (20000 if WIN else 100000), 500, XCX_ARCHIVE_FAULTS='deaf')
        self.assertEqual((result, answer), (SILENT, ''))
        self.assertLess(took, 5)
        self.gone()

    def test_memory_has_a_limit(self):
        result, code, answer, _s = self.ask('eat', 30000)
        self.assertEqual((result, code), (OK, 0))
        self.assertTrue(700 <= json.loads(answer)['mb'] <= 1024, answer)

    def test_nonsense_and_faults_need_their_key(self):
        self.assertEqual(self.ask('dance')[:3], (STOPPED, 2, ''))
        self.assertEqual(self.ask('crash', XCX_ARCHIVE_FAULTS='0')[:3], (STOPPED, 2, ''))
        self.assertEqual(self.ask('x' * 5000)[0], STOPPED)

    def test_a_hung_reader_goes_with_its_caller(self):
        self.assertEqual(subprocess.run([str(self.exe), 'leave'], env=self.env, timeout=30).returncode, 0)
        self.gone()


class ReadTest(unittest.TestCase):
    """Good archives, and what a hostile one brings (every kind, both sides of the pipe)."""

    @classmethod
    def setUpClass(cls):
        cls.exe, cls.env = build('mod_archive')
        cls.env = dict(cls.env, XCX_ARCHIVE_FAULTS='0')

    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='xcx-archive-')
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)
        self.out = self.dir / 'out'

    def file(self, data, name='a.bin'):
        path = self.dir / name
        path.write_bytes(data)
        return path

    def run_check(self, verb, lines, **env):
        ask = self.dir / 'ask.txt'
        ask.write_text(''.join(f'{line}\n' for line in lines), encoding='utf-8', newline='\n')
        r = subprocess.run([str(self.exe), verb, str(ask)], capture_output=True, timeout=120, env=dict(self.env, **env))
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        out = r.stdout.decode('utf-8').replace('\r\n', '\n').splitlines()
        return out[:-1], out[-1].split('\t')

    def list(self, path, **env):
        rows, end = self.run_check('list', [path], **env)
        return ([(t, int(n), name) for t, n, name in (r.split('\t') for r in rows)] if end == ['ok'] else None), end

    def refused(self, data, reason, detail=None):
        rows, end = self.list(data if isinstance(data, Path) else self.file(data))
        self.assertEqual(end[:2], ['no', reason], (rows, end))
        if detail is not None:
            self.assertIn(detail, end[2])

    def unpack(self, path, picks, **env):
        shutil.rmtree(self.out, ignore_errors=True)
        self.out.mkdir()
        _, end = self.run_check('unpack', [path, self.out, *(f'{i}\t{t}' for i, t in picks)], **env)
        return end, {p.relative_to(self.out).as_posix(): p.read_bytes() for p in self.out.rglob('*') if p.is_file()}

    FILES = [('Мод/', None), ('Мод/bdat/common.bdat', b'tables' * 5000), ('Мод/chr/empty.wimdo', b''), ('Мод/readme.txt', b'hello')]

    def kinds(self):
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, 'w', zipfile.ZIP_DEFLATED) as z:
            for name, data in self.FILES:
                z.writestr(name, data or b'')
        plain = [(n.rstrip('/'), d) for n, d in self.FILES]
        ascii_only = [(n.replace('Мод', 'Mod'), d) for n, d in plain]
        return {'zip': (buf.getvalue(), 'Мод'), 'rar5': (rar5(plain), 'Мод'), 'rar4': (rar4(ascii_only), 'Mod'),
                '7z': (seven(plain), 'Мод')}

    def test_lists_and_unpacks_every_kind(self):
        for kind, (data, top) in self.kinds().items():
            with self.subTest(kind):
                path = self.file(data, f'мой мод.{kind}')
                rows, end = self.list(path)
                self.assertEqual(end, ['ok'])
                self.assertEqual(rows, [('d', 0, top), ('f', 30000, f'{top}/bdat/common.bdat'), ('f', 0, f'{top}/chr/empty.wimdo'),
                                        ('f', 5, f'{top}/readme.txt')])
                end, got = self.unpack(path, [(1, 'romfs/bdat/common.bdat'), (2, 'romfs/chr/empty.wimdo')])
                self.assertEqual((end, got), (['ok'], {'romfs/bdat/common.bdat': b'tables' * 5000, 'romfs/chr/empty.wimdo': b''}))
                self.assertEqual(path.read_bytes(), data)

    def test_libarchives_own_archives(self):
        for name, file, size in (('test_read_format_rar5_stored.rar', 'helloworld.txt', 29),
                                 ('test_read_format_rar5_compressed.rar', 'test.bin', 1200)):
            path = fixture(name, self.dir)
            self.assertEqual(self.list(path)[0], [('f', size, file)])
            end, got = self.unpack(path, [(0, 'x')])
            self.assertEqual((end, len(got['x'])), (['ok'], size))
        _, end = self.list(fixture('test_read_format_rar5_unicode.rar', self.dir))
        self.assertEqual(end[:2], ['no', 'unsafe'])   # a link, named in letters far outside of Latin
        self.assertFalse(end[2].isascii(), end)
        for name, why in (('test_read_format_rar5_symlink.rar', 'unsafe'), ('test_read_format_rar5_hardlink.rar', 'unsafe'),
                          ('test_read_format_rar5_encrypted.rar', 'locked'), ('test_read_format_rar.rar', 'unsafe'),
                          ('test_read_format_rar_invalid1.rar', 'damaged')):
            with self.subTest(name):
                self.refused(fixture(name, self.dir), why)

    def test_every_7z_packing(self):
        """Solid and not, each of the ways 7-Zip packs; a file from the middle of a run comes out whole, past ones left out."""
        x86 = b''.join(b'\xe8' + (0x1000 - 5 * i).to_bytes(4, 'little', signed=True) for i in range(4000))   # calls, for the filter
        files = [('m/d', None), ('m/a.bdat', b'tables' * 5000), ('m/b.nso', x86), ('m/c', b''), ('m/e.bdat', bytes(range(256)) * 900), ('m/f.txt', b'end')]
        delta = [{'id': lzma.FILTER_DELTA, 'dist': 4}, *LZMA2]
        for name, filters in (('stored', None), ('lzma2', LZMA2), ('lzma', [{'id': lzma.FILTER_LZMA1, 'preset': 6}]),
                              ('bcj', [{'id': lzma.FILTER_X86}, *LZMA2]), ('delta', delta)):
            for per in (1, 2, 99):
                with self.subTest(f'{name} {per}'):
                    path = self.file(seven(files, filters, per))
                    rows, _ = self.list(path)
                    self.assertEqual(rows, [('d' if d is None else 'f', len(d or b''), n) for n, d in files])
                    for picks in ([1, 2, 3, 4, 5], [2], [4], [5], [1, 5], [3], [2, 4]):
                        end, got = self.unpack(path, [(i, f'romfs/{i}') for i in picks])
                        self.assertEqual((end, got), (['ok'], {f'romfs/{i}': files[i][1] for i in picks}))

    def test_libarchives_own_7z(self):
        for name, sizes in (('ppmd_bcj', None), ('bcj2_lzma2_1', None), ('lzma2_arm64', None)):
            with self.subTest(name):
                path = fixture(f'test_read_format_7zip_{name}.7z', self.dir)
                rows, end = self.list(path)
                self.assertEqual(end, ['ok'])
                end, got = self.unpack(path, [(i, f'f{i}') for i, row in enumerate(rows) if row[0] == 'f'])
                self.assertEqual((end, [len(got[f'f{i}']) for i, row in enumerate(rows) if row[0] == 'f']),   # and their checksums are right
                                 (['ok'], [row[1] for row in rows if row[0] == 'f']))
        for name, why in (('encryption', 'locked'), ('encryption_header', 'locked'), ('encryption_partially', 'locked'), ('symbolic_name', 'unsafe'),
                          ('entries_oom', None), ('folders_oom', None), ('packinfo_oom', None), ('malformed', None), ('malformed2', None),
                          ('malformed4', None), ('malformed_numfiles_oom', None)):
            with self.subTest(name):
                rows, end = self.list(fixture(f'test_read_format_7zip_{name}.7z', self.dir))
                self.assertEqual(end[0], 'no', (rows, end))
                self.assertIn(end[1], (why,) if why else ('damaged', 'memory', 'unsafe', 'many', 'large'), end)
        for name, why in (('zstd', 'method'), ('ppmd_oom', 'memory')):
            path = fixture(f'test_read_format_7zip_{name}.7z', self.dir)
            self.assertEqual(self.list(path)[1][:2], ['no', why])   # said before the player is asked, not when it is unpacked
            self.assertEqual(self.unpack(path, [(0, 'f')])[0][:2], ['no', why])

    def test_names_that_nothing_may_write(self):
        bad = ['../evil.dll', 'a/../../evil', '/etc/passwd', 'C:/evil', 'c:evil', 'a\\..\\evil', 'romfs/aux.bdat', 'romfs/CON',
               'romfs/a.', 'romfs/b ', 'romfs//c', 'a\nb', 'a\tb', 'x/' * 128 + 'y', 'n' * 1100, 'a?b', 'a*', 'com¹.txt', './a']
        for name in bad:
            for kind, data in (('zip', zip_raw([{'name': name.encode()}])), ('rar5', rar5([(name, b'x')])), ('rar4', rar4([(name, b'x')])),
                               ('7z', seven([(name, b'x')]))):
                if kind == '7z' and '\\' in name:
                    continue   # below
                if kind == 'rar4' and not name.isascii():
                    continue   # RAR 4 has such names in the system's code page
                with self.subTest(f'{kind} {name[:30]!r}'):
                    self.refused(data, 'unsafe')
        self.refused(rar5([(b'romfs/\xff\xfe', b'x')]), 'unsafe')
        self.refused(zip_raw([{'name': b'romfs/\xff\xfe'}]), 'unsafe')   # it says UTF-8 and is not
        self.refused(zip_raw([{'name': b'romfs/a\0b'}]), 'unsafe')

    def test_an_old_zips_names_are_read_as_setup_reads_them(self):
        """No UTF-8 mark: code page 437, so a folder of an older Windows in Russian is odd letters, not a refusal."""
        raw = 'Мод'.encode('cp866') + b'/romfs/a.bdat'
        self.assertEqual(self.list(self.file(zip_raw([{'name': raw, 'flags': 0}])))[0], [('f', 0, raw.decode('cp437'))])
        every = bytes(range(0x80, 0x100))
        self.assertEqual(self.list(self.file(zip_raw([{'name': every, 'flags': 0}])))[0], [('f', 0, every.decode('cp437'))])

    def test_links_and_devices(self):
        for mode in (0o120777, 0o020666, 0o060666, 0o010666, 0o140777):
            self.refused(zip_raw([{'name': b'romfs/a', 'mode': mode}]), 'unsafe', 'unsafe entry')
            self.refused(seven([('romfs/a', b'../../evil')], modes={'romfs/a': mode}), 'unsafe', 'romfs/a')
        # RAR 5's redirection record: a symbolic link, a Windows link, a junction, a hard link, a copy of another file
        for kind in range(1, 6):
            record = vint(5) + vint(kind) + vint(0) + vint(4) + b'evil'
            self.refused(rar5([('romfs/a', b'')], extra={'romfs/a': vint(len(record)) + record}), 'unsafe')

    def test_passwords_and_volumes(self):
        self.refused(seven([('a', b'x')], coder=(b'\x06\xf1\x07\x01', b'\x13\0')), 'locked')
        self.refused(self.file(seven([('a', b'x' * 9)], None)[:-20], 'a.7z.001'), 'volume')
        self.refused(self.file(seven([('a', b'x' * 9)], None)[:-20], 'a.7z'), 'damaged')
        self.refused(zip_raw([{'name': b'a', 'flags': 0x801}]), 'locked')
        self.refused(rar4([('a', b'x')], file_flags=4), 'locked')
        self.refused(rar4([('a', b'x')], main_flags=0x80), 'locked')
        self.refused(rar4([('a', b'x')], main_flags=0x01), 'volume')
        self.refused(rar5([('a', b'x')], main_flags=1), 'volume')
        self.refused(zip_raw([{'name': b'a'}], disk=2), 'volume')
        self.refused(b'PK\x07\x08' + b'\0' * 90, 'volume')

    def test_not_an_archive(self):
        self.refused(b'', 'kind')
        self.refused(b'MZ' + b'\0' * 500, 'kind')
        self.refused(b"7z\xbc\xaf'\x1c" + b'\0' * 90, 'damaged')
        self.refused(b"7z\xbc\xaf'\x1c", 'damaged')
        self.refused(self.dir / 'gone.zip', 'open')
        self.refused(zip_raw([{'name': b'a', 'method': 14, 'data': b'x'}]), 'method')
        self.refused(rar4([('a', b'x'), ('b', b'x')], file_flags={'b': 0x10}), 'method')   # solid: libarchive reads none in RAR 4
        self.refused(b'Rar!\x1a\x07\x00', 'damaged')

    def test_a_small_file_that_claims_much(self):
        # 20 GB in a small file: by the headers, and by what comes out
        self.refused(zip_raw([{'name': b'%d' % i, 'method': 8, 'data': b'', 'size': 0xFFFFFFF0} for i in range(5)]), 'large')
        self.refused(rar5([('a.bdat', b'x' * 100)], size=20 << 30), 'large')
        self.refused(seven([('a', b'x' * 1000000)], None, size=20 << 30), 'large')
        self.refused(seven([(f'f{i}', b'x' * 100) for i in range(5)], None, size=4 << 30), 'large')   # none of them alone
        path = self.file(seven([('a', bytes(100)), ('b', bytes(100))], size=5 << 30))   # what is there ends early
        self.assertEqual(self.unpack(path, [(1, 'b')])[0][0], 'no')
        # a dictionary of 4 GB, 1 GB (more than the process may have) and 256 MB
        for props, want in ((40, ['no', 'memory']), (36, ['no', 'memory']), (32, ['ok'])):
            data = seven([('a', b'x' * 5000)], coder=(b'\x21', bytes([props])))
            self.assertEqual(self.unpack(self.file(data), [(0, 'a')])[0][:2], want, props)
            self.assertEqual(self.list(self.file(data))[1][:2], want, props)
        for data in (zip_raw([{'name': b'a', 'method': 8, 'data': bytes(5 << 20), 'size': 10}]), seven([('a', b'x' * 5000)], size=10), rar5([('a', b'x' * 5000)], size=10),
                     zip_raw([{'name': b'a', 'data': b'x' * 50, 'size': 10}])):
            end, got = self.unpack(self.file(data), [(0, 'a')])
            self.assertEqual(end[:2], ['no', 'damaged'], end)
        end, _ = self.unpack(self.file(zip_raw([{'name': b'a', 'method': 8, 'data': b'x', 'size': 3 << 30}])), [(0, 'a')])
        self.assertIn(end[1], ('big-file', 'disk'))   # more than the process may have

    def test_many_entries(self):
        path = self.file(rar5([(f'f{i}', b'') for i in range(100001)]))
        self.refused(path, 'many')
        self.refused(seven([(f'f{i}', b'') for i in range(100001)]), 'many')
        rows, end = self.list(self.file(seven([(f'f{i}', b'') for i in range(100000)])))
        self.assertEqual((end, len(rows)), (['ok'], 100000))
        rows, end = self.list(self.file(rar5([(f'f{i}', b'') for i in range(100000)])))
        self.assertEqual((end, len(rows)), (['ok'], 100000))
        self.refused(rar5([('n' * 1000 + str(i), b'') for i in range(70000)]), 'many')   # over 64 MB of names

    def test_the_same_file_twice(self):
        for a, b in (('romfs/a', 'romfs/a'), ('romfs/a', 'romfs/a/b'), ('romfs/a/b', 'romfs/a')):
            for data in (rar5([('1', b'one'), ('2', b'two')]), seven([('1', b'one'), ('2', b'two')]), zip_raw([{'name': b'1', 'data': b'one'}, {'name': b'2', 'data': b'two'}])):
                end, got = self.unpack(self.file(data), [(0, a), (1, b)])
                self.assertEqual(end[1], 'twice', (a, b, end))
                self.assertEqual(list(got.values()), [b'one'])   # what is there is never written over

    def test_a_path_that_cannot_be_made(self):
        path = self.file(rar5([('a', b'x')]))
        for target in ('romfs/' + 'n' * 300, 'romfs/' + 'n' * 300 + '/a.bdat'):
            end, got = self.unpack(path, [(0, target)])
            self.assertEqual((end[:2], got), (['no', 'write'], {}))
        long = 'romfs/' + ('n' * 60 + '/') * 5 + 'a.bdat'   # over Windows' 260 characters with its folder; no limit on Linux
        self.assertEqual(self.unpack(path, [(0, long)])[0][:2], ['no', 'write'] if WIN else ['ok'])

    def test_a_rar_5_counts_whole(self):
        """To reach one file of a solid one, all before it are unpacked, wanted or not: the limit is on them all, as in a 7z,
        whatever the first main header says."""
        files = [(f'f{i}', b'') for i in range(5)]   # 4 GB each, by the headers
        self.refused(rar5(files, main_flags=4, size=4 << 30), 'large')
        first = rar5([])[:-len(head5(vint(5) + vint(0) + vint(0)))]
        solid = head5(vint(1) + vint(0) + vint(4))   # a second main header
        self.refused(first + solid + rar5(files, size=4 << 30)[len(first):], 'large')
        self.assertEqual(self.list(self.file(rar5(files[:3], size=4 << 30)))[1], ['ok'])
        self.assertEqual(self.list(self.file(rar5([('a', b'x'), ('b', b'y')], main_flags=4)))[1], ['ok'])
        path = self.file(rar5(files, main_flags=4, size=4 << 30))
        said = self.reader(f'unpack\n{path}\n{self.out}\n{1 << 30}\n4\t{4 << 30}\ta\n\n')
        self.assertEqual(said[-1], b'X\tlarge\tf4\n')

    def test_a_damaged_file(self):
        packed = bytearray(fixture('test_read_format_rar5_compressed.rar', self.dir).read_bytes())
        packed[len(packed) // 2] ^= 1
        stored = seven([('a', b'x' * 99)], None).replace(b'xxx', b'xyx', 1)
        run = bytearray(seven([('a', b'tables' * 5000)]))
        run[60] ^= 1
        for data, listed in ((zip_raw([{'name': b'a', 'data': b'x' * 99, 'crc': 1}]), True), (bytes(packed), True), (stored, False), (bytes(run), False)):
            path = self.file(data)
            rows, end = self.list(path)   # a 7z whose start is damaged is refused at once
            self.assertEqual((rows is not None, end[:2]), (True, ['ok']) if listed else (False, ['no', 'damaged']))
            self.assertEqual(self.unpack(path, [(0, 'a')])[0][:2], ['no', 'damaged'])

    def test_a_stored_file_of_a_rar_is_not_checked(self):
        """libarchive 3.8.12 reads the CRC of a file that is stored as it is and never compares it (a compressed file's it
        does), so such damage goes unseen here and in Setup. When this fails, a newer one compares it, and the archives
        belong in test_a_damaged_file."""
        for make in (rar4, rar5):
            path = self.file(make([('a', b'x' * 99)]).replace(b'xxx', b'xyx', 1))
            self.assertEqual(self.unpack(path, [(0, 'a')])[0], ['ok'])

    def test_targets_are_checked_too(self):
        path = self.file(rar5([('a', b'x'), ('d', None)]))
        for picks in ([(0, '../a')], [(0, 'a/')], [(0, 'aux')], [(1, 'd')], [(7, 'b')], [(0, 'a'), (0, 'b')], []):
            self.assertEqual(self.unpack(path, picks), (['no', 'unsafe', picks[-1][1] if picks else ''], {}))

    def test_an_archive_that_changes(self):
        path = self.file(rar5([('a', b'x')]))
        self.assertEqual(self.unpack(path, [(0, 'a')], TOUCH='1')[0][:2], ['no', 'changed'])

    def test_a_reader_that_lies(self):
        """What a reader taken over by its archive might say: each is a plain error, and nothing it names is believed."""
        path = self.file(rar5([('a', b'x')]))
        for lie in ('nonsense', 'half', 'empty', 'reason', 'badname', 'device', 'size', 'count', 'flood', 'line', 'crash'):
            with self.subTest(lie):
                rows, end = self.list(path, XCX_ARCHIVE_FAULTS=lie)
                self.assertEqual((rows, end[:2]), (None, ['no', 'stopped']), end)
        self.assertEqual(self.list(path, XCX_ARCHIVE_FAULTS='hang', QUIET_MS='400')[1][:2], ['no', 'silent'])
        for lie, why in (('liar', 'stopped'), ('nonsense', 'stopped'), ('crash', 'stopped'), ('hang', 'silent')):
            end, got = self.unpack(path, [(0, 'a')], UNPACK_FAULT=lie, QUIET_MS='400')
            self.assertEqual((end[:2], got), (['no', why], {}), lie)

    def test_a_reader_that_does_not_read(self):
        """The request is larger than the pipe holds: it is still being sent when the player cancels, or the wait is over."""
        n = 1000
        path = self.file(rar5([(f'f{i}', b'') for i in range(n)]))
        picks = [(i, f'{i:04d}' + 'n' * 100) for i in range(n)]
        for env, why in ((dict(CANCEL_AFTER='8'), 'canceled'), (dict(QUIET_MS='1000'), 'silent')):
            t = time.monotonic()
            self.assertEqual(self.unpack(path, picks, UNPACK_FAULT='deaf', **env), (['no', why, ''], {}))
            self.assertLess(time.monotonic() - t, 8)
        self.assertEqual(self.unpack(path, picks)[0], ['ok'])

    def test_a_readers_text_is_cleaned(self):
        path = self.file(rar5([('a', b'x')]))
        self.assertEqual(self.list(path, XCX_ARCHIVE_FAULTS='control')[1], ['no', 'damaged', 'a?[31m?z?'])

    def reader(self, request):
        """What the reader says to a request, line by line."""
        p = subprocess.Popen([str(self.exe), '--mod-archive'], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=self.env)
        self.addCleanup(p.stdout.close)
        p.stdin.write(request.encode())
        p.stdin.flush()
        said = p.stdout.readlines()   # stdin stays open: closing it would be a cancel
        p.stdin.close()
        p.wait(10)
        return said

    def test_a_large_file_in_a_zip_is_no_silence(self):
        rng = random.Random(1)
        block = b''.join(rng.randbytes(700) + bytes(300) for _ in range(1000))
        path = self.dir / 'large.zip'
        with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED, compresslevel=1) as z:
            z.writestr('a', block * 150)   # over a second to unpack; Python's zlib-ng packs it as a single block
        said = self.reader(f'unpack\n{path}\n{self.out}\n{1 << 30}\n0\t{len(block) * 150}\ta\n\n')
        self.assertEqual(said[-1], b'D\t1\t%d\n' % (len(block) * 150))
        self.assertGreater(said.count(b'P\t0\n'), 2)   # one comes at the start, the others while the file is inflated

    def test_a_large_stored_file_is_no_silence(self):
        """Its checksum is over it all, from the disk, before anything is written."""
        path, n = self.dir / 'stored.zip', 700 << 20
        with zipfile.ZipFile(path, 'w', zipfile.ZIP_STORED) as z, z.open('a', 'w') as f:
            for _ in range(n >> 20):
                f.write(bytes(1 << 20))
        said = self.reader(f'unpack\n{path}\n{self.out}\n{1 << 30}\n0\t{n}\ta\n\n')
        self.assertEqual(said[-1], b'D\t1\t%d\n' % n)
        self.assertGreater(said.count(b'P\t0\n'), 2)

    def test_cancel(self):
        for make in (rar5, seven):
            path = self.file(make([('a', b'x')]))
            t = time.monotonic()
            self.assertEqual(self.list(path, XCX_ARCHIVE_FAULTS='hang', CANCEL_AFTER='2')[1][:2], ['no', 'canceled'])
            self.assertLess(time.monotonic() - t, 5)

    def test_cancel_in_the_middle_of_a_7z(self):
        """Not at a file's end: a 7z is one run, and the reader is deep in it."""
        path = self.file(seven([('a', bytes(500 << 20)), ('b', b'x')]))
        t = time.monotonic()
        end, _ = self.unpack(path, [(1, 'b')], CANCEL_AFTER='1')
        self.assertEqual(end[:2], ['no', 'canceled'])
        self.assertLess(time.monotonic() - t, 5)


class DamagedTest(unittest.TestCase):
    """Copies of good archives with bytes flipped or the end cut off: each ends in an answer, never in a crash or a file
    outside the folder. The reader is started as the game starts it, once to list and once to unpack."""

    def test_damaged_copies(self):
        count = int(os.environ.get('XCX_ARCHIVE_DAMAGED', '400'))
        checked = build('mod_archive_asan', checker=True)
        exe, env = checked or build('mod_archive')
        env = dict(env, XCX_ARCHIVE_FAULTS='0', ASAN_OPTIONS='abort_on_error=0:exitcode=99:detect_leaks=0:allocator_may_return_null=1')
        print(f'{count} copies, {"with" if checked else "WITHOUT"} the address checker')
        if checked:   # it does see a write past the end
            r = subprocess.run([str(exe), 'overrun', '20000'], capture_output=True, text=True, env=dict(env, XCX_ARCHIVE_FAULTS='1'))
            self.assertEqual(r.stdout.split()[:2], [str(STOPPED), '99'], r.stdout)
        rng = random.Random(20261223)
        with tempfile.TemporaryDirectory(prefix='xcx-damaged-') as tmp:
            tmp = Path(tmp)
            text = bytes(rng.choice(b'abcdef \n') for _ in range(20000))
            files = [('mod', None), ('mod/bdat/a.bdat', text), ('mod/bdat/b.bdat', b'z' * 9000), ('mod/readme.txt', b'hi')]
            buf = io.BytesIO()
            with zipfile.ZipFile(buf, 'w', zipfile.ZIP_DEFLATED) as z:
                for name, data in files[1:]:
                    z.writestr(name, data)
            good = [buf.getvalue(), rar4(files), rar5(files), seven(files), seven(files, [{'id': lzma.FILTER_X86}, *LZMA2], 1)]
            good += [fixture(f'test_read_format_{n}.rar', tmp).read_bytes() for n in ('rar', 'rar5_compressed', 'rar5_unicode', 'rar5_stored')]
            good += [fixture(f'test_read_format_7zip_{n}.7z', tmp).read_bytes() for n in ('ppmd_bcj', 'bcj2_lzma2_1')]
            headers = {3, 4}   # the ones whose list of files is not packed

            def one(job):
                i, data = job
                path, out = tmp / f'{i}.bin', tmp / f'out{i}'
                path.write_bytes(data)
                out.mkdir()
                wants = ''.join(f'{k}\t{s}\tf{k}\n' for k, s in enumerate((20000, 9000, 2)))
                bad = []
                for ask in (f'list\n{path}\n\n', f'unpack\n{path}\n{out}\n1000000\n{wants}\n',
                            f'unpack\n{path}\n{out}\n1000000\n0\t1200\tg\n\n'):
                    p = subprocess.Popen([str(exe), '--mod-archive'], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
                    p.stdin.write(ask.encode())
                    p.stdin.flush()
                    say = p.stdout.read()   # stdin stays open: closing it would be a cancel
                    err = p.stderr.read()
                    p.stdin.close()
                    code = p.wait(60)
                    p.stdout.close()
                    p.stderr.close()
                    last = say.splitlines()[-1:] or [b'']
                    if code or last[0][:2] not in (b'D\t', b'X\t'):
                        bad.append((i, code, last, err[-3000:].decode('utf-8', 'replace')))
                if bad:
                    keep = ROOT / 'build' / 'test' / 'mod_archive_bad'
                    keep.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(path, keep / path.name)
                path.unlink()
                shutil.rmtree(out)
                return bad

            def copies():
                for i in range(count):
                    k = i % len(good)
                    if k in headers and rng.random() < 0.7:   # a checksum guards the list of files: damage behind a right one
                        packed, header = seven_open(good[k])
                        header = bytearray(header)
                        for _ in range(rng.choice((1, 1, 2, 4))):
                            at = rng.randrange(len(header))
                            header[at] = rng.choice((0, 0xFF, header[at] ^ 1 << rng.randrange(8), rng.randrange(256)))
                        yield i, seven_close(packed, bytes(header))
                        continue
                    data = bytearray(good[k])
                    if rng.random() < 0.25:
                        del data[rng.randrange(len(data)):]
                    for _ in range(rng.choice((1, 1, 2, 4, 16))):
                        if data:   # the headers more often than the packed bytes
                            at = rng.randrange(min(len(data), 200)) if rng.random() < 0.5 else rng.randrange(len(data))
                            data[at] = rng.choice((0, 0xFF, data[at] ^ 1 << rng.randrange(8), rng.randrange(256)))
                    yield i, bytes(data)
            with ThreadPoolExecutor(max_workers=8) as pool:
                bad = [b for r in pool.map(one, copies()) for b in r]
            self.assertFalse(bad, bad[:3])


if __name__ == '__main__':
    unittest.main()
