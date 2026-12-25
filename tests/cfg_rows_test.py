"""The settings rows (runtime/cfg_rows/*.inc) against each other and against the code that reads them. No game files.

- Every line of a row file is a row or a comment, and no key has two rows (in one file or across two).
- Every key the runtime reads through the settings functions has the row it needs: a CFG_ROW for cfg_value, cfg_int,
  cfg_double, cfg_bool, cfg_meta and the menu's row helpers (without one cfg_value stops the game: "has no row in the
  settings table"), any row for cfg_get, cfg_is_set, cfg_from_env and cfg_set (without one an xcx.ini line of the key
  is logged as unknown), and the same for a helper that passes its first argument on to one of them (the menu's
  opt_ rows, file-local wrappers), found from its definition. Found as a literal "XCX_NAME" first argument in
  runtime/ and runtime/ui/ sources; a key passed through a variable is not seen. A function that takes such a literal
  but passes it to nothing the test can see fails it.
- With clang (MSYS2 UCRT64, or XCX_CLANG=<path>; XCX_REQUIRE_CLANG=1 makes a missing one a failure, as on CI):
  runtime/cfg.c's table, built from the rows by tests/cfg_rows_dump.c, holds exactly the rows the files list.

    python tests/cfg_rows_test.py
"""
import os
import re
import shutil
import subprocess
import sys
import unittest
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import cfg_rows  # noqa: E402

# The settings functions (runtime/cfg.h), by what the key needs. A helper whose first parameter is a const char * that it
# passes on to one of these (opt_toggle, flight.c env_u, menu.cpp row_sizes, ...) is found from its definition and
# needs what the function it passes the name to needs (wrappers()).
NEEDS_ROW = {'cfg_value', 'cfg_int', 'cfg_double', 'cfg_bool', 'cfg_meta', 'opt_focus_key'}   # opt_focus_key: the menu's cursor on a row
NEEDS_KEY = {'cfg_get', 'cfg_is_set', 'cfg_from_env', 'cfg_set', 'test_key_set', 'test_key'}   # test keys: the gate's list is their rows (test_hooks.c)
# Functions that take an XCX_ name but bypass the settings: the process environment only (child processes, probes).
ENV_ONLY = {'getenv', 'plat_getenv', 'plat_setenv', 'setenv', 'putenv', '_putenv'}
# cfg.c is the table's own code; cfg_probe.c tests it, names without rows included.
SKIP = {'cfg.c', 'cfg_probe.c'}
CALL = re.compile(r'\b([A-Za-z_][A-Za-z0-9_]*)\s*\(\s*"XCX_([A-Za-z0-9_]+)"')
# a function definition whose first parameter is a const char *: its name, the parameter, the body up to the closing
# brace in column 0
DEFINITION = re.compile(r'^[A-Za-z_][^;(){}=]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*\(\s*const\s+char\s*\*\s*([A-Za-z_][A-Za-z0-9_]*)'
                        r'[^;{]*\)\s*(?:const\s*)?\{(.*?)^\}', re.M | re.S)


def sources():
    rt = ROOT / 'runtime'
    for p in sorted([*rt.glob('*.c'), *rt.glob('*.cpp'), *rt.glob('*.h'), *rt.glob('*.inc'),
                     *(rt / 'ui').glob('*.cpp'), *(rt / 'ui').glob('*.h'), *(rt / 'platform').glob('*.c')]):
        if p.name not in SKIP:
            yield p


def wrappers():
    """{function: 'row' | 'key' | 'env'} for the settings functions and every helper that passes its first parameter on
    to one of them, through any number of helpers."""
    need = {**{f: 'row' for f in NEEDS_ROW}, **{f: 'key' for f in NEEDS_KEY}, **{f: 'env' for f in ENV_ONLY}}
    defs = []
    for p in sources():
        for m in DEFINITION.finditer(p.read_text(encoding='utf-8', errors='replace')):
            if m.group(1) not in need:
                defs.append((m.group(1), m.group(2), m.group(3)))
    rank = {'env': 0, 'key': 1, 'row': 2}
    changed = True
    while changed:
        changed = False
        for fn, param, body in defs:
            passed = re.findall(r'\b([A-Za-z_][A-Za-z0-9_]*)\s*\(\s*' + re.escape(param) + r'\b\s*[,)]', body)
            got = [need[g] for g in passed if g in need]
            if got:
                best = max(got, key=rank.get)
                if rank[best] > rank.get(need.get(fn), -1):
                    need[fn] = best
                    changed = True
    return need


def reads():
    """[(file:line, function, KEY)] for every call with a literal "XCX_..." first argument."""
    out = []
    for p in sources():
        text = p.read_text(encoding='utf-8', errors='replace')
        for m in CALL.finditer(text):
            line = text.count('\n', 0, m.start()) + 1
            out.append((f'{p.relative_to(ROOT).as_posix()}:{line}', m.group(1), m.group(2).upper()))
    return out


def clang():
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


class CfgRows(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.rows = cfg_rows.rows()   # a malformed line raises here, naming the file and line

    def test_rows_exist(self):
        self.assertGreater(len(self.rows), 100)

    def test_each_key_has_one_row(self):
        where = defaultdict(list)
        for f, n, _, key, *_ in self.rows:
            where[key].append(f'{f}:{n}')
        twice = {k: v for k, v in where.items() if len(v) > 1}
        self.assertEqual(twice, {}, 'keys with more than one row:\n  ' +
                         '\n  '.join(f'{k}: {", ".join(v)}' for k, v in sorted(twice.items())))

    def test_reads_have_rows(self):
        kinds = {key: kind for _, _, kind, key, *_ in self.rows}
        need = wrappers()
        unknown, no_row, no_menu_row = [], [], []
        for at, fn, key in reads():
            what = need.get(fn)
            if what == 'env':
                continue
            if what is None:
                unknown.append(f'{at}: {fn}("XCX_{key}")')
            elif key not in kinds:
                no_row.append(f'{at}: {fn}("XCX_{key}")')
            elif what == 'row' and kinds[key] != 'ROW':
                no_menu_row.append(f'{at}: {fn}("XCX_{key}") has only a CFG_{kinds[key]}')
        self.assertEqual(unknown, [], 'functions that take an XCX_ name but pass it to no settings function this test '
                         'can see (list a new one in NEEDS_ROW, NEEDS_KEY or ENV_ONLY in tests/cfg_rows_test.py):\n  '
                         + '\n  '.join(unknown))
        self.assertEqual(no_row, [], 'keys read with no row in runtime/cfg_rows/ (add one, README.md there):\n  '
                         + '\n  '.join(no_row))
        self.assertEqual(no_menu_row, [], 'keys read through a default (cfg_value and friends, a menu row) that need '
                         'a CFG_ROW (cfg_value stops the game without one):\n  ' + '\n  '.join(no_menu_row))

    def test_the_scan_sees_reads(self):
        # a guard against a scan that silently finds nothing (a renamed function, a changed call style)
        found = {fn for _, fn, _ in reads()}
        for fn in ('cfg_get', 'cfg_value', 'cfg_bool', 'opt_toggle', 'opt_choice'):
            self.assertIn(fn, found)
        need = wrappers()
        for fn, what in (('opt_toggle', 'row'), ('opt_slider', 'row'), ('opt_choice_list', 'row'), ('dead_row', 'row'),
                         ('env_u', 'key'), ('env_zero', 'key')):
            self.assertEqual(need.get(fn), what, fn)

    def test_reset_all_has_no_row_cap(self):
        # The menu's Reset all walks cfg_meta_at; a fixed-size key array (or a loop bound) would silently leave out
        # every row past its size once the table grows.
        text = (ROOT / 'runtime' / 'ui' / 'menu.cpp').read_text(encoding='utf-8', errors='replace')
        m = re.search(r'^static void reset_all\(void\) \{(.*?)^\}', text, re.M | re.S)
        self.assertTrue(m, 'reset_all not found in runtime/ui/menu.cpp')
        body = m.group(1)
        self.assertIn('cfg_meta_at', body)
        self.assertIsNone(re.search(r'\[\s*\d+\s*\]', body), 'reset_all copies keys into a fixed-size array')
        self.assertIsNone(re.search(r'[<>]=?\s*\d+\b', body), 'reset_all stops its walk at a fixed row count')

    def test_cfg_c_builds_the_listed_rows(self):
        cc = clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):   # CI: a skip would be a pass that tested nothing
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')
        work = ROOT / 'build' / 'test' / 'cfg_rows'
        gen = work / 'gen'
        cfg_rows.write_list(gen)
        exe = work / ('cfg_rows_dump.exe' if os.name == 'nt' else 'cfg_rows_dump')
        env = dict(os.environ)
        if os.name == 'nt':
            env['PATH'] = str(Path(cc).parent) + os.pathsep + env.get('PATH', '')
        cfg_c = (ROOT / 'runtime' / 'cfg.c').as_posix()
        # -Wno-bitwise-instead-of-logical: Ubuntu's clang warns on runtime/simd_fp.h (macro FOK, through host.h)
        subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-bitwise-instead-of-logical',
                        '-Wno-unknown-warning-option', '-I', str(ROOT / 'runtime'), '-I', str(gen),
                        f'-DCFG_C="{cfg_c}"', str(ROOT / 'tests' / 'cfg_rows_dump.c'), '-o', str(exe)],
                       check=True, env=env)
        table = subprocess.run([str(exe), 'table'], capture_output=True, text=True, check=True, env=env).stdout
        want = sorted(
            '\t'.join([key, section or '-', default if kind == 'ROW' else '-',
                       (values or '-') if kind == 'ROW' else '-', ('live' if live else 'restart') if kind == 'ROW' else '-'])
            for _, _, kind, key, section, default, values, live in self.rows)
        self.assertEqual(table.splitlines(), want)
        walk = subprocess.run([str(exe), 'walk'], capture_output=True, text=True, check=True, env=env).stdout
        self.assertEqual(walk.splitlines(), [key for _, _, kind, key, *_ in self.rows if kind == 'ROW'])


if __name__ == '__main__':
    unittest.main()
