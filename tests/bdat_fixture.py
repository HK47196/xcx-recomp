"""A BDAT file writer (and a reader of its own output) for tests with made-up tables, in the layout
tools/savegen/gamefiles.BdatTables and runtime/bdat_merge.c read: version 0x3004 tables, a string table that starts
with a zero byte (hashed names) or a name, columns of the types in FMT. Shared by tests/bdat_merge_test.py and
tests/savegen_fixture.py. No game data."""
import struct

FMT = {1: 'B', 2: 'H', 3: 'I', 4: 'b', 5: 'h', 6: 'i', 7: 'I', 8: 'f', 9: 'I', 10: 'B', 11: 'I', 12: 'B', 13: 'H'}
STR = (7, 11)


class Table:
    """name hash, [(column name hash, type)], base id, rows as tuples (strings as bytes), the string table's kept word,
    and debug=True for a block of debug names before the columns, as the game's own tables have."""

    def __init__(self, name, cols, rows, base=1, extra=0, debug=False):
        self.name, self.cols, self.rows, self.base, self.extra, self.debug = name, cols, rows, base, extra, debug

    def copy(self):
        return Table(self.name, list(self.cols), [tuple(r) for r in self.rows], self.base, self.extra, self.debug)


def write_table(t):
    st = bytearray(b'\0') + struct.pack('<II', t.name, t.extra)
    names = []
    for h, _ in t.cols:
        names.append(len(st))
        st += struct.pack('<I', h)
    seen = {b'': 0}
    rows = []
    for row in t.rows:
        row = list(row)
        for i, (_, ty) in enumerate(t.cols):
            if ty in STR:
                if row[i] not in seen:
                    seen[row[i]] = len(st)
                    st += row[i] + b'\0'
                row[i] = seen[row[i]]
        rows.append(row)
    fmt = '<' + ''.join(FMT[ty] for _, ty in t.cols)
    index = {}
    if t.cols[0][1] == 9:
        for r, row in enumerate(t.rows):
            index.setdefault(row[0], r)
    hidx = b''.join(struct.pack('<II', h, r) for h, r in sorted(index.items()))
    dbg = b'debug names\0' * 3 if t.debug else b''
    co = 48 + len(dbg)
    ho = co + 3 * len(t.cols)
    ro = ho + len(hidx)
    so = ro + struct.calcsize(fmt) * len(rows)
    out = bytearray(struct.pack('<4s11I', b'BDAT', 0x3004, len(t.cols), len(rows), t.base, 0, co, ho, ro,
                                struct.calcsize(fmt), so, len(st)))
    out += dbg
    for (h, ty), no in zip(t.cols, names):
        out += struct.pack('<BH', ty, no)
    out += hidx
    for row in rows:
        out += struct.pack(fmt, *row)
    out += st
    out += b'\0' * (-len(out) % 4)
    return bytes(out)


def write_file(tables, gap=None):
    """gap: {table index: bytes} put after that table (a file whose next tables are not 4-aligned)."""
    parts = [write_table(t) + (gap or {}).get(i, b'') for i, t in enumerate(tables)]
    offs, o = [], 16 + 4 * len(parts)
    for p in parts:
        offs.append(o)
        o += len(p)
    return struct.pack('<4sIII', b'BDAT', 0x01001004, len(parts), o) + struct.pack('<%dI' % len(offs), *offs) + \
        b''.join(parts)


def read_file(b):
    n = struct.unpack_from('<I', b, 8)[0]
    offs = list(struct.unpack_from('<%dI' % n, b, 16)) + [len(b)]
    out = []
    for i in range(n):
        t = offs[i]
        _, _, cc, rc, base, _, co, ho, ro, rl, so, sl = struct.unpack_from('<4s11I', b, t)
        S = t + so
        name, extra = struct.unpack_from('<II', b, S + 1)
        cols = []
        for k in range(cc):
            ty, no = struct.unpack_from('<BH', b, t + co + 3 * k)
            cols.append((struct.unpack_from('<I', b, S + no)[0], ty))
        fmt = '<' + ''.join(FMT[ty] for _, ty in cols)
        rows = []
        for r in range(rc):
            v = list(struct.unpack_from(fmt, b, t + ro + r * rl))
            for k, (_, ty) in enumerate(cols):
                if ty in STR:
                    v[k] = b[S + v[k]:b.index(b'\0', S + v[k])]
            rows.append(tuple(v))
        out.append(Table(name, cols, rows, base, extra))
    return out
