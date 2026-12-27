"""Read the game's own data tables from a player's install, for the save generator (tools/savegen/savegen.py).

Nothing of the game is stored here: the tables are read at run time from <game>/romfs (romfs.bin and its
index.json, as tools/extract.py leaves them). Inside the RomFS the game keeps most files in one archive: sts.arh
(the index: xxh64 (installer/game_paths.py) of each file's path, packed and unpacked sizes) and sts.ard (the data, each
file an xbc1 block packed with zstd or zlib). The data tables (.bdat, version 4) are read by BdatTables.

Needs zstd to unpack the game files: Python 3.14+ (compression.zstd, e.g. the devtools toolchain's python), or any
older Python with the PyPI package `zstandard` (pip install zstandard).
"""
import hashlib
import json
import struct
import sys
import zlib
from collections.abc import Mapping
from pathlib import Path

# the repo root goes first: installer/ lives there, and an installed package can have that name too
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
sys.path.insert(0, str(Path(__file__).resolve().parent))
from didyoumean import fail  # noqa: E402
from installer.game_paths import xxh64  # noqa: E402

try:
    from compression import zstd as _zstd
except ImportError:  # older Python: the zstandard package, if installed
    _zstd = None
    try:
        import zstandard as _zstandard
    except ImportError:
        _zstandard = None


def murmur3(s, seed=0):
    """Murmur3 (32-bit) of a name: hashed table and column names in the data tables."""
    d = s.encode() if isinstance(s, str) else s
    c1, c2, m = 0xcc9e2d51, 0x1b873593, 0xffffffff
    rot = lambda x, k: ((x << k) | (x >> (32 - k))) & m
    h, n = seed, len(d)
    for i in range(0, n - n % 4, 4):
        k = struct.unpack_from('<I', d, i)[0]
        k = rot(k * c1 & m, 15) * c2 & m
        h = (rot(h ^ k, 13) * 5 + 0xe6546b64) & m
    k = 0
    for j, b in enumerate(d[n - n % 4:]):
        k |= b << (8 * j)
    if n % 4:
        h ^= rot(k * c1 & m, 15) * c2 & m
    h ^= n
    h ^= h >> 16
    h = h * 0x85ebca6b & m
    h ^= h >> 13
    h = h * 0xc2b2ae35 & m
    return h ^ (h >> 16)


# The archive index (sts.arh) and the table file (common.bdat) of the 2.0.0 game: the generator's ids, offsets and
# tables are that version's. The tests add those of the game they invent.
STS_ARH_SHA256 = {'541ce4ae720075b05e3a66f6ea00e8df88127a18e4bb95f385854ce7530330db'}
COMMON_BDAT_SHA256 = {'060f69fa6347fee474a1b958aaa6d2dd5b336ab97f82c4997bdcfdc4d68d06d4'}


class Archive:
    """The game's sts archive inside a player's RomFS image; any version but 2.0.0 is refused."""

    def __init__(self, game):
        romfs = Path(game) / 'romfs'
        self.image = romfs / 'romfs.bin'
        try:
            index = json.loads((romfs / 'index.json').read_text(encoding='utf-8'))
            where = {f['path'].strip('/'): f for f in index['files']}
            self.ard_off = where['sts.ard']['offset']
            arh = where['sts.arh']
            with self.image.open('rb') as f:
                f.seek(arh['offset'])
                b = f.read(arh['size'])
        except OSError as e:
            fail('%s is not a game folder with romfs/romfs.bin and romfs/index.json: %s' % (game, e))
        except (ValueError, KeyError, TypeError) as e:
            fail('%s is damaged: %r' % (romfs / 'index.json', e))
        if hashlib.sha256(b).hexdigest() not in STS_ARH_SHA256:
            fail("%s is not the 2.0.0 game (its archive index differs); the generator knows only 2.0.0's tables and "
                 'offsets' % romfs)
        _, n, align, _ = struct.unpack_from('<4sIII', b, 0)
        self.files, off = {}, 0
        for k in range(n):
            h, packed, size = struct.unpack_from('<QII', b, 16 + 16 * k)
            self.files[h] = (off, packed, size)
            off += (packed + align - 1) & -align

    def has(self, path):
        return xxh64(('/' + path.lstrip('/')).encode()) in self.files

    def tables(self, path):
        """The BdatTables of a .bdat file in the archive (KeyError: no such file)."""
        return BdatTables(self.read(path))

    def read(self, path):
        off, packed, _ = self.files[xxh64(('/' + path.lstrip('/')).encode())]
        with self.image.open('rb') as f:
            f.seek(self.ard_off + off)
            d = f.read(packed)
        if len(d) < packed:
            fail('%s is cut short: %s is missing or not all there' % (self.image, path))
        if d[:4] != b'xbc1':
            return d
        _, kind, size = struct.unpack_from('<4sII', d, 0)      # the header holds the unpacked size
        if kind == 3 and _zstd is None and _zstandard is None:
            fail('reading the game files needs zstd: run it with Python 3.14+, or `pip install zstandard`')
        bad = (_zstd or _zstandard).ZstdError if kind == 3 else zlib.error
        try:
            if kind != 3:
                return zlib.decompress(d[48:])
            if _zstd is not None:
                return _zstd.decompress(d[48:])
            return _zstandard.ZstdDecompressor().decompress(d[48:], max_output_size=size)
        except bad as e:
            fail('%s in %s is damaged: %s' % (path, self.image, e))


_FMT = {1: 'B', 2: 'H', 3: 'I', 4: 'b', 5: 'h', 6: 'i', 7: 'I', 8: 'f', 9: 'I', 10: 'B', 11: 'I', 12: 'B', 13: 'H'}


class BdatTables(Mapping):
    """{table name hash (8 hex digits): (columns [(name or hash, type)], rows [dict with '_id' first, then the columns
    in file order])} of a .bdat file, in file order. The header and the table names are read at once; a table's
    columns and rows are decoded on first use and kept."""

    def __init__(self, b):
        self.b = b
        self._at, self._done = {}, {}
        _, _, n, _ = struct.unpack_from('<4sIII', b, 0)
        for t in struct.unpack_from('<%dI' % n, b, 16):
            strings = t + struct.unpack_from('<I', b, t + 40)[0]
            self._at[self._name(t, strings, 1)] = t

    def _name(self, t, strings, off):
        b = self.b
        if b[strings] == 0:
            return '%08X' % struct.unpack_from('<I', b, strings + off)[0]
        return b[strings + off:b.index(b'\0', strings + off)].decode('utf-8', 'replace')

    def _decode(self, t):
        b = self.b
        _, _, cc, rc, base, _, co, _, ro, rl, so, _ = struct.unpack_from('<4s11I', b, t)
        strings = t + so
        cols = []
        for i in range(cc):
            ty, no = struct.unpack_from('<BH', b, t + co + 3 * i)
            cols.append((self._name(t, strings, no), ty))
        keys = ['_id'] + [c for c, _ in cols]
        one = struct.Struct('<' + ''.join(_FMT[ty] for _, ty in cols)).unpack_from
        text = [i for i, (_, ty) in enumerate(cols) if ty == 7]
        size = struct.calcsize('<' + ''.join(_FMT[ty] for _, ty in cols))
        if rc and (not rl or size > rl or t + ro + rc * rl > len(b)):
            fail('the table file is damaged: a table runs past its end')
        seen, rows = {}, []
        for r in range(rc):
            v = list(one(b, t + ro + r * rl))
            for i in text:
                o = v[i]
                if o not in seen:
                    seen[o] = b[strings + o:b.index(b'\0', strings + o)].decode('utf-8', 'replace')
                v[i] = seen[o]
            rows.append(dict(zip(keys, [base + r] + v)))
        return cols, rows

    def __getitem__(self, key):
        if key not in self._done:
            self._done[key] = self._decode(self._at[key])
        return self._done[key]

    def __iter__(self):
        return iter(self._at)

    def __len__(self):
        return len(self._at)

    def __contains__(self, key):
        return key in self._at


class Tables:
    """The common data tables, looked up by plain name; columns readable by plain name or hash."""

    def __init__(self, game=None, bdat=None, data=None):
        """`data` is the bytes of a common.bdat (tests build Tables from bytes, no game); else `bdat` is a path to
        one; else common.bdat comes out of the archive of the `game` folder. A file that isn't 2.0.0's is refused."""
        self.archive = None if data is not None or bdat else Archive(game)
        if data is None:
            try:
                data = Path(bdat).read_bytes() if bdat else self.archive.read('bdat/common.bdat')
            except (OSError, KeyError) as e:
                fail('cannot read the game tables: %s' % e)
            if hashlib.sha256(data).hexdigest() not in COMMON_BDAT_SHA256:
                fail("%s is not the 2.0.0 game's common.bdat; the generator knows only 2.0.0's tables and offsets" % (
                    bdat or 'the table file in %s' % game))
        self.raw = BdatTables(data)

    def rows(self, table, columns=()):
        """Rows of a table; `columns` (plain names) are added under their plain names too."""
        key = table if table in self.raw else '%08X' % murmur3(table)
        cols, rows = self.raw[key]
        alias = {'%08X' % murmur3(c): c for c in columns}
        if not alias:
            return rows
        return [dict(r, **{alias[k]: v for k, v in r.items() if k in alias}) for r in rows]

    def by_id(self, table, columns=()):
        """{_id: row} of rows(table, columns)."""
        return {r['_id']: r for r in self.rows(table, columns)}
