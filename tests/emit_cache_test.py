"""gen.py --emit-cache on a synthetic module: the cached output is byte-identical to a full lift, and only the chunks
whose inputs changed are emitted again. No game files: the module is a small uncompressed NSO built here.

    python tests/emit_cache_test.py -v

Needs numpy and lz4 (tools/requirements.txt).
"""
import json
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
GEN = ROOT / 'recomp' / 'gen.py'

FUNCS = 6                  # f1..f6, one chunk each (--chunk-fns 1)
FUNC_AT = 0x100            # f<k> starts at FUNC_AT + 0x40 * (k - 1): movz w0, #k; add w0, w0, #1; ...; ret
ADD1 = 0x11000400          # add w0, w0, #1
# Words the lifter rejects, in f6 before its ret: their messages make the manifest's unsupported census, whose order
# (Counter.most_common, ties in the order met) a cached run must keep.
UNSUPPORTED = [0xFFFFFFFF, 0x00000001, 0xE7FFFFFF, 0x0C000000, 0xD4A00001, 0x7F000000, 0xFE000000, 0x1E000000]


def func(k):
    return FUNC_AT + 0x40 * (k - 1)


def bl(at, target):
    return 0x94000000 | (((target - at) >> 2) & 0x3FFFFFF)


def nso():
    """An NSO with .text at 0 (a caller that bl's each function, then the functions), MOD0 in .rodata and an empty
    dynamic section in .data. Discovery finds the functions as bl targets."""
    text = bytearray(0x1000)
    words = {0: 0x14000002, 4: 0x1000}   # b over the MOD0 offset; the MOD0 offset
    for k in range(1, FUNCS + 1):
        at = 8 + 4 * (k - 1)
        words[at] = bl(at, func(k))
        words[func(k)] = 0x52800000 | (k << 5)                         # movz w0, #k
        words[func(k) + 4] = ADD1
        # f3 loops back to its start (b.ne f3), a back-edge a spin line can name; f6 holds the unsupported words
        body = UNSUPPORTED if k == FUNCS else [0x54000001 | ((-2 & 0x7FFFF) << 5)] if k == 3 else []
        for i, w in enumerate(body):
            words[func(k) + 8 + 4 * i] = w
        words[func(k) + 8 + 4 * len(body)] = 0xD65F03C0                # ret
    words[8 + 4 * FUNCS] = 0xD65F03C0
    for a, w in words.items():
        struct.pack_into('<I', text, a, w)
    rodata = bytearray(0x1000)
    end = 0x3000                                                       # image size: eh_frame_hdr out of range = none
    struct.pack_into('<4s6i', rodata, 0, b'MOD0', 0x2000 - 0x1000, end - 0x1000, end - 0x1000, end - 0x1000,
                     end - 0x1000, end - 0x1000)
    data = bytearray(0x1000)                                           # DT_NULL
    hdr = bytearray(0x100)
    hdr[0:4] = b'NSO0'
    for i, (seg, mem) in enumerate(((text, 0), (rodata, 0x1000), (data, 0x2000))):
        struct.pack_into('<III', hdr, 0x10 + 0x10 * i, 0x100 + 0x1000 * i, mem, len(seg))
        struct.pack_into('<I', hdr, 0x60 + 4 * i, len(seg))
    return bytes(hdr + text + rodata + data)


def patch_file(path, a_word=0x11000800, with_a=True, extra=()):
    """Set a patches f2, set b f4. Dropping set a renumbers set b."""
    lines = []
    if with_a:
        lines += ['set a XCX_TEST_A 0', f'site a main {func(2) + 4:x} {ADD1:08x} {a_word:08x}']
    lines += ['set b XCX_TEST_B 0', f'site b main {func(4) + 4:x} {ADD1:08x} 11000c00', *extra]
    path.write_text('\n'.join(lines) + '\n')
    return path


def lift(exefs, out, patches, *extra):
    r = subprocess.run([sys.executable, str(GEN), '--exefs', str(exefs), '--out', str(out), '--modules', 'main',
                        '--chunk-fns', '1', '--jobs', '2', '--patches', str(patches), *extra],
                       capture_output=True, text=True)
    if r.returncode:
        raise AssertionError(f'gen.py failed ({r.returncode}):\n{r.stderr}')
    m = re.search(r'emit cache: (\d+)/(\d+) chunks unchanged, emitting (\d+)', r.stderr)
    return int(m.group(3)) if m else None


def manifest(b):
    """manifest.json without what depends on the run or on what the folder held before (timings, how many files were
    rewritten or removed), as text: key order counts."""
    m = json.loads(b)
    m.pop('timings')
    m['stats'].pop('chunks_written')
    m['stats'].pop('stale_chunks_removed')
    for c in m['chunk_info']:
        c.pop('seconds')
    return json.dumps(m, indent=1)


def tree(d):
    out = {}
    for p in sorted(Path(d).rglob('*')):
        if p.is_file() and p.name != '.emit-cache.json':
            b = p.read_bytes()
            out[p.relative_to(d).as_posix()] = manifest(b) if p.name == 'manifest.json' else b
    return out


class IsolatedPython(unittest.TestCase):
    def test_gen_starts_without_the_scripts_folder_on_sys_path(self):
        # -I leaves recomp/ off sys.path, as the embeddable Python does: an import of one of its modules above gen.py's
        # sys.path lines stops it here, which a plain Python would not show
        r = subprocess.run([sys.executable, '-I', str(GEN), '--help'], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)


class EmitCacheTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix='emit-cache-'))
        self.exefs = self.tmp / 'exefs'
        self.exefs.mkdir()
        (self.exefs / 'main').write_bytes(nso())
        self.cached = self.tmp / 'cached'

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def check(self, name, patches, emitted, *extra):
        """A cached run into the same folder emits `emitted` chunks and matches a full lift into a new folder."""
        self.assertEqual(lift(self.exefs, self.cached, patches, '--emit-cache', *extra), emitted, name)
        ref = self.tmp / f'ref-{name}'
        self.assertIsNone(lift(self.exefs, ref, patches, *extra))
        want, got = tree(ref), tree(self.cached)
        self.assertEqual(sorted(want), sorted(got), name)
        for f in want:
            self.assertEqual(want[f], got[f], f'{name}: {f}')

    def test_cache(self):
        base = patch_file(self.tmp / 'base.txt')
        self.check('cold', base, FUNCS)
        self.assertEqual(len(list((self.cached / 'main').glob('main_*.c'))) - 1, FUNCS)   # plus main_table.c
        census = json.loads((self.cached / 'main' / 'manifest.json').read_text())['unsupported_census']
        self.assertGreaterEqual(len(census), 3, census)   # ties to keep in order
        self.check('unchanged', base, 0)
        self.check('site edited', patch_file(self.tmp / 'edit.txt', a_word=0x11001000), 1)
        self.check('set removed, the next renumbered', patch_file(self.tmp / 'drop.txt', with_a=False), 2)
        self.check('back', base, 2)
        self.check('spin wait added', patch_file(self.tmp / 'spin.txt', extra=[f'spin main {func(3):x} {func(3) + 8:x}']),
                   1)
        self.check('back from spin', base, 1)
        # a replacement that calls a new function start changes discovery: every chunk, and one more
        self.check('bl to a new start', patch_file(self.tmp / 'call.txt', a_word=bl(func(2) + 4, func(6) + 8)),
                   FUNCS + 1)
        self.check('back from call', base, FUNCS)
        self.check('emitter option', base, FUNCS, '--reg-locals', '0')

    def test_changed_file(self):
        """A chunk file that differs from what the cache recorded (edited, replaced) is emitted again."""
        base = patch_file(self.tmp / 'base.txt')
        self.check('cold', base, FUNCS)
        chunk = sorted((self.cached / 'main').glob('main_0*.c'))[0]
        chunk.write_text(chunk.read_text() + '// edited\n')
        self.check('one file edited', base, 1)
        chunk.unlink()
        self.check('one file deleted', base, 1)

    def test_call_directive_cache_and_include(self):
        """A @c: helper call re-emits only its chunk and only that chunk includes patch_math.h."""
        base = patch_file(self.tmp / 'base.txt')
        self.check('cold', base, FUNCS)
        for p in sorted((self.cached / 'main').glob('main_0*.c')):
            self.assertNotIn('#include "hooks.h"', p.read_text(), p.name)
        ema_p = self.tmp / 'ema.txt'
        ema_p.write_text('\n'.join([
            'set a XCX_TEST_A 0',
            f'site a main {func(2) + 4:x} {ADD1:08x} @c:s2=ema_keep(s2,p+0x4c) {ADD1:08x}',
            'set b XCX_TEST_B 0',
            f'site b main {func(4) + 4:x} {ADD1:08x} 11000c00',
        ]) + '\n')
        self.check('ema added', ema_p, 1)
        inc = [p.name for p in sorted((self.cached / 'main').glob('main_0*.c'))
               if '#include "patch_math.h"' in p.read_text()]
        self.assertEqual(len(inc), 1, inc)
        txt = (self.cached / 'main' / inc[0]).read_text()
        self.assertIn('FP_SETS(2, rt_ema_keep(VSF32(2), rt_patch_load_f32(', txt)
        self.assertIn('const unsigned VMASK = 0x4u;', txt)   # s2 stays in V-locals
        self.check('ema unchanged', ema_p, 0)
        self.check('ema removed', base, 1)
        inc_after = [p.name for p in sorted((self.cached / 'main').glob('main_0*.c'))
                     if '#include "patch_math.h"' in p.read_text()]
        self.assertEqual(inc_after, [])

    def test_hooks_header_only_when_needed(self):
        """chunk_text emits #include "hooks.h" for every hooks.h-backed emission path and omits it otherwise."""
        from types import SimpleNamespace
        sys.path.insert(0, str(ROOT / 'recomp'))
        import gen
        import regions
        import mod_menu
        import battle_results
        import battle_spoils
        import field
        import battle_music
        import file_cancel
        import load_menu
        import tutorials
        import dev_warp
        import render_lists
        import layout_files
        import session_test
        import coop_hooks
        import native_ui
        from lifter import Insn

        base = 0x7000000000

        class StubMod:
            name, hi = 'main', base + 0x2000000
            nso = SimpleNamespace(build_id='0' * 40)

            def __init__(self):
                self.base = base
                self.insns = {}

            def lift(self, addr):
                return self.insns.get(addr, Insn('ret'))

        stub = StubMod()
        e = gen.Emitter(stub, set())
        plain = gen.chunk_text('main', 0, e, [(base, base + 4)])
        self.assertNotIn('#include "hooks.h"', plain)

        # A per-feature-header hook (not hooks.h) omits #include "hooks.h".
        orig_regions = regions.entry
        try:
            e.regions = True
            regions.entry = lambda m, a: 'region_set_current(c);' if a == base else ''
            feat = gen.chunk_text('main', 0, e, [(base, base + 4)])
            self.assertIn('#include "regions.h"', feat)
            self.assertNotIn('#include "hooks.h"', feat)
        finally:
            e.regions = False
            regions.entry = orig_regions

        # All 13 hooks.h-backed entry hook modules.
        entry_mods = (battle_results, battle_spoils, field, battle_music, file_cancel, load_menu,
                      tutorials, dev_warp, render_lists, layout_files, session_test, coop_hooks, native_ui)
        for hm in entry_mods:
            with self.subTest(module=hm.__name__):
                table = hm.ENTRIES if hm is native_ui else hm.HOOKS
                off = next(iter(table))
                addr = base + off
                setattr(e, hm.__name__, True)
                try:
                    hooked = gen.chunk_text('main', 0, e, [(addr, addr + 4)])
                    self.assertIn('#include "hooks.h"', hooked)
                    self.assertIn(hm.entry(stub, addr), hooked)
                finally:
                    setattr(e, hm.__name__, False)
                after = gen.chunk_text('main', 1, e, [(base, base + 4)])
                self.assertNotIn('#include "hooks.h"', after)

        # coop_hooks.call BL replacement.
        call_addr = base + coop_hooks.UPDATE_CALL
        tgt = base + coop_hooks.UPDATE_TARGET
        e.starts.add(tgt)
        stub.insns = {call_addr: Insn('bl', target=tgt)}
        e.coop_hooks = True
        try:
            hooked = gen.chunk_text('main', 0, e, [(call_addr, call_addr + 8)])
            self.assertIn('#include "hooks.h"', hooked)
            self.assertIn('rt_coop_controller_update', hooked)
        finally:
            e.coop_hooks = False
            stub.insns.clear()
            e.starts.clear()

        # All 6 mod_menu_hook emission sites.
        e.mod_menu_hook = True
        try:
            for addr, sym in (
                (mod_menu.ROW_HANDLER, 'rt_mod_menu_row'),
                (min(mod_menu.LIFETIME), 'rt_mod_menu_invalidate'),
                (mod_menu.LABEL_ENTRY, 'rt_mod_menu_label'),
                (mod_menu.BUILD_LABEL, 'rt_mod_menu_message'),
                (mod_menu.INSTALL, 'rt_mod_menu_install'),
            ):
                with self.subTest(mod_menu=sym):
                    hooked = gen.chunk_text('main', 0, e, [(addr, addr + 4)])
                    self.assertIn('#include "hooks.h"', hooked)
                    self.assertIn(sym, hooked)
            with self.subTest(mod_menu='rt_mod_menu_select'):
                stub.insns = {a: Insn('op', code='') for a in range(mod_menu.ENTRY, mod_menu.SITE, 4)}
                hooked = gen.chunk_text('main', 0, e, [(mod_menu.ENTRY, mod_menu.SITE + 4)])
                self.assertIn('#include "hooks.h"', hooked)
                self.assertIn('rt_mod_menu_select', hooked)
        finally:
            stub.insns.clear()
            e.mod_menu_hook = False

        after = gen.chunk_text('main', 1, e, [(base, base + 4)])
        self.assertNotIn('#include "hooks.h"', after)


if __name__ == '__main__':
    unittest.main()
