"""runtime/bdat_merge.c on made-up BDAT files, one case per rule of docs/bdat-merge.md: cells and priority, opaque
changes, rows matched by key and renamed keys, row layouts, removed rows put back or not, references, unique keys,
tables without unique keys, files that can't be merged, and the writer's round trip. No game data: the tables are
written here.

    python tests/bdat_merge_test.py        (needs clang: MSYS2 UCRT64, or XCX_CLANG=<path to clang>)

With XCX_BDAT_FILES=<a.bdat;b.bdat;...> it also checks that the writer rebuilds every table of those files (mods'
copies of bdat/common.bdat, for example) byte for byte. With XCX_BDAT_MERGE_PY=<script> the merge cases run on a
script with tests/bdat_merge_check.c's command line instead (another implementation of the rules, to compare).
"""
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))
from bdat_fixture import Table, write_table, write_file, read_file  # noqa: E402


def clang():
    # XCX_CLANG may be a path or a name on PATH (CI's Linux job gives just 'clang')
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


COLS = [(0x11111111, 9), (0x22222222, 1), (0x33333333, 5), (0x44444444, 8), (0x55555555, 7), (0x66666666, 13)]
REF_COLS = [(0x77777771, 9), (0x77777772, 9), (0x77777773, 1)]   # column 1 refers to rows of table 0 by key


def make_rows(n, seed):
    return [(0x1000 * (seed + 1) + r, r & 0xff, -r, r / 2, b'name%d' % (r % 3) if r % 4 else b'', r * 7)
            for r in range(n)]


def game():
    """0, 1: keyed; 2: keyed, base id 10; 3: keyed, three columns; 4: duplicate keys (matched by row number);
    5: keyed, column 1 refers to table 0's keys."""
    return [Table(0xA0000001, COLS, make_rows(8, 0), debug=True, extra=0x12345678),
            Table(0xA0000002, COLS, make_rows(6, 1), debug=True, extra=0x9abcdef0),
            Table(0xA0000003, [(0x77777777, 9), (0x88888888, 2)], [(0x5000 + r, r) for r in range(5)], base=10,
                  debug=True),
            Table(0xA0000004, COLS[:3], [(0x6000 + r, r, r) for r in range(4)], debug=True),
            Table(0xA0000005, COLS[:3], [(0x6100 + r // 2, r, r) for r in range(6)], debug=True),
            Table(0xA0000006, REF_COLS, [(0x7000 + r, 0x1000 + r, r) for r in range(3)], debug=True)]


def mod_of(tables):
    """A mod tool's copy: the same tables without the debug block and with the kept word cleared."""
    out = []
    for t in tables:
        c = t.copy()
        c.debug, c.extra = False, 0
        out.append(c)
    return out


def edit(t, r, c, v):
    row = list(t.rows[r])
    row[c] = v
    t.rows[r] = tuple(row)


def keys(t):
    return [r[0] for r in t.rows]


def engine():
    """('c', clang), ('py', a script with the same command line), or None."""
    py = os.environ.get('XCX_BDAT_MERGE_PY')
    if py:
        return 'py', py
    return ('c', clang()) if clang() else None




def mm3(d):
    """murmur3 (32 bits, seed 0): bdat-toolset's hash of plain names."""
    c1, c2, h, n, M = 0xcc9e2d51, 0x1b873593, 0, len(d), 0xffffffff
    rot = lambda x, k: ((x << k) | (x >> (32 - k))) & M
    for i in range(0, n - n % 4, 4):
        k = rot(struct.unpack_from('<I', d, i)[0] * c1 & M, 15) * c2 & M
        h = (rot(h ^ k, 13) * 5 + 0xe6546b64) & M
    k = 0
    for j, b in enumerate(d[n - n % 4:]):
        k |= b << (8 * j)
    if n % 4:
        h ^= rot(k * c1 & M, 15) * c2 & M
    h ^= n
    h ^= h >> 16
    h = h * 0x85ebca6b & M
    h ^= h >> 13
    h = h * 0xc2b2ae35 & M
    return h ^ (h >> 16)


PLAIN = {mm3(s.encode()): s for s in ('Id', 'Count', 'FirstRow', 'T0')}   # made-up names and their hashes


def named(tables):
    """The made-up game with table 0, its first two columns and its first row's key named by PLAIN's hashes."""
    t = tables[0]
    t.name = mm3(b'T0')
    t.cols = [(mm3(b'Id'), t.cols[0][1]), (mm3(b'Count'), t.cols[1][1])] + t.cols[2:]
    t.rows[0] = (mm3(b'FirstRow'),) + tuple(t.rows[0][1:])
    tables[3].name = mm3(b'DEADBEEF')   # a plain name that is 8 hex digits: not a table's hash, so its murmur3
    return tables


# bdat-toolset names a table known only by its hash with the 8 hex digits, no brackets (toolset/src/convert/schema.rs,
# AsFileName for Label); the reader also takes <8 hex digits>.
HASH_STEM = '%08X'


def to_json(t, plain=False):
    """Table t as bdat-toolset writes it with -f json; plain: the names and hash cells PLAIN knows as plain text."""
    import json as _json
    name = lambda h: PLAIN[h] if plain and h in PLAIN else '<%08X>' % h
    cols = [name(h) for h, _ in t.cols]
    rows = []
    for i, r in enumerate(t.rows):
        row = {'$id': t.base + i}
        for n, (_, ty), v in zip(cols, t.cols, r):
            row[n] = name(v) if ty == 9 else v.decode('utf-8') if ty in (7, 11) else v
        rows.append(row)
    return _json.dumps({'schema': [{'name': n, 'type': ty} for n, (_, ty) in zip(cols, t.cols)], 'rows': rows},
                       indent=2)


@unittest.skipUnless(engine(), 'needs clang (MSYS2 UCRT64, or XCX_CLANG)')
class BdatMerge(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.dir = Path(cls.tmp.name)
        kind, path = engine()
        if kind == 'py':
            cls.cmd = [sys.executable, path]
            return
        exe = cls.dir / ('bdat_merge_check' + ('.exe' if os.name == 'nt' else ''))
        rt = ROOT / 'runtime'
        subprocess.run([path, '-O1', '-Wall', '-Werror', f'-I{rt}', str(ROOT / 'tests/bdat_merge_check.c'),
                        str(rt / 'bdat_merge.c'), str(rt / 'gimk_merge.c'), '-o', str(exe)], check=True)
        cls.cmd = [str(exe)]

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def put(self, name, data):
        p = self.dir / name
        p.write_bytes(data)
        return str(p)

    def merge(self, base, *mods, expect=0):
        """mods: (name, tables or bytes) highest priority first. Returns (tables, notes, summary)."""
        args = self.cmd + ['merge', self.put('game.bdat', write_file(base)), str(self.dir / 'out.bdat')]
        for name, tables in mods:
            data = tables if isinstance(tables, bytes) else write_file(tables)
            args.append('%s=%s' % (name, self.put(name + '.bdat', data)))
        r = subprocess.run(args, capture_output=True, text=True)
        self.assertEqual(r.returncode, expect, r.stdout + r.stderr)
        lines = r.stdout.splitlines()
        notes = [x[5:] for x in lines if x.startswith('note ')]
        if expect:
            return None, notes, lines
        summary = dict(kv.split('=', 1) for kv in next(x for x in lines if x.startswith('summary ')).split()[1:])
        summary = {k: v if k == 'file' else int(v) for k, v in summary.items()}
        return read_file((self.dir / 'out.bdat').read_bytes()), notes, summary

    def has(self, notes, *parts):
        self.assertTrue(any(all(p in n for p in parts) for n in notes), '%s not in %s' % (parts, notes))

    # ---- the writer

    def test_round_trip(self):
        if self.cmd[0] == sys.executable:
            self.skipTest('the C writer only')
        tables = mod_of(game())
        edit(tables[0], 2, 4, b'')
        path = self.put('rt.bdat', write_file(tables))
        out = subprocess.run(self.cmd + ['rewrite', path], capture_output=True, text=True, check=True).stdout
        self.assertEqual(out.split()[-1], '0')

    def test_real_files_round_trip(self):
        files = [f for f in os.environ.get('XCX_BDAT_FILES', '').split(';') if f]
        if not files or self.cmd[0] == sys.executable:
            self.skipTest('XCX_BDAT_FILES not set (the C writer only)')
        out = subprocess.run(self.cmd + ['rewrite', *files], capture_output=True, text=True, check=True).stdout
        for line in out.splitlines():
            self.assertTrue(line.endswith(' 0'), line)

    # ---- cells and whole tables

    def test_cells_merge_and_the_top_mod_wins_a_clash(self):
        g = game()
        a, b = mod_of(g), mod_of(g)
        edit(a[0], 1, 2, 100)            # both set table 0 row 1 column 2
        edit(b[0], 1, 2, 200)
        edit(b[0], 2, 3, 9.5)            # only B
        edit(a[0], 3, 4, b'from a')      # only A, a string
        edit(b[0], 4, 4, b'name1')       # B reuses a string that is already there
        edit(b[0], 5, 1, 9)              # both set the same value: no clash
        edit(a[0], 5, 1, 9)
        for order, winner in (((('a', a), ('b', b)), 100), ((('b', b), ('a', a)), 200)):
            out, notes, s = self.merge(g, *order)
            t = out[0]
            self.assertEqual(t.rows[1][2], winner)
            self.assertEqual((t.rows[2][3], t.rows[3][4], t.rows[4][4], t.rows[5][1]), (9.5, b'from a', b'name1', 9))
            self.assertEqual(t.rows[6], g[0].rows[6])
            self.assertEqual((s['changed'], s['merged'], s['priority'], s['leftout'], s['caveat']), (1, 1, 1, 0, 0))
            self.has(notes, 'priority', "column 2: %s's value, not %s's" % (order[0][0], order[1][0]))
            self.assertEqual([x.rows for x in out[1:]], [x.rows for x in g[1:]])

    def test_tables_keep_their_bytes(self):
        g = game()
        a, b = mod_of(g), mod_of(g)
        edit(a[1], 0, 1, 7)
        del b[2].rows[4]                 # one mod only: any change is fine, its own table is used
        out, notes, s = self.merge(g, ('a', a), ('b', b))
        got = (self.dir / 'out.bdat').read_bytes()
        self.assertEqual((s['changed'], s['merged']), (2, 0))
        self.assertEqual((out[1].rows, out[2].rows), (a[1].rows, b[2].rows))
        for t in (g[0], g[3], a[1], b[2]):   # unchanged tables are the game's bytes, debug block included
            self.assertIn(write_table(t), got)
        self.assertNotIn(write_table(g[1]), got)

    def test_opaque_changes(self):
        for top in ('a', 'b'):
            with self.subTest(top=top):
                g = game()
                a, b = mod_of(g), mod_of(g)
                edit(a[1], 2, 2, 77)
                b[1].cols, b[1].rows = b[1].cols[:-1], [r[:-1] for r in b[1].rows]   # B drops a column
                order = (('a', a), ('b', b)) if top == 'a' else (('b', b), ('a', a))
                out, notes, s = self.merge(g, *order)
                if top == 'b':
                    self.assertEqual((out[1].cols, out[1].rows), (b[1].cols, b[1].rows))
                    self.assertEqual(s['whole'], 1)
                    self.has(notes, 'left out: a:', "b's whole table is (other columns)")
                else:
                    self.assertEqual((out[1].cols, out[1].rows), (a[1].cols, a[1].rows))
                    self.has(notes, 'left out: b:', 'other columns')
                self.assertEqual(s['leftout'], 1)

    # ---- rows

    def test_rows_added_by_several_mods(self):
        g = game()
        a, b = mod_of(g), mod_of(g)
        edit(a[0], 0, 1, 50)
        b[0].rows += [(0x9001, 1, 2, 3.0, b'new row', 4), (0x9002, 5, 6, 7.0, b'', 8)]
        out, notes, s = self.merge(g, ('a', a), ('b', b))
        self.assertEqual(out[0].rows, a[0].rows + b[0].rows[-2:])
        self.assertEqual(s['merged'], 1)
        a[0].rows += [b[0].rows[-2]]                          # the same row from both: kept once, silently
        a[0].rows += [(0x9002, 9, 9, 9.0, b'a', 9)]           # the same key, other cells: the higher mod's
        a[0].rows += [(0x9003, 0, 0, 0.0, b'', 0)]            # another key: kept too
        out, notes, s = self.merge(g, ('a', a), ('b', b))
        self.assertEqual(out[0].rows, a[0].rows)
        self.assertEqual((s['priority'], s['leftout']), (1, 0))
        self.has(notes, 'priority', "added row (key 00009002): a's, not b's")

    def test_a_renamed_key_is_the_same_row(self):
        g = game()
        a, b = mod_of(g), mod_of(g)
        edit(a[0], 3, 0, 0xdeadbeef)     # A renames row 3; its other cells stay
        edit(b[0], 3, 2, 99)             # B edits row 3 under its old key
        b[0].rows.insert(0, (0x9000, 0, 0, 0.0, b'', 0))     # and adds a row at the top, so the match is by key
        out, notes, s = self.merge(g, ('a', a), ('b', b))
        t = out[0]
        k = keys(t).index(0xdeadbeef)
        self.assertEqual(t.rows[k][2], 99)
        self.assertNotIn(0x1003, keys(t))
        self.assertEqual(len(t.rows), 9)

    def test_rows_removed_in_the_middle(self):
        g = game()
        a, b = mod_of(g), mod_of(g)
        del b[0].rows[3]                 # B removes row 3: its row layout
        edit(a[0], 5, 1, 55)             # A edits a row after it, by key
        edit(a[0], 3, 1, 33)             # and the removed row
        out, notes, s = self.merge(g, ('a', a), ('b', b))
        t = out[0]
        self.assertEqual(keys(t), keys(b[0]))
        self.assertEqual(t.rows[keys(t).index(0x1005)][1], 55)
        self.has(notes, 'left out: a:', 'putting it back would renumber')
        self.has(notes, 'caveat: a:', 'other row numbers than in its copy')
        out, notes, s = self.merge(g, ('b', b), ('a', a))      # B on top: A's edit to the removed row is lost
        self.assertEqual(keys(out[0]), keys(b[0]))
        self.has(notes, 'left out: a:', 'that b removes')

    def test_rows_removed_at_the_end(self):
        g = game()
        a, b = mod_of(g), mod_of(g)
        del b[0].rows[6:]                # B removes rows 6 and 7
        edit(a[0], 6, 1, 66)             # A (higher) edits row 6: it comes back at its own number
        out, notes, s = self.merge(g, ('a', a), ('b', b))
        self.assertEqual(keys(out[0]), keys(g[0])[:7])
        self.assertEqual(out[0].rows[6][1], 66)
        self.has(notes, 'caveat: b:', 'row 7 (key 00001006) is kept, although it removes it, for a')
        a2 = mod_of(g)
        edit(a2[0], 7, 1, 77)            # row 7 alone can't come back at its number
        out, notes, s = self.merge(g, ('a', a2), ('b', b))
        self.assertEqual(keys(out[0]), keys(b[0]))
        self.has(notes, 'left out: a:', 'putting it back would renumber')
        out, notes, s = self.merge(g, ('b', b), ('a', a))      # A lower: the removal stands
        self.assertEqual(keys(out[0]), keys(b[0]))
        self.has(notes, 'left out: a:', 'that b removes')

    def test_a_row_another_mod_refers_to_is_kept(self):
        g = game()
        b, c = mod_of(g), mod_of(g)
        del b[0].rows[7]                 # B removes the last row of table 0
        edit(b[0], 0, 1, 1)
        c[5].rows.append((0x7003, 0x1007, 3))     # C adds a row to table 5 that refers to it
        edit(c[0], 1, 1, 2)
        out, notes, s = self.merge(g, ('b', b), ('c', c))
        self.assertIn(0x1007, keys(out[0]))
        self.has(notes, 'caveat: b:', 'kept, although it removes it, for c')
        b2 = mod_of(g)
        del b2[0].rows[2]                # in the middle it can't come back: reported
        c[5].rows[-1] = (0x7003, 0x1002, 3)
        out, notes, s = self.merge(g, ('b', b2), ('c', c))
        self.assertNotIn(0x1002, keys(out[0]))
        self.has(notes, 'caveat: c:', 'it refers to row 3 (key 00001002), which b removes')

    def test_two_row_layouts(self):
        g = game()
        a, b = mod_of(g), mod_of(g)
        del a[0].rows[2]
        del b[0].rows[4]
        b[0].rows.append((0x9009, 1, 1, 1.0, b'b', 1))
        out, notes, s = self.merge(g, ('a', a), ('b', b))
        self.assertEqual(keys(out[0]), keys(a[0]) + [0x9009])
        self.has(notes, 'left out: b:', "a's row layout is")

    def test_the_same_row_layout_twice_loses_nothing(self):
        g = game()
        a, b = mod_of(g), mod_of(g)   # a whole copy and one of its pieces both remove the same row
        del a[0].rows[2]
        del b[0].rows[2]
        edit(a[1], 0, 1, 7)
        out, notes, s = self.merge(g, ('a', a), ('b', b))
        self.assertEqual(keys(out[0]), keys(a[0]))
        self.assertFalse([n for n in notes if n.startswith('left out')], notes)
        self.assertEqual(s['leftout'], 0)

    def test_a_mod_a_higher_one_already_contains_adds_nothing(self):
        g = game()
        whole, piece, other = mod_of(g), mod_of(g), mod_of(g)
        edit(whole[0], 1, 1, 7)
        edit(whole[1], 2, 1, 8)
        edit(piece[1], 2, 1, 8)      # the piece: one of the whole version's tables, alike
        edit(other[1], 2, 1, 8)
        edit(other[3], 0, 1, 9)      # alike in one table, its own change in another
        out, notes, s = self.merge(g, ('whole', whole), ('piece', piece), ('other', other))
        self.has(notes, 'adds nothing: piece:', 'every table it changes is the same in whole')
        self.has(notes, 'partly alike: other:', '1 of the 2 tables it changes is the same in whole')
        self.assertFalse([n for n in notes if n.startswith('adds nothing: other')], notes)
        self.assertFalse([n for n in notes if ': whole:' in n], notes)
        self.assertEqual((s['nothing'], s['alike'], s['leftout'], s['priority']), (1, 1, 0, 0))

    def test_debug_names_are_not_changes(self):
        def with_labels():
            return game() + [Table(0xA0000007, [(0x11111111, 9), (0x22222222, 1), (0x99999999, 11)],
                                   [(0x8000 + r, r, b'label%d' % r) for r in range(4)], debug=True)]
        def blanked(m):
            m[6].rows = [r[:2] + (b'',) for r in m[6].rows]
            return m
        g = with_labels()
        a, b = blanked(mod_of(g)), mod_of(g)       # a mod tool's empty labels, and nothing else, in a's table 6
        edit(b[0], 1, 1, 50)
        out, notes, s = self.merge(g, ('a', a), ('b', b))
        self.assertEqual([r[2] for r in out[6].rows], [r[2] for r in g[6].rows])
        self.assertEqual((s['changed'], s['merged']), (1, 0))
        a, b = blanked(mod_of(g)), blanked(mod_of(g))   # both change table 6 for real: the game's labels stay
        edit(a[6], 1, 1, 50)
        edit(b[6], 2, 1, 60)
        out, notes, s = self.merge(g, ('a', a), ('b', b))
        self.assertEqual([r[1:] for r in out[6].rows], [(0, b'label0'), (50, b'label1'), (60, b'label2'),
                                                        (3, b'label3')])
        self.assertEqual((s['changed'], s['merged'], s['priority']), (1, 1, 0))

    def test_keys_stay_unique(self):
        g = game()
        a, b = mod_of(g), mod_of(g)
        edit(a[0], 3, 0, 0x9999)                          # A renames row 3 to 9999
        b[0].rows.append((0x9999, 1, 2, 3.0, b'b', 4))     # B adds a row 9999
        out, notes, s = self.merge(g, ('a', a), ('b', b))
        self.assertEqual(keys(out[0]).count(0x9999), 1)
        self.assertEqual(out[0].rows[3][0], 0x9999)
        self.has(notes, 'left out: b:', 'its added row (key 00009999): another row has that key')
        out, notes, s = self.merge(g, ('b', b), ('a', a))
        self.assertEqual(keys(out[0]).count(0x9999), 1)
        self.assertEqual(out[0].rows[3][0], 0x1003)
        self.has(notes, 'left out: a:', 'its new key 00009999 for row 4')

    def test_tables_without_unique_keys(self):
        g = game()
        a, b = mod_of(g), mod_of(g)
        a[4].rows.append((0x6200, 1, 1))
        b[4].rows.append((0x6201, 2, 2))
        edit(b[4], 1, 2, 5)
        out, notes, s = self.merge(g, ('a', a), ('b', b))
        self.assertEqual(out[4].rows[6:], [a[4].rows[-1], b[4].rows[-1]])
        self.assertEqual(out[4].rows[1][2], 5)
        self.has(notes, 'caveat: b:', '1 of its rows have other row numbers')
        b2 = mod_of(g)
        edit(b2[4], 0, 0, 0x6102)        # a row given another row's key: rows moved, B's table can't be matched
        out, notes, s = self.merge(g, ('a', a), ('b', b2))
        self.assertEqual(out[4].rows, a[4].rows)
        self.has(notes, 'left out: b:', 'rows moved')

    # ---- files

    def test_files_that_cant_be_merged(self):
        g = game()
        a, b = mod_of(g), mod_of(g)
        edit(a[0], 0, 1, 1)
        edit(b[0], 0, 2, 2)
        out, notes, s = self.merge(g, ('a', a), ('b', b[:5]))      # B lacks a table: left out
        self.assertEqual(s['file'], 'copied:a')
        self.assertEqual(out[0].rows, a[0].rows)
        self.has(notes, 'left out: b:', 'another list of tables')
        out, notes, s = self.merge(g, ('b', b[:5]), ('a', a))      # on top: its whole file
        self.assertEqual(s['file'], 'whole:b')
        self.assertEqual(len(out), 5)
        self.has(notes, 'left out: a:', "b's copy has another list of tables and is used whole")
        good = write_file(b)
        t0 = struct.unpack_from('<I', good, 16)[0]
        ro = struct.unpack_from('<I', good, t0 + 32)[0]
        bad_string = bytearray(good)     # row 0's string cell (column 4, byte 11 of the row) points past the strings
        struct.pack_into('<I', bad_string, t0 + ro + 11, 0xffffff00)
        for name, data in (('short', good[:100]), ('magic', b'XDAT' + good[4:]),
                           ('offset', good[:16] + struct.pack('<I', len(good) + 8) + good[20:]),
                           ('string', bytes(bad_string))):
            with self.subTest(name):
                out, notes, s = self.merge(g, ('a', a), ('b', data))
                self.assertEqual(s['file'], 'copied:a')
                self.has(notes, 'left out: b:', "can't be read")
        _, notes, lines = self.merge(g, ('a', good[:100]), ('b', good[:50]), expect=2)
        self.assertTrue(any(x.startswith('unmergeable') for x in lines), lines)

    # ---- bdat-toolset JSON tables

    def merge_json(self, base, *mods, expect=0, extra=()):
        """mods: (name, tables or None, {table index: json text}) highest priority first; extra: more arguments."""
        args = self.cmd + ['merge', self.put('game.bdat', write_file(base)), str(self.dir / 'out.bdat'), *extra]
        for name, tables, jsons in mods:
            if tables is not None:
                data = tables if isinstance(tables, bytes) else write_file(tables)
                args.append('%s=%s' % (name, self.put(name + '.bdat', data)))
            for stem, text in jsons:
                d = self.dir / name
                d.mkdir(exist_ok=True)
                args.append('%s=%s' % (name, self.put('%s/%s.json' % (name, stem), text.encode('utf-8')
                                                      if isinstance(text, str) else text)))
        r = subprocess.run(args, capture_output=True, text=True)
        self.assertEqual(r.returncode, expect, r.stdout + r.stderr)
        lines = r.stdout.splitlines()
        notes = [x[5:] for x in lines if x.startswith('note ')]
        summary = dict(kv.split('=', 1) for kv in next(x for x in lines if x.startswith('summary ')).split()[1:])
        return read_file((self.dir / 'out.bdat').read_bytes()), notes, summary

    def test_json_tables_merge_like_tables(self):
        g = named(game())
        part1, part2, full = g[0].copy(), g[0].copy(), mod_of(g)
        edit(part1, 1, 1, 11)                      # two parts of one mod, other cells of the same table
        edit(part2, 2, 2, 22)
        edit(full[0], 1, 1, 11)                    # a full copy that has part 1's change too, and one of its own
        edit(full[0], 5, 3, 0.5)
        part3 = g[3].copy()
        edit(part3, 0, 1, 33)
        out, notes, s = self.merge_json(g, ('p1', None, [('T0', to_json(part1, plain=True))]),
                                        ('p2', None, [(HASH_STEM % g[0].name, to_json(part2)),
                                                      ('DEADBEEF', to_json(part3))]),
                                        ('all', full, []))
        t = out[0]
        self.assertEqual((t.rows[1][1], t.rows[2][2], t.rows[5][3]), (11, 22, 0.5))
        self.assertEqual(out[3].rows[0][1], 33)
        out[3] = g[3]
        self.assertEqual((s['priority'], s['leftout'], s['caveat'], s['file']), ('0', '0', '0', 'merged'))
        self.assertEqual([x.rows for x in out[1:]], [x.rows for x in g[1:]])
        out, notes, s = self.merge_json(g, ('p1', None, [('T0', to_json(part1, plain=True))]))
        self.assertEqual(s['file'], 'copied:p1')             # one JSON mod alone: the game's file with its table
        self.assertEqual(out[0].rows, part1.rows)
        self.assertIn(write_table(g[1]), (self.dir / 'out.bdat').read_bytes())

    def test_json_table_with_no_change_is_no_change(self):
        g = named(game())
        a = mod_of(g)
        edit(a[0], 1, 1, 9)
        out, notes, s = self.merge_json(g, ('p', None, [('T0', to_json(g[0], plain=True))]), ('a', a, []))
        self.assertEqual((s['changed'], s['merged'], notes), ('1', '0', []))

    def test_json_tables_that_cant_be_used(self):
        g = named(game())
        a = mod_of(g)
        edit(a[0], 1, 1, 9)
        t = g[0].copy()
        edit(t, 3, 1, 7)
        good = to_json(t, plain=True)
        cases = {
            'not valid JSON': good[:-3],
            'no schema or rows': '{"schema": [], "row": []}',
            'not numbered one after another': good.replace('"$id": 3', '"$id": 30'),
            'not a value of its type': good.replace('"Count": 7', '"Count": 700'),
            "has no such table": None,
        }
        for reason, text in cases.items():
            with self.subTest(reason):
                stem = 'T0' if text is not None else 'NoSuchTable'
                out, notes, s = self.merge_json(g, ('p', None, [(stem, text if text is not None else good)]),
                                                ('a', a, []))
                self.has(notes, 'left out: p:', 'is not used', reason)
                self.assertEqual(out[0].rows, a[0].rows)

    # ---- tables of only some rows ("patch": true)

    def test_a_table_of_only_some_rows(self):
        g = named(game())
        patch = json.dumps({'patch': True, 'rows': [
            {'$id': 3, 'Count': 7},                                       # a row by its id (base 1: row 2)
            {'Id': 'FirstRow', '<33333333>': -9},                         # a row by its key
            {'Id': 'NewRow', 'Count': 5, '<55555555>': 'hello'},          # a key the table lacks: added
            {'Id': 'NewRow', 'Count': 6}]})                               # the same key again: edits that row
        a = mod_of(g)
        edit(a[0], 5, 1, 55)                                              # another mod's change to the same table
        out, notes, s = self.merge_json(g, ('p', None, [('T0', patch)]), ('a', a, []))
        t = out[0]
        self.assertEqual((t.rows[2][1], t.rows[0][2], t.rows[5][1]), (7, -9, 55))
        self.assertEqual(len(t.rows), len(g[0].rows) + 1)
        self.assertEqual(t.rows[-1], (mm3(b'NewRow'), 6, 0, 0.0, b'hello', 0))
        self.assertEqual([r for i, r in enumerate(t.rows[:-1]) if i not in (0, 2, 5)],
                         [r for i, r in enumerate(g[0].rows) if i not in (0, 2, 5)])
        self.assertEqual((s['leftout'], s['caveat']), ('0', '0'))
        out, notes, s = self.merge_json(g, ('p', None, [(HASH_STEM % g[0].name, patch)]))   # by its hash, alone
        self.assertEqual(out[0].rows[2][1], 7)
        self.assertEqual([x.rows for x in out[1:]], [x.rows for x in g[1:]])

    def test_english_rows_on_another_languages_text(self):
        # A mod's English table standing in for a language it has no copy for (runtime/romfs_mods.c, gather): the same
        # JSON put on that language's file. Every language's file has the same tables and row ids, so the rows it
        # names are the same rows, its text replaces only theirs, and an added row gets the id it gets in English.
        def text(lang):
            t = named(game())
            for i in range(len(t[0].rows)):
                edit(t[0], i, 4, b'%s text %d' % (lang, i))
            return t
        patch = json.dumps({'patch': True, 'rows': [
            {'$id': 3, '<55555555>': 'English three'},
            {'Id': 'NewRow', 'Count': 5, '<55555555>': 'English new'}]})
        us, us_notes, _ = self.merge_json(text(b'us'), ('m', None, [('T0', patch)]))
        jp, jp_notes, s = self.merge_json(text(b'jp'), ('m', None, [('T0', patch)]))
        self.assertEqual((s['leftout'], s['caveat']), ('0', '0'))
        self.assertEqual(jp[0].rows[2][4], b'English three')
        self.assertEqual((len(jp[0].rows), jp[0].rows[-1][4]), (len(us[0].rows), b'English new'))
        self.assertEqual([r[0] for r in jp[0].rows], [r[0] for r in us[0].rows])   # the same row keys, in order
        self.assertEqual([r[4] for i, r in enumerate(jp[0].rows[:-1]) if i != 2],
                         [b'jp text %d' % i for i in range(len(jp[0].rows) - 1) if i != 2])

    def test_only_tables_of_only_some_rows_stand_in(self):
        # bdat_json_is_patch: the serve lets an English table stand in for another language only when it is one
        if self.cmd[0] == sys.executable:
            self.skipTest('a C-only check')
        cases = [('{"patch": true, "rows": []}', 1), ('{"patch": false, "rows": []}', 0),
                 (to_json(named(game())[0]), 0), ('{"patch": "yes"}', 0), ('not json', 0), ('\udcff', 0)]
        for i, (text, want) in enumerate(cases):
            path = self.put('ispatch%d.json' % i, text.encode('utf-8', 'surrogateescape'))
            r = subprocess.run(self.cmd + ['ispatch', path], capture_output=True, text=True)
            self.assertEqual(r.stdout.strip(), 'ispatch %d' % want, text[:40])

    def test_table_values_from_a_setting(self):
        """"@setting:<name>" in a number cell: the value the mod's settings page started with (docs/mod-settings.md,
        "Table values from a setting"); every value the setting can hold must fit the column"""
        if self.cmd[0] == sys.executable:
            self.skipTest('a C-only check')
        g = named(game())
        sets = ['--setting=m:timer=wiiu:1:0:1', '--setting=m:level:-5:-10:10', '--setting=m:big:3:0:300']
        patch = json.dumps({'patch': True, 'rows': [
            {'$id': 2, 'Count': '@setting:timer=wiiu', '<33333333>': '@setting:level', '<44444444>': '@setting:level'}]})
        out, notes, s = self.merge_json(g, ('m', None, [('T0', patch)]), extra=sets)
        self.assertEqual(out[0].rows[1][1:4], (1, -5, -5.0), notes)
        self.assertEqual(s['leftout'], '0', notes)
        cases = {
            '"Count": "@setting:big"': '"@setting:big" can hold 0 to 300, which its column can\'t',
            '"Count": "@setting:gone"': 'and no next-start field of its page has that name',
            '"Id": "@setting:timer=wiiu"': '"@setting:timer=wiiu" stands in a column of text or hashes',
            '"<55555555>": "@setting:level"': '"@setting:level" stands in a column of text or hashes',   # a text column
        }
        for cell, why in cases.items():
            patch = '{"patch": true, "rows": [{"$id": 2, %s}]}' % cell
            out, notes, s = self.merge_json(g, ('m', None, [('T0', patch)]), extra=sets)
            self.assertEqual(s['leftout'], '1', (cell, notes))
            self.has(notes, 'left out', why)
            self.assertEqual(out[0].rows[1], g[0].rows[1], 'the row as the game has it')
        out, notes, s = self.merge_json(g, ('m', None, [('T0', '{"patch": true, "rows": [{"$id": 2, '
                                                                 '"Count": "@setting:timer=wiiu"}]}')]))
        self.has(notes, 'left out', 'no next-start field')   # a mod with no settings: none to name

    def test_a_table_of_only_some_rows_on_the_mods_own_copy(self):
        g = named(game())
        full = mod_of(g)
        edit(full[0], 4, 1, 44)                                           # its full copy's own change
        patch = json.dumps({'patch': True, 'rows': [{'$id': 2, 'Count': 12}, {'Id': 'Added', 'Count': 3}]})
        out, notes, s = self.merge_json(g, ('m', full, [('T0', patch)]))
        t = out[0]
        same_key = '{"patch": true, "rows": [{"$id": 1, "Id": "FirstRow", "Count": 21}]}'   # its own key: fine
        self.assertEqual(self.merge_json(g, ('m', None, [('T0', same_key)]))[0][0].rows[0][1], 21)
        self.assertEqual((t.rows[1][1], t.rows[4][1], t.rows[-1][:2]), (12, 44, (mm3(b'Added'), 3)))

    def test_a_table_of_only_some_rows_that_repeats_the_game_is_no_change(self):
        g = named(game())
        a = mod_of(g)
        edit(a[0], 1, 1, 9)
        same = '{"patch": true, "rows": [{"$id": 2, "Count": %d}]}' % g[0].rows[1][1]
        out, notes, s = self.merge_json(g, ('p', None, [('T0', same)]), ('a', a, []))
        self.assertEqual((s['changed'], s['merged'], notes), ('1', '0', []))

    def test_tables_of_only_some_rows_that_cant_be_used(self):
        g = named(game())
        a = mod_of(g)
        edit(a[0], 1, 1, 9)
        cases = {
            'no column': '{"patch": true, "rows": [{"$id": 2, "Nope": 1}]}',
            "not one of the table's rows": '{"patch": true, "rows": [{"$id": 99, "Count": 1}]}',
            'not a value of its type': '{"patch": true, "rows": [{"$id": 2, "Count": 700}]}',
            'names no table of its own': '{"patch": true, "table": "Other", "rows": [{"$id": 2, "Count": 1}]}',
            'no rows': '{"patch": true, "rows": []}',
            'is not true or false': '{"patch": 1, "rows": [{"$id": 2, "Count": 1}]}',
            'has no schema': '{"patch": true, "schema": [{"name": "Count", "type": 1}], '
                             '"rows": [{"$id": 2, "Count": 1}]}',
            'keeps its key': '{"patch": true, "rows": [{"$id": 2, "Id": "Other"}]}',
            'is not an object': '{"patch": true, "rows": [5]}',
            'its key is not a hash': '{"patch": true, "rows": [{"Id": true}]}',
        }
        for reason, text in cases.items():
            with self.subTest(reason):
                out, notes, s = self.merge_json(g, ('p', None, [('T0', text)]), ('a', a, []))
                self.has(notes, 'left out: p:', 'is not used', reason)
                self.assertEqual(out[0].rows, a[0].rows)
        out, notes, s = self.merge_json(g, ('p', None, [('NoSuchTable', '{"patch": true, "rows": [{"Id": "X"}]}')]),
                                        ('a', a, []))
        self.has(notes, 'left out: p:', 'NoSuchTable.json is not used', 'has no such table')

    # ---- new tables

    def new_table(self, name, v):
        return Table(mm3(name), [(mm3(b'Id'), 9), (0x22222222, 1)], [(0x99990002, v), (0x99990003, v + 1)], base=1)

    def test_a_json_table_naming_a_new_table_is_added(self):
        g = named(game())
        new = self.new_table(b'ModTable', 4)
        patch = '{"patch": true, "rows": [{"$id": 2, "Count": 12}]}'
        out, notes, s = self.merge_json(g, ('m', None, [('rows', to_json(new)[:-1] + ', "table": "ModTable"}'),
                                                        ('T0', patch)]))
        self.assertEqual(s['file'], 'copied:m')
        self.assertEqual(len(out), len(g) + 1)
        self.assertEqual((out[-1].name, out[-1].rows), (mm3(b'ModTable'), new.rows))
        self.assertEqual(out[0].rows[1][1], 12)
        self.assertEqual([x.rows for x in out[1:len(g)]], [x.rows for x in g[1:]])
        a = mod_of(g)                                                     # with another mod: merged, kept at the end
        edit(a[1], 2, 1, 77)
        out, notes, s = self.merge_json(g, ('m', None, [('rows', to_json(new)[:-1] + ', "table": "ModTable"}')]),
                                        ('a', a, []))
        self.assertEqual((s['file'], len(out), out[1].rows[2][1]), ('merged', len(g) + 1, 77))
        self.assertEqual((out[-1].name, out[-1].rows), (mm3(b'ModTable'), new.rows))

    def test_a_json_table_naming_a_game_table_stands_for_it(self):
        g = named(game())
        t = g[1].copy()
        edit(t, 2, 1, 66)
        out, notes, s = self.merge_json(g, ('m', None, [('any', to_json(t)[:-1] + ', "table": "<A0000002>"}')]))
        self.assertEqual((len(out), out[1].rows[2][1]), (len(g), 66))

    def test_a_new_table_two_mods_add_is_the_higher_ones(self):
        g = named(game())
        js = lambda v: [('n', to_json(self.new_table(b'ModTable', v))[:-1] + ', "table": "ModTable"}')]
        out, notes, s = self.merge_json(g, ('x', None, js(1)), ('y', None, js(5)))
        self.assertEqual(len(out), len(g) + 1)
        self.assertEqual(out[-1].rows[0][1], 1)
        self.has(notes, 'left out: y: its new table %08X is not used' % mm3(b'ModTable'), "x's is")

    def test_a_mod_alike_but_for_a_new_table_is_partly_alike(self):
        g = named(game())
        a = mod_of(g)
        edit(a[0], 1, 1, 9)
        b = [t.copy() for t in a] + [self.new_table(b'NewB', 1)]
        out, notes, s = self.merge_json(g, ('a', a, []), ('b', b, []))
        self.assertEqual((s['nothing'], s['alike'], out[-1].name), ('0', '1', mm3(b'NewB')))
        self.has(notes, 'partly alike: b:', '1 of the 2 tables it changes is the same in a')

    def test_a_new_table_two_mods_add_alike_is_no_loss(self):
        g = named(game())
        js = [('n', to_json(self.new_table(b'ModTable', 1))[:-1] + ', "table": "ModTable"}')]
        out, notes, s = self.merge_json(g, ('x', None, js), ('y', None, js))
        self.assertEqual((len(out), s['leftout'], s['nothing']), (len(g) + 1, '0', '1'))
        self.has(notes, 'adds nothing: y:', "the same in x")

    def test_a_copy_used_whole_keeps_its_json_new_tables(self):
        g = named(game())
        a = mod_of(g)[1:]                                                 # another list: used whole
        js = [('n', to_json(self.new_table(b'ModTable', 1))[:-1] + ', "table": "ModTable"}')]
        out, notes, s = self.merge_json(g, ('a', a, js))
        self.assertEqual((s['file'], [x.name for x in out]), ('whole:a', [x.name for x in a] + [mm3(b'ModTable')]))
        out, notes, s = self.merge_json(g, ('a', a, js), ('b', mod_of(g), []))
        self.assertEqual(s['file'], 'whole:a')
        self.assertEqual([x.name for x in out], [x.name for x in a] + [mm3(b'ModTable')])

    def test_a_copy_with_new_tables_among_the_games_keeps_every_table_aligned(self):
        g = named(game())
        a = mod_of(g)
        edit(a[0], 1, 1, 9)
        a.insert(1, self.new_table(b'NewA', 1))
        mod = write_file(a, gap={0: b'\0\0'})                          # its tables after the first: 2 bytes off
        self.assertEqual([o % 4 for o in struct.unpack_from('<3I', mod, 16)], [0, 2, 2])
        out, notes, s = self.merge_json(g, ('a', mod, []))              # g1 moves up, before NewA
        data = (self.dir / 'out.bdat').read_bytes()
        count = struct.unpack_from('<I', data, 8)[0]
        offs = struct.unpack_from('<%dI' % count, data, 16)
        self.assertEqual((s['file'], [o % 4 for o in offs]), ('copied:a', [0] * count))
        self.assertEqual([x.name for x in out], [x.name for x in g] + [mm3(b'NewA')])

    def test_a_patch_row_added_to_a_keyed_table_gives_its_key(self):
        g = named(game())
        out, notes, s = self.merge_json(g, ('p', None, [('T0', '{"patch": true, "rows": [{"Count": 1}]}')]),
                                        ('a', mod_of(g), []))
        self.has(notes, 'left out: p:', 'is not used', "an added row gives the table's key")

    def test_two_json_tables_for_one_table_use_the_first(self):
        g = named(game())
        one = '{"patch": true, "rows": [{"$id": 2, "Count": 12}]}'
        two = '{"patch": true, "rows": [{"$id": 3, "Count": 13}]}'
        whole = to_json(g[0])[:-1] + ', "table": "T0"}'
        out, notes, s = self.merge_json(g, ('p', None, [(HASH_STEM % g[0].name, one), ('T0', two), ('x', whole)]))
        self.assertEqual((out[0].rows[1][1], out[0].rows[2][1]), (12, g[0].rows[2][1]))
        self.has(notes, 'left out: p:', 'T0.json is not used', 'another of its tables is for that table')
        self.has(notes, 'left out: p:', 'x.json is not used', 'another of its tables is for that table')

    def test_a_table_name_whose_file_name_is_another_table_is_left_out(self):
        g = named(game())
        new = to_json(self.new_table(b'ModTable', 1))[:-1] + ', "table": "ModTable"}'
        out, notes, s = self.merge_json(g, ('m', None, [('T0', new)]), ('a', mod_of(g), []))
        self.has(notes, 'left out: m:', 'T0.json is not used', "its file name is another table's")
        self.assertEqual(len(out), len(g))
        out, notes, s = self.merge_json(g, ('m', None, [('ModTable', new)]))   # its own name as the file name: fine
        self.assertEqual(out[-1].name, mm3(b'ModTable'))

    def test_a_mods_two_tables_of_one_new_name_keep_the_first(self):
        g = named(game())
        js = lambda v: to_json(self.new_table(b'ModTable', v))[:-1] + ', "table": "ModTable"}'
        out, notes, s = self.merge_json(g, ('x', None, [('a', js(1)), ('b', js(5))]))
        self.assertEqual((len(out), out[-1].rows[0][1]), (len(g) + 1, 1))
        self.has(notes, 'left out: x: its table b.json is not used', 'another of its tables has that name')

    def test_a_binary_copy_with_new_tables_keeps_them_and_merges_the_rest(self):
        g = named(game())
        a, b = mod_of(g), mod_of(g)
        edit(a[0], 1, 1, 11)
        edit(b[0], 2, 1, 22)
        a.insert(2, self.new_table(b'NewA', 1))                           # among the game's tables, not only after
        b.append(self.new_table(b'NewB', 2))
        b.append(self.new_table(b'NewA', 9))                              # a's name: a is higher, a's is kept
        out, notes, s = self.merge_json(g, ('a', a, []), ('b', b, []))
        self.assertEqual(s['file'], 'merged')
        self.assertEqual([x.name for x in out[:len(g)]], [x.name for x in g])
        self.assertEqual((out[0].rows[1][1], out[0].rows[2][1]), (11, 22))
        news = {x.name: x.rows for x in out[len(g):]}
        self.assertEqual(news, {mm3(b'NewA'): self.new_table(b'NewA', 1).rows,
                                mm3(b'NewB'): self.new_table(b'NewB', 2).rows})
        self.has(notes, 'left out: b: its new table %08X is not used' % mm3(b'NewA'), "a's is")

    def test_a_copy_without_one_of_the_games_tables_is_still_another_list(self):
        g = named(game())
        a = mod_of(g)[1:] + [self.new_table(b'NewA', 1)]                  # a game table missing: not the game's list
        out, notes, s = self.merge_json(g, ('a', a, []), ('b', mod_of(g), []))
        self.assertEqual(s['file'], 'whole:a')

    def test_a_table_name_that_cant_be_used(self):
        g = named(game())
        new = to_json(self.new_table(b'ModTable', 1))[:-1]
        for reason, text in {'is not a name': new + ', "table": 5}', 'not a name': new + ', "table": ""}'}.items():
            with self.subTest(text[-14:]):
                out, notes, s = self.merge_json(g, ('m', None, [('n', text)]), ('a', mod_of(g), []))
                self.has(notes, 'left out: m:', 'is not used', reason)
                self.assertEqual(len(out), len(g))


if __name__ == '__main__':
    unittest.main()
