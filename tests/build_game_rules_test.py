"""tools/build_game.py: no build rule puts a list of files on its command line.

Windows caps a command line at 32,767 characters. With --out outside the checkout every object is listed by its full
path, so a few hundred of them can pass that, and Ninja then fails with "CreateProcess: The parameter is incorrect". A
rule that takes many files reads them from a response file. The test writes the build.ninja of each kind
of build and looks at every rule used with more than one file. No compiler, Ninja or game files needed.
"""
import re
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import build_game  # noqa: E402


def rules(text):
    """{rule: {variable: value}} of a build.ninja."""
    out, rule = {}, None
    for line in text.splitlines():
        if line.startswith('rule '):
            rule = out.setdefault(line[5:], {})
        elif rule is not None and line.startswith('  '):
            key, _, value = line.strip().partition(' = ')
            rule[key] = value
        else:
            rule = None
    return out


def most_inputs(text):
    """{rule: the most files one of its build lines takes} (what follows | is a dependency, not in $in)."""
    out = {}
    for line in text.splitlines():
        m = re.match(r'build .*?[^$]: (\S+) (.*)', line)
        if m:
            files = re.split(r'(?<!\$) ', m[2].split(' | ')[0].strip())
            out[m[1]] = max(out.get(m[1], 0), len(files))
    return out


class ManyFilesGoThroughAResponseFile(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='xcx rules ')
        self.addCleanup(tmp.cleanup)
        self.out = Path(tmp.name)
        deps, build_game.DEPS = build_game.DEPS, self.out / 'deps'   # else the Vulkan Memory Allocator is looked up
        self.addCleanup(setattr, build_game, 'DEPS', deps)

    def check(self, rule, **kind):
        text, objs, _ = build_game.ninja_file(self.out / 'gen', self.out, {}, 1, **kind)
        known, used = rules(text), most_inputs(text)
        self.assertEqual(used[rule], sum(len(o) for o in objs.values()))
        for name, files in used.items():
            if files > 1 and name != 'phony':
                with self.subTest(rule=name, files=files):
                    self.assertNotRegex(known[name]['command'], r'\$(in\b|\{in\})')
                    self.assertIn('@$out.rsp', known[name]['command'])
                    self.assertEqual(known[name]['rspfile'], '$out.rsp')
                    self.assertEqual(known[name]['rspfile_content'], '$in_newline')

    def test_whole_build(self):
        self.check('link')

    def test_runtime_library(self):
        self.check('ar', make_lib=True)

    def test_build_on_a_runtime_library(self):
        self.check('link_lib', runtime_lib=self.out / build_game.LIB_NAME)


class LiftedLdScript(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='xcx lifted ')
        self.addCleanup(tmp.cleanup)
        self.out = Path(tmp.name)
        deps, build_game.DEPS = build_game.DEPS, self.out / 'deps'
        self.addCleanup(setattr, build_game, 'DEPS', deps)

    def test_lifted_ld_text_structure_and_escaping(self):
        path = self.out / 'SD, 1TB #1' / 'café|日本語' / '[a]&b@c%d<e>`f'
        text = build_game.lifted_ld_text({'main': ['a'], 'subsdk0': ['b']}, path)
        self.assertIn('.text.lifted : ALIGN(64)', text)
        self.assertIn('} INSERT AFTER .text;', text)
        self.assertIn('.text.hot : ALIGN(64)', text)
        self.assertIn('} INSERT BEFORE .text;', text)
        self.assertLess(text.index('.text.lifted'), text.index('.text.hot'))
        # Globs must stay unquoted; unsafe ASCII and multi-byte UTF-8 are replaced 1:1 per raw byte with '?'.
        self.assertNotIn('"', text)
        self.assertNotIn('#', text)
        self.assertNotIn('|', text)
        self.assertNotIn('runtime', text)
        expected_glob = ''.join(
            chr(b) if b in build_game.LD_GLOB_SAFE else '?'
            for b in __import__('os').fsencode(build_game.flag_path(path / 'obj'))
        )
        self.assertIn(f'    {expected_glob}/main/*.o(.text.hot .text.hot.*)', text)
        self.assertIn(f'    {expected_glob}/subsdk0/*.o(.text.*)', text)
        # Band order: hot -> warm -> unlikely -> catch-all, and main + subsdk0 in every band.
        lines = [l for l in text.splitlines() if f'{expected_glob}/main/*.o(' in l]
        self.assertEqual(len(lines), 4)
        self.assertIn('.text.hot', lines[0])
        self.assertIn('.text.unknown', lines[1])
        self.assertIn('.text.unlikely', lines[2])
        self.assertIn('(.text.*)', lines[3])

    def test_ninja_file_emits_lifted_ld_only_for_linux_module_links(self):
        win_orig = build_game.WIN
        self.addCleanup(setattr, build_game, 'WIN', win_orig)
        mods = {'main': [self.out / 'gen' / 'main' / 'main_0000.c']}
        build_game.WIN = False
        out_dir = self.out / 'with, comma'
        text, _, _ = build_game.ninja_file(self.out / 'gen', out_dir, mods, 1)
        ld = out_dir / 'lifted.ld'
        self.assertTrue(ld.is_file())
        self.assertIn(f'-T {build_game.cmd_path(ld)}', text)
        self.assertNotIn('-Wl,-T,', text)
        self.assertIn(f' | {build_game.ninja_path(ld)}', text)
        # write_if_changed leaves mtime alone when inputs match.
        mtime = ld.stat().st_mtime_ns
        build_game.ninja_file(self.out / 'gen', out_dir, mods, 1)
        self.assertEqual(ld.stat().st_mtime_ns, mtime)
        # runtime_lib (link_lib) keeps both runtime_lib and lifted.ld as implicit deps.
        rlib = self.out / build_game.LIB_NAME
        text_lib, _, _ = build_game.ninja_file(self.out / 'gen', out_dir, mods, 1, runtime_lib=rlib)
        self.assertIn(f' | {build_game.ninja_path(rlib)} {build_game.ninja_path(ld)}', text_lib)
        # Empty modules or make_lib omit lifted.ld.
        for label, kw in (('empty_dict', {'mods': {}}),
                          ('empty_lists', {'mods': {'main': []}}),
                          ('make_lib', {'mods': mods, 'make_lib': True})):
            with self.subTest(case=label):
                sub = self.out / label
                t, _, _ = build_game.ninja_file(self.out / 'gen', sub, kw['mods'], 1,
                                                make_lib=kw.get('make_lib', False))
                self.assertFalse((sub / 'lifted.ld').exists())
                self.assertNotIn('lifted.ld', t)
        # Windows never emits lifted.ld.
        build_game.WIN = True
        w_out = self.out / 'win'
        wt, _, _ = build_game.ninja_file(self.out / 'gen', w_out, mods, 1)
        self.assertFalse((w_out / 'lifted.ld').exists())
        self.assertNotIn('lifted.ld', wt)

    def test_ninja_file_tsan_flags_and_release_prefix(self):
        linux_link = ['-fuse-ld=lld', '-no-pie', '-Wl,-z,noexecstack', '-Wl,-z,keep-text-section-prefix',
                      "'-Wl,-rpath,$$ORIGIN'", '"-Wl,-Map=$builddir/xcx.map"']
        linux_libs = ['-lvulkan', '-lSDL3', '-lopus', '-lvpx', '-lzstd', '-l:libstdc++.a', '-lm', '-lpthread', '-ldl']
        win_orig = build_game.WIN
        link_orig = build_game.LINK_FLAGS
        libs_orig = build_game.LINK_LIBS
        if not win_orig:
            self.assertEqual(link_orig[:3], ['-fuse-ld=lld', '-no-pie', '-Wl,-z,noexecstack'])
        self.addCleanup(setattr, build_game, 'WIN', win_orig)
        self.addCleanup(setattr, build_game, 'LINK_FLAGS', link_orig)
        self.addCleanup(setattr, build_game, 'LINK_LIBS', libs_orig)
        build_game.WIN = False
        build_game.LINK_FLAGS = list(linux_link)
        build_game.LINK_LIBS = list(linux_libs)
        mods = {'main': [self.out / 'gen' / 'main' / 'main_0000.c']}
        out_dir = self.out / 'tsan'
        text, _, _ = build_game.ninja_file(self.out / 'gen', out_dir, mods, 1, tsan=True)
        lines = dict(l.split(' = ', 1) for l in text.splitlines() if ' = ' in l and not l.startswith('  '))
        gen_toks = lines['genflags'].split()
        rt_toks = lines['rtflags'].split()
        ld_toks = lines['ldflags'].split()
        lib_toks = lines['libs'].split()
        self.assertIn('-fPIE', gen_toks)
        self.assertNotIn('-fsanitize=thread', gen_toks)
        self.assertIn('-fsanitize=thread', rt_toks)
        self.assertIn('-O1', rt_toks)
        self.assertNotIn('-O2', rt_toks)
        self.assertIn('-fPIE', rt_toks)
        self.assertIn('-fno-omit-frame-pointer', rt_toks)
        self.assertIn('-DLUA_USE_POSIX', rt_toks)
        self.assertIn('-pie', ld_toks)
        self.assertNotIn('-no-pie', ld_toks)
        self.assertIn('-fsanitize=thread', ld_toks)
        self.assertIn('-lstdc++', lib_toks)
        self.assertNotIn('-l:libstdc++.a', lib_toks)
        self.assertTrue((out_dir / 'lifted.ld').is_file())
        self.assertIn(f'-T {build_game.cmd_path(out_dir / "lifted.ld")}', lines['ldflags'])
        self.assertEqual(build_game.LINK_FLAGS, linux_link)
        self.assertEqual(build_game.LINK_LIBS, linux_libs)

    def test_tsan_rejects_runtime_lib(self):
        win_orig = build_game.WIN
        self.addCleanup(setattr, build_game, 'WIN', win_orig)
        build_game.WIN = False
        rlib = self.out / build_game.LIB_NAME
        with mock.patch.object(sys, 'argv', ['build_game.py', '--tsan', '--runtime-lib', str(rlib)]):
            with self.assertRaises(SystemExit) as cm:
                build_game.main()
        self.assertIn('--runtime-lib', str(cm.exception))
        with self.assertRaises(ValueError):
            build_game.ninja_file(self.out / 'gen', self.out / 'tsan-lib', {}, 1, runtime_lib=rlib, tsan=True)

    def test_tsan_rejects_make_runtime_lib(self):
        win_orig = build_game.WIN
        self.addCleanup(setattr, build_game, 'WIN', win_orig)
        build_game.WIN = False
        with mock.patch.object(sys, 'argv', ['build_game.py', '--tsan', '--make-runtime-lib']):
            with self.assertRaises(SystemExit) as cm:
                build_game.main()
        self.assertIn('--make-runtime-lib', str(cm.exception))
        with self.assertRaises(ValueError):
            build_game.ninja_file(self.out / 'gen', self.out / 'tsan-make-lib', {}, 1, make_lib=True, tsan=True)


def profile(records, version=14):
    """An indexed .profdata with {name: (counters, bytes after them)}, all in one bucket of its hash table."""
    body = struct.pack('<H', len(records))
    for name, (counts, tail) in records.items():
        data = struct.pack(f'<{2 + len(counts)}Q', 1, len(counts), *counts) + bytes(tail)
        body += struct.pack('<3Q', 0, len(name), len(data)) + name.encode() + data
    head = struct.pack('<8s4Q', b'\xfflprofi\x81', version, 0, 0, 40 + len(body))
    return head + body + struct.pack('<4Q', 2, len(records), 0, 40)


def fn(addr, *calls, static=False):
    """A generated function; static: with the fb_ part of an unresolved computed br."""
    body = ''.join(f'    c->x[30] = 0x1ull; f_{a}(c);\n' for a in calls)
    # a blank line inside a body, as the V-locals write it
    text = f'void f_{addr}(Cpu *c_) {{ Cpu *const c = rt_cpu_rebase(c_);\n{body}\n    return;\n}}\n'
    if static:
        text = (f'static void fb_{addr}(Cpu *c);\n' + text +
                f'static void fb_{addr}(Cpu *c_) {{ Cpu *const c = rt_cpu_rebase(c_);\n    return;\n}}\n')
    return text


HEAD = '// marker\n#include "cpu.h"\n\nvoid f_a0(Cpu *c);\nvoid f_b0(Cpu *c);\n\n'


class ProfileSplit(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='xcx split ')
        self.addCleanup(tmp.cleanup)
        self.out = Path(tmp.name)
        for name, value in (('DEPS', self.out / 'deps'), ('PGO_INPUT', None), ('GEN_FLAGS', list(build_game.GEN_FLAGS)),
                            ('RT_FLAGS', list(build_game.RT_FLAGS)), ('COLD_FLAGS', [])):
            self.addCleanup(setattr, build_game, name, getattr(build_game, name))
            setattr(build_game, name, value)

    def test_reads_the_highest_count_of_each_name(self):
        plain = build_game.PROFILE_TAIL
        self.assertEqual(build_game.profile_counts(profile({
            'f_a0': ([0, 7, 3], plain), 'f_b0': ([0, 0], plain), 'main_0000.c;fb_c0': ([5], plain),
            'f_d0': ([0], plain + 32)})),   # more data, maybe a second record that ran: not taken for unused
            {'f_a0': 7, 'f_b0': 0, 'main_0000.c;fb_c0': 5, 'f_d0': 1})

    def test_reads_the_shipped_profile(self):
        import lzma
        for path in sorted((ROOT / 'tools' / 'data' / 'pgo').glob('*.profdata.xz')):
            counts = build_game.profile_counts(lzma.decompress(path.read_bytes()))
            ran = sum(1 for k, v in counts.items() if k.startswith('f_') and v)
            self.assertGreater(ran, 1000)
            self.assertGreater(len(counts), 2 * ran)

    def test_parts_hold_every_function_once_and_hot_keeps_its_callees(self):
        fns = {'a0': fn('a0', 'b0'), 'b0': fn('b0', 'c0'), 'c0': fn('c0'), 'd0': fn('d0', 'a0'),
               'e0': fn('e0', static=True), 'f0': fn('f0', static=True), 'aa': fn('aa')}
        text = HEAD + '\n\n'.join(fns.values()) + '\n'
        counts = {f'f_{a}': 0 for a in fns} | {'f_a0': 9, 'main_0000.c;fb_e0': 4, 'main_0000.c;fb_f0': 0}
        del counts['f_aa']   # unknown to the profile
        hot, cold = (p.decode() for p in build_game.split_text(text.encode(), 'main_0000.c', counts))
        for part, inside in ((hot, 'a0 b0 c0 e0 aa'), (cold, 'd0 f0')):
            self.assertTrue(part.startswith(HEAD))
            for a, body in fns.items():
                with self.subTest(function=a, part=inside):
                    self.assertEqual(part.count(body), int(a in inside.split()))
        self.assertEqual(len(hot) + len(cold), len(text) + len(HEAD))

    def test_a_chunk_of_one_kind_makes_one_part(self):
        text = (HEAD + fn('a0')).encode()
        self.assertEqual(build_game.split_text(text, 'm.c', {'f_a0': 0}), (b'', text))
        self.assertEqual(build_game.split_text(text, 'm.c', {'f_a0': 1}), (text, b''))
        self.assertEqual(build_game.split_text(b'int x;\n', 'm.c', {}), (b'int x;\n', b''))

    def build(self, data):
        """(the split modules, build.ninja) of a two-function chunk built with the profile data."""
        d = self.out / 'gen' / 'main'
        d.mkdir(parents=True, exist_ok=True)
        (d / 'main_0000.c').write_bytes((HEAD + fn('a0') + fn('b0')).encode())
        (d / 'main_table.c').write_bytes(b'int t;\n')
        prof = self.out / 'p.profdata'
        prof.write_bytes(data)
        build_game.set_pgo(prof, self.out)
        mods = build_game.split_chunks({'main': [d / 'main_0000.c', d / 'main_table.c']}, self.out, prof)
        return mods, build_game.ninja_file(self.out / 'gen', self.out, mods, 1, runtime_lib=self.out / 'lib.a')[0]

    def test_cold_part_builds_without_the_profile_and_links_after_the_hot(self):
        tail = build_game.PROFILE_TAIL
        mods, text = self.build(profile({'f_a0': ([1], tail), 'f_b0': ([0], tail)}))
        self.assertEqual([p.relative_to(self.out).as_posix() for p in mods['main']],
                         ['split/main/main_0000.c', 'split/main/cold/main_0000.c', 'gen/main/main_table.c'])
        lines = text.splitlines()
        hot = next(l for l in lines if l.startswith('genflags = '))
        cold = next(l for l in lines if l.startswith('coldflags = '))
        self.assertIn(' -O2 ', hot)
        self.assertIn('-fprofile-use=', hot)
        self.assertIn(' -O1 ', cold)
        self.assertNotIn('profile', cold)
        edges = {l.split(': ')[1].split()[0]: l for l in lines if 'main_0000' in l and ': cc_' in l}
        self.assertEqual(set(edges), {'cc_gen', 'cc_cold'})
        self.assertIn('main_0000.cold.o', edges['cc_cold'])
        self.assertNotIn('p.profdata', edges['cc_cold'])
        self.assertIn('p.profdata', edges['cc_gen'])
        link = next(l for l in lines if ': link_lib ' in l)
        self.assertLess(link.index('main_table.o'), link.index('main_0000.cold.o'))
        self.assertLess(link.index('main_0000.cold.o'), link.index('obj/runtime/'))   # ap_init's range of lifted code
        # an unchanged part keeps its time, so Ninja keeps its object
        before = mods['main'][0].stat().st_mtime_ns
        build_game.split_chunks({'main': [self.out / 'gen' / 'main' / 'main_0000.c']}, self.out, self.out / 'p.profdata')
        self.assertEqual(mods['main'][0].stat().st_mtime_ns, before)

    def test_an_unknown_profile_compiles_whole_chunks_with_it(self):
        good = profile({'f_a0': ([1], 24), 'f_b0': ([0], 24)})
        for name, data in (('no profile', b'x' * 100), ('cut short', good[:60]), ('empty', b'')):
            with self.subTest(name):
                mods, text = self.build(data)
                self.assertEqual([p.name for p in mods['main']], ['main_0000.c', 'main_table.c'])
                self.assertNotIn('split', mods['main'][0].parts)
                self.assertNotIn('cc_cold', text)
                build_game.GEN_FLAGS[build_game.GEN_FLAGS.index('-O2')] = '-O1'   # set_pgo runs once per build


if __name__ == '__main__':
    unittest.main()
