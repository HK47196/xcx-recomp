#!/usr/bin/env python3
"""Builds the loose RomFS mod that gives every male creator face the same list of mustache and beard styles.

The creator's male faces 0 to 2 have no (or only half) facial hair in their head models, and faces 3 to 6 have one shape of each.
This tool rewrites the head models of all seven male faces (`fc111002`, `fc121001`, `fc121002`, `fc121003`, `fc131001` to `fc131003`)
so that each carries one extra component per style of two shared lists, the mustaches and the beards (DONORS_UPPER and DONORS_LOWER). A game build that switches
those components can then show exactly one mustache and one beard on any of the seven faces:

    <out>/romfs/chr/fc/fc111002.wimdo, fc111002.wismt, ...
    <out>/facial-hair-styles.txt          the style counts and the vertex ranges of every style (docs/facial-hair-mod.md, "The manifest")

The numbered components start visible and nothing in the game switches them, so a build that doesn't hide them shows every style at once on
every male head that uses these seven files. Install the mod only on a build that controls them. Every build of the
2.0.0 game does; one without the hooks ignores the heads (the runtime guard drops them).

Everything is derived from your own game files, read from an extracted RomFS folder (the one with `index.json` and `romfs.bin`, made by
tools/extract.py). The output holds parts of the game's models: keep it for your own use and out of the repository.

Needs Python 3.14 or newer (the game's archive uses zstd, which 3.14 has in `compression.zstd`) and numpy:

    python -m pip install numpy==2.5.4                     (or: python -m pip install -r tools/requirements-py314.txt)
    python tools/beard_mod.py --romfs build/extracted/<version>/romfs --out mods/beards
    python tools/beard_mod.py --check mods/beards           (reads the manifest of a finished mod and reports what is in it)

Formats: the model container is the Xenoblade X Definitive Edition ("legacy", version 10040) MXMD layout as written
down by the MIT-licensed xc3_lib project (xc3_lib/src/mxmd/legacy.rs and msrd.rs); only the layout is used, no code.
docs/facial-hair-mod.md explains what is changed and why.
"""
import argparse
import dataclasses
import itertools
import json
import math
import os
import struct
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from installer.game_paths import xxh64  # noqa: E402  (the sts.arh path hash, already read by the installer's layout check)
sys.path.insert(0, str(Path(__file__).resolve().parent))
from beard_manifest import (ANCHOR_HEAD, HEADS, MANIFEST_NAME, MAX_LOWER, MAX_STRIDE, MAX_UPPER, ManifestError, manifest_text,  # noqa: E402
                            parse_manifest, styles_hash, write_manifest)


# ---- game archive (sts.arh/sts.ard inside romfs.bin) ----------------------------------------------------------------------------------------------

class Archive:
    """The game's data archive: sts.arh lists a hash, a stored size and an unpacked size per member, sts.ard holds the members."""

    def __init__(self, romfs):
        from compression import zstd
        self.zstd = zstd
        try:
            with open(os.path.join(romfs, 'index.json')) as f:
                index = json.load(f)
            self.files = {f['path']: f for f in index['files']}
            self.rom = open(os.path.join(romfs, 'romfs.bin'), 'rb')
        except (OSError, ValueError, KeyError, TypeError) as e:
            raise SystemExit('%s is not an extracted RomFS folder (it needs index.json and romfs.bin, as tools/extract.py writes them): %s' % (romfs, e))
        try:
            if 'sts.arh' not in self.files or 'sts.ard' not in self.files:
                raise SystemExit('%s has no sts.arh and sts.ard, the game\'s data archive' % romfs)
            arh = self.read('sts.arh')
            count = struct.unpack_from('<I', arh, 4)[0] if len(arh) >= 8 else 0
            if not count or 16 + 16 * count > len(arh):
                raise SystemExit('%s has an sts.arh that does not hold the %d members it counts' % (romfs, count))
        except SystemExit:
            self.rom.close()
            raise
        pos, self.table = 0, {}
        for i in range(count):
            h, size, unpacked = struct.unpack_from('<QII', arh, 16 + 16 * i)
            self.table[h] = (pos, size, unpacked)
            pos = (pos + size + 15) & ~15

    def close(self):
        self.rom.close()

    def read(self, path):
        e = self.files[path]
        self.rom.seek(e['offset'])
        return self.rom.read(e['size'])

    def get(self, path):
        entry = self.table.get(xxh64(path.encode()))
        if not entry:
            raise KeyError(path)
        off, size, unpacked = entry
        e = self.files['sts.ard']
        self.rom.seek(e['offset'] + off)
        data = self.rom.read(size)
        if len(data) != size:
            raise SystemExit('romfs.bin ends inside %s: sts.arh lists %d bytes and the file holds %d' % (path, size, len(data)))
        return self.zstd.decompress(data[0x30:]) if unpacked else data


# ---- head model files -----------------------------------------------------------------------------------------------------------------------

def require(ok, what):
    """Stops with `what` when a game file is not laid out the way this tool reads it. (An assert statement would vanish under python -O.)"""
    if not ok:
        raise SystemExit('unexpected game file: ' + what)


def u32(b, o):
    return struct.unpack_from('<I', b, o)[0]


def put32(b, o, v):
    struct.pack_into('<I', b, o, v)


def cstr(b, o):
    return b[o:b.index(b'\0', o)].decode('latin1')


def align(x, a):
    return (x + a - 1) // a * a


# the weight buffer (stream header word `weight_buffer_indices`) a mesh uses, by its flags2
WEIGHT_SLOT = {0x4001: 0, 0x2: 1, 0x8: 3}


class Head:
    """One head model: the wimdo, and the vertex stream (the only xbc1/zlib block) of the wismt."""

    def __init__(self, name, wimdo, wismt):
        self.name, self.w, self.s = name, wimdo, wismt
        if wimdo[:4] != b'DMXM' or u32(wimdo, 4) != 10040:
            raise SystemExit('%s.wimdo is not a version 10040 model, the Definitive Edition layout this tool reads' % name)
        self.models, self.materials, self.streaming = u32(wimdo, 8), u32(wimdo, 12), u32(wimdo, 36)
        pos = wismt.find(b'xbc1')
        if pos < 0 or len(wismt) < pos + 48:
            raise SystemExit('%s.wismt holds no xbc1 vertex block, the Definitive Edition layout this tool reads' % name)
        _, _, csize, self.xbc_hash = struct.unpack_from('<4I', wismt, pos + 4)
        self.xbc_pos = pos
        self.xbc_name = wismt[pos + 20:pos + 48]
        try:
            self.vd = zlib.decompress(wismt[pos + 48:pos + 48 + csize])
        except zlib.error as e:
            raise SystemExit('%s.wismt: the xbc1 vertex block does not unpack (%s)' % (name, e))
        m = self.models
        mo, mc = u32(wimdo, m + 24), u32(wimdo, m + 28)
        if mc != 1:
            raise SystemExit('%s.wimdo has %d model groups; this tool reads heads with one' % (name, mc))
        self.model_at = m + mo
        moff, mcnt = u32(wimdo, self.model_at), u32(wimdo, self.model_at + 4)
        self.meshes = [list(struct.unpack_from('<16I', wimdo, m + moff + 64 * i)) for i in range(mcnt)]
        eo, ec = u32(wimdo, m + 112), u32(wimdo, m + 116)
        self.ext = [(cstr(wimdo, m + u32(wimdo, m + eo + 16 * i)), cstr(wimdo, m + u32(wimdo, m + eo + 16 * i + 4)),
                     u32(wimdo, m + eo + 16 * i + 8), u32(wimdo, m + eo + 16 * i + 12)) for i in range(ec)]
        no, nc = u32(wimdo, m + 100), u32(wimdo, m + 104)
        self.bone_names = [cstr(wimdo, m + no + u32(wimdo, m + no + 4 * i)) for i in range(nc)]
        mo_, mc_ = u32(wimdo, self.materials), u32(wimdo, self.materials + 4)
        self.material_names = [cstr(wimdo, self.materials + u32(wimdo, self.materials + mo_ + 0x88 * i)) for i in range(mc_)]
        vo, vc, io, ic = (u32(self.vd, o) for o in (0, 4, 8, 12))
        self.vbs, self.ibs = [], []
        for i in range(vc):
            off, count, stride, aoff, acount, _ = struct.unpack_from('<6I', self.vd, vo + 24 * i)
            attrs = [struct.unpack_from('<HH', self.vd, aoff + 4 * k) for k in range(acount)]
            self.vbs.append(dict(off=off, count=count, stride=stride, aoff=aoff, attrs=attrs))
        for i in range(ic):
            off, count, a, b = struct.unpack_from('<IIHH', self.vd, io + 12 * i)
            self.ibs.append(dict(off=off, count=count, a=a, b=b))
        sb = self.streaming
        self.entries = [[u32(wimdo, sb + u32(wimdo, sb + 12) + 20 * i + 4 * k) for k in range(5)] for i in range(u32(wimdo, sb + 8))]

    def facial_hair(self):
        """(mesh index, component name, attach bone) of every facial-hair draw (flags1 bit 0x100)."""
        out = []
        for i, me in enumerate(self.meshes):
            if me[0] & 0x100:
                ext = self.ext[(me[8] >> 16) & 0xff]
                out.append((i, ext[0], ext[1]))
        if not out:
            # NPC heads (fc18xxxx) have their facial hair in a plain, always drawn mesh with a "hige" material: it is a
            # beard (mustache and all), so it counts as the lower part
            out = [(i, 'higeDA', 'FC_jaw') for i, me in enumerate(self.meshes) if 'hige' in self.material_names[me[5]].lower()]
        return out


# ---- materials ----------------------------------------------------------------------------------------------------------------------------------


def material_texture_indexes(head, material):
    w, mt = head.w, head.materials
    base = mt + u32(w, mt) + 0x88 * material
    toff, tcnt = u32(w, base + 0x3c), u32(w, base + 0x40)
    return [struct.unpack_from('<HH', w, mt + toff + 4 * k)[0] for k in range(tcnt)]


class Surface:
    """Triangles ((x, y, z) x 3) with a grid over (x, y) so a depth query looks at a few triangles, not all of them."""
    CELL = 0.004

    def __init__(self, tris):
        self.tris, self.grid = tris, {}
        for n, t in enumerate(tris):
            xs, ys = [p[0] for p in t], [p[1] for p in t]
            for ix in range(int(min(xs) // self.CELL), int(max(xs) // self.CELL) + 1):
                for iy in range(int(min(ys) // self.CELL), int(max(ys) // self.CELL) + 1):
                    self.grid.setdefault((ix, iy), []).append(n)


def skin_surface(head):
    """The face skin mesh (flags2 0x4001, the one with the most vertices) as a Surface."""
    best = max((m for m in head.meshes if m[1] == 0x4001), key=lambda m: head.vbs[m[2]]['count'])
    vb, ib = head.vbs[best[2]], head.ibs[best[3]]
    pts = [struct.unpack_from('<3f', head.vd, vb['off'] + k * vb['stride']) for k in range(vb['count'])]
    idx = struct.unpack_from('<%dH' % ib['count'], head.vd, ib['off'])
    return Surface([(pts[idx[i]], pts[idx[i + 1]], pts[idx[i + 2]]) for i in range(0, len(idx) - 2, 3)])


def front_depth(surface, x, y):
    """z of the foremost point of the surface above (x, y), or None when no triangle covers it."""
    best = None
    for n in surface.grid.get((int(x // Surface.CELL), int(y // Surface.CELL)), ()):
        (ax, ay, az), (bx, by, bz), (cx, cy, cz) = surface.tris[n]
        den = (by - cy) * (ax - cx) + (cx - bx) * (ay - cy)
        if abs(den) < 1e-12:
            continue
        u = ((by - cy) * (x - cx) + (cx - bx) * (y - cy)) / den
        v = ((cy - ay) * (x - cx) + (ax - cx) * (y - cy)) / den
        if u >= -1e-6 and v >= -1e-6 and u + v <= 1 + 1e-6:
            z = u * az + v * bz + (1 - u - v) * cz
            if best is None or z > best:
                best = z
    return best


def closest_points(p, a, b, c):
    """For arrays of shape (3, n): the closest point of triangle i (corners a, b, c) to point p i (Ericson, Real-Time Collision Detection). The point of every
    region is worked out for every pair, and the first region of Ericson's order that holds picks it."""
    import numpy as np

    def dot(u, v):
        return u[0] * v[0] + u[1] * v[1] + u[2] * v[2]
    ab, ac = b - a, c - a
    ap, bp, cp = p - a, p - b, p - c
    d1, d2, d3, d4, d5, d6 = dot(ab, ap), dot(ac, ap), dot(ab, bp), dot(ac, bp), dot(ab, cp), dot(ac, cp)
    va, vb, vc = d3 * d6 - d5 * d4, d5 * d2 - d1 * d6, d1 * d4 - d3 * d2
    with np.errstate(divide='ignore', invalid='ignore'):   # a region's formula may divide by 0 where the region does not hold
        den = 1.0 / (va + vb + vc)
        q = a + ab * (vb * den) + ac * (vc * den)                                                        # the face
        e, f = d4 - d3, d5 - d6
        q = np.where((va <= 0) & (e >= 0) & (f >= 0), b + e / (e + f) * (c - b), q)                      # edge bc
        q = np.where((vb <= 0) & (d2 >= 0) & (d6 <= 0), a + d2 / (d2 - d6) * ac, q)                      # edge ac
        q = np.where((d6 >= 0) & (d5 <= d6), c, q)
        q = np.where((vc <= 0) & (d1 >= 0) & (d3 <= 0), a + d1 / (d1 - d3) * ab, q)                      # edge ab
    q = np.where((d3 >= 0) & (d4 <= d3), b, q)
    return np.where((d1 <= 0) & (d2 <= 0), a, q)


def first_nearest(p, q, counts):
    """p and q hold pairs (point, candidate) in groups of counts[g] pairs, shape (3, n). For each group: (number of its first pair with the least
    math.dist, that distance).

    Triangles that share the nearest corner or edge are about equally near and their normals differ, so the winner must not hang on numpy's rounding:
    the pairs within rounding of a group's least squared distance are compared with math.dist."""
    import numpy as np
    d = p - q
    d2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2]
    starts = np.cumsum(counts) - counts
    close = np.flatnonzero(d2 <= np.repeat(np.minimum.reduceat(d2, starts) * (1 + 1e-9), counts))
    best = [(None, math.inf)] * len(counts)
    group = np.searchsorted(starts, close, side='right') - 1
    for pair, g, a, b in zip(close.tolist(), group.tolist(), p[:, close].T.tolist(), q[:, close].T.tolist()):
        dist = math.dist(a, b)
        if dist < best[g][1]:
            best[g] = (pair, dist)
    return best


class SkinWrap:
    """Nearest-point queries on a head's face skin: where on the skin a point is closest, and which way the skin faces there.
    Used to lay a borrowed style on another face the way it lies on the face it was made for (see transplant)."""
    CELL = 0.012
    BATCH = 256     # points per numpy pass: about 25000 point and triangle pairs, whose arrays stay in the processor's cache

    def __init__(self, head):
        best = max((m for m in head.meshes if m[1] == 0x4001), key=lambda m: head.vbs[m[2]]['count'])
        vb, ib = head.vbs[best[2]], head.ibs[best[3]]
        pts = [struct.unpack_from('<3f', head.vd, vb['off'] + k * vb['stride']) for k in range(vb['count'])]
        idx = struct.unpack_from('<%dH' % ib['count'], head.vd, ib['off'])
        cx = sum(p[0] for p in pts) / len(pts)
        cy = sum(p[1] for p in pts) / len(pts)
        cz = sum(p[2] for p in pts) / len(pts)
        self.tris = []
        for i in range(0, len(idx) - 2, 3):
            a, b, c = pts[idx[i]], pts[idx[i + 1]], pts[idx[i + 2]]
            u, v = [b[k] - a[k] for k in range(3)], [c[k] - a[k] for k in range(3)]
            n = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
            ln = math.sqrt(sum(x * x for x in n))
            if ln < 1e-12:
                continue
            n = tuple(x / ln for x in n)
            mid = tuple((a[k] + b[k] + c[k]) / 3 for k in range(3))
            if sum(n[k] * (mid[k] - (cx, cy, cz)[k]) for k in range(3)) < 0:   # the skin faces away from the middle of the head
                n = tuple(-x for x in n)
            rad = max(math.dist(mid, q) for q in (a, b, c))
            self.tris.append((a, b, c, n, mid, rad))
        # a grid over the triangles' boxes, so a query near the skin looks at a few triangles only
        self.cells = {}
        for t, (a, b, c, n, mid, rad) in enumerate(self.tris):
            lo = [int(math.floor(min(q[k] for q in (a, b, c)) / self.CELL)) for k in range(3)]
            hi = [int(math.floor(max(q[k] for q in (a, b, c)) / self.CELL)) for k in range(3)]
            for ix in range(lo[0], hi[0] + 1):
                for iy in range(lo[1], hi[1] + 1):
                    for iz in range(lo[2], hi[2] + 1):
                        self.cells.setdefault((ix, iy, iz), []).append(t)
        self._near, self._corners = {}, None

    def _candidates(self, cell):
        """The numbers of the triangles in `cell` and the 26 around it. Their order, the iteration order of a set of the numbers, decides which of two equally
        near triangles answers."""
        found = self._near.get(cell)
        if found is None:
            ix, iy, iz = cell
            near = set()
            for dx in (-1, 0, 1):
                for dy in (-1, 0, 1):
                    for dz in (-1, 0, 1):
                        near.update(self.cells.get((ix + dx, iy + dy, iz + dz), ()))
            found = self._near[cell] = list(near)
        return found

    def _search(self, points, lists):
        """nearest() of each point among the triangles numbered in its list, None for an empty list."""
        import numpy as np
        out = [None] * len(points)
        some = [i for i, x in enumerate(lists) if len(x)]
        if not some:
            return out
        counts = np.array([len(lists[i]) for i in some])
        tri = np.fromiter(itertools.chain.from_iterable(lists[i] for i in some), np.intp, int(counts.sum()))
        p = np.repeat(np.array([points[i] for i in some]), counts, axis=0).T
        q = closest_points(p, *(np.take(x, tri, axis=1) for x in self._corners))
        for i, (pair, d) in zip(some, first_nearest(p, q, counts)):
            out[i] = (tuple(q[:, pair].tolist()), self.tris[tri[pair]][3], d)
        return out

    def nearest_all(self, points):
        """(closest point on the skin, the skin's normal there, distance) for every point of the list. The points are worked out together with numpy."""
        import numpy as np
        if self._corners is None:
            self._corners = [np.array([t[k] for t in self.tris]).T for k in range(3)]
        near = [self._candidates(tuple(int(math.floor(p[k] / self.CELL)) for k in range(3))) for p in points]
        out = []
        for at in range(0, len(points), self.BATCH):
            out += self._search(points[at:at + self.BATCH], near[at:at + self.BATCH])
        everything = range(len(self.tris))
        for i, hit in enumerate(out):
            if hit is None or hit[2] > self.CELL:   # something outside the neighbouring cells can be closer
                out[i] = self._search([points[i]], [[*near[i], *everything]])[0]
        return out

    def nearest(self, p):
        """(closest point on the skin, the skin's normal there, distance)"""
        return self.nearest_all([p])[0]


@dataclasses.dataclass(frozen=True)
class Placement:
    """How a borrowed style is laid on another face. The defaults are the values the styles were tuned with; lengths are in metres.

    Each vertex keeps its distance from the skin of the face the style was made for, on the skin of the face it is put on."""
    wrap: float = 0.0012        # added to that distance, so the shape does not sink into the skin between its vertices
    wrap_clear: float = 0.0003  # the least distance from the skin that the middle of a triangle and of its edges keeps; vertices are lifted to keep it
    smooth: float = 1e-5        # smoothing of the field that carries a shape from one face to another (0 = each vertex is placed on its own)
    smooth_fix: float = 0.006   # the most a vertex is moved along the skin's normal after the smooth field
    mouth: bool = True          # move a shape up or down by the difference of the two faces' mouth heights (MOUTH, MOUTH_B)
    stretch: bool = True        # stretch a beard from the chin so that its top follows the lower lip (MOUTH_B), instead of moving it as a whole
    beard_shrink: float = 0.98  # a beard's height above the chin is multiplied by this after the lip stretch (below 1 moves its top away from the lower lip)
    beard_drop: float = 0.0     # extra distance every beard is moved down
    end_trim: float = 0.004     # the rear end of every beard (each side's last stretch behind the jaw) is cut off this far
    rear_rise: float = 0.014    # the rear end of the strip beards (REAR_DONORS) is lifted up the jaw by up to this much (0 = off)
    subdivide: int = 2          # every borrowed triangle is cut into 4**n, so the shape follows the curve of the face instead of cutting through it


# How high the mouth sits on each head, in metres above face 6's. The heads share their chin, but the mouth and the nose above it sit
# 1.8 cm higher on faces 2 and 3 than on face 6, and each facial hair shape is made for the mouth of its own face; on another face it is
# moved by the difference of the two heads' values. Measured by sliding each shape's patch of skin over the other face's skin until the
# depth maps agree (the rest after that is 1.5 to 2.5 mm for the mustaches), then the 42 pair results solved for one value per head.
MOUTH = {'fc111002': 0.0034, 'fc121001': 0.0113, 'fc121002': 0.0172, 'fc121003': 0.0181, 'fc131001': 0.0140, 'fc131002': 0.0129, 'fc131003': 0.0}
# the same for the beards: the height of the lower lip (the beard hangs from it), measured on the middle line of each head; the mustaches follow the
# nose and the upper lip (MOUTH). The two differ by up to 4 mm from face to face, and a beard that follows the nose-based value starts on the lower lip.
MOUTH_B = {'fc181060': 0.0080, 'fc181030': 0.0080, 'fc111002': 0.0010, 'fc121001': 0.0080, 'fc121002': 0.0140, 'fc121003': 0.0140, 'fc131001': 0.0100, 'fc131002': 0.0100, 'fc131003': 0.0}
CHIN_Y = 1.5395        # the height of the chin underside, the same on every head
LIP_FROM_CHIN = 0.0665 # lower lip above the chin on face 6
GOATEE = 'fc181060'    # the NPC goatee: see transplant
# The strip beards (1, 2 and 6: a thin band along the jaw) run level under the jaw for 6 cm and only turn up at the very end, where the skin's own jaw
# line climbs gradually toward the ear, so on another face the rear half hung straight back under the jaw. Behind REAR_START (z, metres; the chin is at
# about +0.06) every vertex of those beards is lifted by up to Placement.rear_rise at REAR_END, along a smooth curve, and put back on the skin there.
REAR_DONORS = ('fc121001', 'fc121002', 'fc131003')
REAR_START = 0.030
REAR_END = -0.035
# The beards that hung as a dark flap under the jaw: {recipient head: the donor heads of those beards} (faces 2, 4 and 5). The rules that place a
# vertex by the foremost skin at its new height fail under the chin: a few millimetres lower, the foremost skin is the neck, which pushed vertices
# back by up to 5 cm. These beards skip those rules there (front_z, depth_shift) and go to the nearest skin instead. The other borrowed beards keep
# the rules, which show no flap on them and which their shapes were tuned with.
NO_UNDERSIDE_SHIFT = {'fc121002': ('fc121001', 'fc131001', 'fc131003'), 'fc131001': ('fc121001', 'fc131003'),
                      'fc131002': ('fc121001', 'fc121002', 'fc131001', 'fc181030')}
UNDERSIDE_NY = -0.5    # the skin faces down where the y of its normal is below this
UNDERSIDE_BELOW_LIP = 0.025  # and lies at least this far under the lower lip, whose own underside also faces down


def under_chin(point, normal, lip):
    """Whether a point of the donor, whose skin there has `normal`, lies under the chin or the jaw; `lip` is the height of the donor's lower lip."""
    return normal[1] < UNDERSIDE_NY and point[1] < lip - UNDERSIDE_BELOW_LIP


def front_z(skin_r, x, y, normal, under):
    """The z of the recipient's foremost skin above (x, y), for a vertex whose donor skin (with `normal`) faces front; None where that rule does not
    apply, and under the chin of the beards of NO_UNDERSIDE_SHIFT (`under`)."""
    return front_depth(skin_r, x, y) if normal[2] > 0.3 and not under else None


def depth_shift(skin_r, skin_d, point, dy, under):
    """How far in z a point of the donor's skin moves when the shape goes dy up: the difference between the foremost skin of the recipient at the new
    height and of the donor at the old one, at most 3 cm. 0 under the chin of the beards of NO_UNDERSIDE_SHIFT (`under`)."""
    if under:
        return 0.0
    zr, zd = front_depth(skin_r, point[0], point[1] + dy), front_depth(skin_d, point[0], point[1])
    return 0.0 if zr is None or zd is None else max(-0.03, min(0.03, zr - zd))


def subdivide(verts, tris, levels):
    """Splits every triangle into four, `levels` times: verts {key: 36 vertex bytes}, tris [(key, key, key)].

    A flat triangle between two vertices of a curved face lies under the skin between them; with the edges cut into 2**levels
    parts every vertex is moved to the face's surface on its own, so the shape follows the curve. The middle of an edge takes
    the first end's vertex (weights, normal) and the average position.
    """
    verts = dict(verts)
    nxt = max(verts) + 1
    for _ in range(levels):
        mid, out = {}, []

        def middle(a, b):
            nonlocal nxt
            k = (min(a, b), max(a, b))
            if k not in mid:
                v = bytearray(verts[k[0]])
                pa, pb = struct.unpack_from('<3f', verts[k[0]], 0), struct.unpack_from('<3f', verts[k[1]], 0)
                struct.pack_into('<3f', v, 0, *[(x + y) / 2 for x, y in zip(pa, pb)])
                # texture coordinates (two floats at 16) and the two packed direction words (signed bytes x, y, z, w at 28 and 32) are averaged too
                ta, tb = struct.unpack_from('<2f', verts[k[0]], 16), struct.unpack_from('<2f', verts[k[1]], 16)
                struct.pack_into('<2f', v, 16, *[(x + y) / 2 for x, y in zip(ta, tb)])
                for at in (28, 32):
                    na, nb = struct.unpack_from('<3b', verts[k[0]], at), struct.unpack_from('<3b', verts[k[1]], at)
                    m = [x + y for x, y in zip(na, nb)]
                    ln = math.sqrt(sum(c * c for c in m))
                    if ln > 1e-6:
                        la = math.sqrt(sum(c * c for c in na)) or 127.0
                        struct.pack_into('<3b', v, at, *[max(-127, min(127, int(round(c / ln * la)))) for c in m])
                mid[k] = nxt
                verts[nxt] = v
                nxt += 1
            return mid[k]
        for a, b, c in tris:
            ab, bc, ca = middle(a, b), middle(b, c), middle(c, a)
            out += [(a, ab, ca), (ab, b, bc), (ca, bc, c), (ab, bc, ca)]
        tris = out
    return verts, tris


def thin_plate_field(points, values, smoothing):
    """The thin-plate spline with a linear part through `values` at `points` (both (n, 3) arrays), as a function of an (m, 3) array of points. `smoothing`
    is added to the kernel's diagonal: above 0 the field passes near the values instead of through them."""
    import numpy as np
    lo, hi = points.min(axis=0), points.max(axis=0)
    shift, scale = (hi + lo) / 2, (hi - lo) / 2
    scale[scale == 0] = 1.0

    def kernel(x):   # r^2 log r between every point of x and every point of the spline, 0 at r = 0
        r = np.sqrt(((x[:, None, :] - points[None, :, :]) ** 2).sum(axis=2))
        return r * r * np.log(np.where(r > 0, r, 1.0))

    def linear(x):   # 1, x, y, z, with the coordinates brought to -1..1 over the points, which keeps the system well conditioned
        return np.hstack((np.ones((len(x), 1)), (x - shift) / scale))

    n = len(points)
    lhs = np.zeros((n + 4, n + 4))
    lhs[:n, :n] = kernel(points) + smoothing * np.eye(n)
    lhs[:n, n:] = linear(points)
    lhs[n:, :n] = linear(points).T
    weights = np.linalg.solve(lhs, np.vstack((values, np.zeros((4, values.shape[1])))))
    return lambda x: np.hstack((kernel(x), linear(x))) @ weights


def chin_front(head):
    """The height of the bottom of the chin's front (the lowest skin point on the middle line more than 45 mm forward): it differs by up to 17 mm between the heads
    (face 2 1.5729 m, face 6 1.5560 m), unlike the chin's underside at the neck (CHIN_Y), which the beards must not be anchored on."""
    if not hasattr(head, '_chin_front'):
        best = max((m for m in head.meshes if m[1] == 0x4001), key=lambda m: head.vbs[m[2]]['count'])
        vb = head.vbs[best[2]]
        pts = [struct.unpack_from('<3f', head.vd, vb['off'] + k * vb['stride']) for k in range(vb['count'])]
        head._chin_front = min(p[1] for p in pts if abs(p[0]) < 0.015 and p[2] > 0.045 and p[1] > 1.50)
    return head._chin_front


def uv_transfer(src, mesh, dy=0.0):
    """A function (x, y, z) -> texture coordinate: the coordinate of the nearest point of the draw `mesh` of head `src` (its triangles' coordinates blended by
    where the nearest point lies), for a point shifted by dy in height. The points of another head's shape get the texture layout of a shape that sits where they do."""
    vb, ib = src.vbs[src.meshes[mesh][2]], src.ibs[src.meshes[mesh][3]]
    require(vb['attrs'][2] == (5, 8), 'the vertices of the mesh to take texture coordinates from have no 2 float texture coordinate as their third attribute')
    idx = struct.unpack_from('<%dH' % ib['count'], src.vd, ib['off'])
    pos = {k: struct.unpack_from('<3f', src.vd, vb['off'] + k * vb['stride']) for k in set(idx)}
    uv = {k: struct.unpack_from('<2f', src.vd, vb['off'] + k * vb['stride'] + 16) for k in set(idx)}
    tris = [tuple(idx[i:i + 3]) for i in range(0, len(idx) - 2, 3)]
    corners = []

    def at(p):
        import numpy as np
        if not corners:
            corners.extend(np.array([pos[t[k]] for t in tris]).T for k in range(3))
        p = (p[0], p[1] + dy, p[2])
        every = np.repeat(np.array(p)[:, None], len(tris), axis=1)
        near = closest_points(every, *corners)
        (n, _), = first_nearest(every, near, np.array([len(tris)]))
        t, q = tris[n], tuple(near[:, n].tolist())
        a, b, c = (pos[k] for k in t)
        v0, v1, v2 = [b[i] - a[i] for i in range(3)], [c[i] - a[i] for i in range(3)], [q[i] - a[i] for i in range(3)]
        d00, d01, d11 = sum(x * x for x in v0), sum(x * y for x, y in zip(v0, v1)), sum(x * x for x in v1)
        d20, d21 = sum(x * y for x, y in zip(v2, v0)), sum(x * y for x, y in zip(v2, v1))
        den = d00 * d11 - d01 * d01
        if abs(den) < 1e-18:
            return uv[t[0]]
        wv, ww = (d11 * d20 - d01 * d21) / den, (d00 * d21 - d01 * d20) / den
        wu = 1.0 - wv - ww
        return tuple(wu * uv[t[0]][i] + wv * uv[t[1]][i] + ww * uv[t[2]][i] for i in range(2))
    return at


def lift_samples(places, t):
    """The middle of triangle t and the middles of its three edges, its vertices being where `places` has them."""
    pts = [places[k] for k in t]
    return [tuple(sum(q[a] for q in pts) / 3 for a in range(3))] + [tuple((pts[i][a] + pts[(i + 1) % 3][a]) / 2 for a in range(3)) for i in range(3)]


def transplant(recipient, parts, aliases, material, cfg, w_in=None, add_tex=()):
    """Returns (wimdo, wismt) of `recipient` with facial-hair meshes added.

    cfg: the Placement that says how the borrowed shapes are laid on the recipient's face.
    parts: dicts {D: donor head, mesh: its mesh index, comps: the components (name, bone, a, b) the draw belongs to}; the donor's vertices are added to the recipient and one mesh entry per component refers to them.
    aliases: (the recipient's own mesh index, comps): more mesh entries on the buffers and material the mesh already has.
    The added draws use the part's own 'material' entry (a material added to the recipient, which wears the donor's own texture; the
    donor's texture coordinates stay), or the recipient's material number `material`. w_in is the recipient's wimdo with the materials that were added to it (add_donor_materials);
    add_tex lists the donor textures those materials use, as (donor head, texture index) in the order of their new indices.
    """
    R = recipient
    # a donor draw sits on the donor's face surface; the recipient's face is shaped differently (face 0's upper lip lies up to
    # 2 cm behind face 3's), so every added vertex moves along z by the difference of the two surfaces at its (x, y)
    skin_r = skin_surface(R)
    wrap_r = SkinWrap(R)
    w, vd = bytearray(w_in if w_in is not None else R.w), bytearray(R.vd)
    donor_cache = {}

    def donor_info(D):
        if id(D) not in donor_cache:
            donor_cache[id(D)] = ({i: R.bone_names.index(n) for i, n in enumerate(D.bone_names) if n in R.bone_names}, skin_surface(D), SkinWrap(D))
        return donor_cache[id(D)]

    wbi = list(struct.unpack_from('<6H', vd, 16))
    vb_desc = [struct.unpack_from('<6I', vd, u32(vd, 0) + 24 * i) for i in range(len(R.vbs))]
    ib_desc = [struct.unpack_from('<IIHH', vd, u32(vd, 8) + 12 * i) for i in range(len(R.ibs))]
    ends = [0x1000]
    for v in R.vbs:
        ends += [v['off'] + v['count'] * v['stride'], v['aoff'] + 4 * len(v['attrs'])]
    ends += [v['off'] + v['count'] * 2 for v in R.ibs]
    pos = align(max(ends), 16)
    writes = []

    def place(data):
        nonlocal pos
        at = pos
        writes.append((at, bytes(data)))
        pos = align(at + len(data), 16)
        return at

    # donor weight entries are appended to the recipient's weight buffer, with the bone bytes mapped by name
    added, remap = {}, {}

    def weight(D, bone_map, slot, old):
        if (id(D), slot, old) in remap:
            return remap[(id(D), slot, old)]
        src = D.vbs[struct.unpack_from('<6H', D.vd, 16)[slot]]
        raw = bytearray(D.vd[src['off'] + 16 * old:src['off'] + 16 * old + 16])
        for k in range(12, 16):
            if raw[k] in bone_map:
                raw[k] = bone_map[raw[k]]
            elif raw[k]:
                raise ValueError('bone %s is not in %s' % (D.bone_names[raw[k]], R.name))
        base = R.vbs[wbi[slot]]['count'] + len(added.setdefault(slot, bytearray())) // 16
        added[slot] += raw
        remap[(id(D), slot, old)] = base
        return base

    exts, new_meshes = list(R.ext), []

    def ext_index(comp):
        names = [e[:2] for e in exts]
        if comp[:2] not in names:
            exts.append(comp)
            names.append(comp[:2])
        return names.index(comp[:2])

    for P in parts:
        D, part = P['D'], P['mesh']
        bone_map, skin_d, wrap_d = donor_info(D)
        me = D.meshes[part]
        vb, ib = D.vbs[me[2]], D.ibs[me[3]]
        idx = struct.unpack_from('<%dH' % ib['count'], D.vd, ib['off'])
        raw_verts = {k: bytearray(D.vd[vb['off'] + k * vb['stride']:vb['off'] + (k + 1) * vb['stride']]) for k in set(idx)}
        orig_keys = sorted(raw_verts)
        if cfg.subdivide:   # a borrowed shape: cut into small triangles so it can follow the recipient's face
            raw_verts, tris = subdivide(raw_verts, [tuple(idx[i:i + 3]) for i in range(0, len(idx) - 2, 3)], cfg.subdivide)
            idx = [k for t in tris for k in t]
            if len(raw_verts) >= 65536:
                raise SystemExit('%s: a %s mesh cut %d times has %d vertices, more than a 16 bit index reaches; use a lower --subdivide' % (R.name, D.name, cfg.subdivide, len(raw_verts)))
        used = sorted(raw_verts)
        slot = WEIGHT_SLOT[me[1]]
        wrapped = {}
        # each vertex goes to the point of the recipient's skin that is closest to the point of the donor's skin it lies on, at the same distance
        # from the skin (the donor's styles lie 0.4 to 0.8 mm off it) plus cfg.wrap
        # the mouth of the recipient is higher or lower than the donor's: the shape moves up or down by the difference (MOUTH) first
        is_beard = P['comps'][0][0].startswith('hige') and P['comps'][0][0][4:5] == 'D'
        table = MOUTH_B if is_beard else MOUTH
        dy = (table.get(R.name, 0.0) - table.get(D.name, 0.0) - (cfg.beard_drop if is_beard else 0.0)) if cfg.mouth else 0.0
        if is_beard and cfg.stretch and cfg.mouth:
            # the beard is stretched between the bottom of the chin's front and the lower lip of each face, so it ends on the tip of the chin of the recipient as it does on
            # the donor's, and starts under the lower lip as it does there
            chin_d, chin_r = chin_front(D), chin_front(R)
            lip_d = CHIN_Y + LIP_FROM_CHIN + MOUTH_B.get(D.name, 0.0)
            lip_r = CHIN_Y + LIP_FROM_CHIN + MOUTH_B.get(R.name, 0.0)
            sc = (lip_r - chin_r) / (lip_d - chin_d) * cfg.beard_shrink

            def dyf(y):
                return chin_r + (y - chin_d) * sc - y - cfg.beard_drop
        else:
            def dyf(y):
                return dy
        hold_underside = is_beard and D.name in NO_UNDERSIDE_SHIFT.get(R.name, ())
        # every nearest-point search of the donor's and the recipient's skin takes a whole list of points (SkinWrap.nearest_all), which is many times faster
        # than one point at a time
        own = {k: struct.unpack_from('<3f', raw_verts[k], 0) for k in used}
        on_donor = dict(zip(used, wrap_d.nearest_all([own[k] for k in used])))
        off_of, front_of, seeks = {}, {}, {}
        for k in used:
            p = own[k]
            qd, nd, _ = on_donor[k]
            off = sum((p[a] - qd[a]) * nd[a] for a in range(3))
            off = off_of[k] = max(0.0, min(0.01, off)) + cfg.wrap
            under = hold_underside and under_chin(p, nd, CHIN_Y + LIP_FROM_CHIN + MOUTH_B[D.name])
            # where the donor's skin faces front (the mouth and chin front) the vertex stays at its (x, y) and rides the recipient's surface
            # there: the nearest point would slide it into a crease of a differently shaped face. Elsewhere it goes to the nearest point. Between
            # the two (normal z 0.3 to 0.7) the two places are blended, so the shape has no step where one rule hands over to the other (a step
            # tore the beard open and the skin showed through)
            zr = front_z(skin_r, p[0], p[1] + dyf(p[1]), nd, under)
            wt = 0.0
            if zr is not None:
                t = min(1.0, max(0.0, (nd[2] - 0.3) / 0.4))
                wt = t * t * (3 - 2 * t)
            front_of[k] = (wt, (p[0], p[1] + dyf(p[1]), zr + off) if zr is not None else None)
            if wt < 1.0:
                qs = qd
                if abs(dyf(qd[1])) > 0.0005:
                    dz = depth_shift(skin_r, skin_d, qd, dyf(qd[1]), under)
                    qs = (qd[0], qd[1] + dyf(qd[1]), qd[2] + dz)
                seeks[k] = qs
        found = dict(zip(seeks, wrap_r.nearest_all(list(seeks.values()))))
        for k in used:
            wt, front = front_of[k]
            near = None
            if k in found:
                qr, nr, _ = found[k]
                near = tuple(qr[a] + nr[a] * off_of[k] for a in range(3))
            if front is None:
                wrapped[k] = near
            elif near is None:
                wrapped[k] = front
            else:
                wrapped[k] = tuple(near[a] * (1 - wt) + front[a] * wt for a in range(3))
        # a vertex that ended up floating (more than 0.8 mm farther off the recipient's skin than it was off the donor's: the donor's sideburn
        # reaches over the jaw into a place where the recipient's face is further in) is put back on the skin at its own distance; left alone it
        # hung in the air as a dark shelf
        for k, (qs, ns, _) in zip(used, wrap_r.nearest_all([wrapped[k] for k in used])):
            offk = off_of[k]
            sd = sum((wrapped[k][a] - qs[a]) * ns[a] for a in range(3))
            if sd > offk + 0.0008:
                wrapped[k] = tuple(qs[a] + ns[a] * offk for a in range(3))
        # the places above come from rules that treat each vertex alone, so neighbours can land at different distances apart than they were: the
        # hair of a beard came out stretched into streaks behind the jaw and cracks opened along the lower rim. The shape is carried over by one smooth
        # field instead: a thin-plate spline through the places of the original (not cut) vertices, smoothed so it cannot follow every jump, then the
        # vertices are only nudged (at most 3 mm) along the skin's normal to the distance they had from the donor's skin.
        if cfg.smooth > 0:
            import numpy as np
            p0 = np.array([own[k] for k in orig_keys])
            w0 = np.array([wrapped[k] for k in orig_keys])
            field = thin_plate_field(p0, w0 - p0, cfg.smooth)
            pa = np.array([own[k] for k in used])
            moved_to = [tuple(q) for q in (pa + field(pa)).tolist()]
            for k, q, (qs, ns, _) in zip(used, moved_to, wrap_r.nearest_all(moved_to)):
                # off_of[k] again, but added up term by term: sum() can round the last bit differently, and where the vertex is equally near two triangles
                # of the skin that bit decides which one places it
                p, (qd, nd, _) = own[k], on_donor[k]
                offk = max(0.0, min(0.01, (p[0] - qd[0]) * nd[0] + (p[1] - qd[1]) * nd[1] + (p[2] - qd[2]) * nd[2])) + cfg.wrap
                sd = sum((q[a] - qs[a]) * ns[a] for a in range(3))
                err = max(-cfg.smooth_fix, min(cfg.smooth_fix, offk - sd))
                wrapped[k] = tuple(q[a] + ns[a] * err for a in range(3))
        if is_beard and cfg.rear_rise > 0 and D.name in REAR_DONORS:
            rear, raised = [], []
            for k in used:
                px, py, pz = wrapped[k]
                if abs(px) < 0.02 or pz >= REAR_START:
                    continue
                t = min(1.0, (REAR_START - pz) / (REAR_START - REAR_END))
                t = t * t * (3 - 2 * t)
                rear.append(k)
                raised.append((px, py + cfg.rear_rise * t, pz))
            for k, (qs0, ns0, _), (qs, ns, _) in zip(rear, wrap_r.nearest_all([wrapped[k] for k in rear]), wrap_r.nearest_all(raised)):
                px, py, pz = wrapped[k]
                sd0 = max(0.0, (px - qs0[0]) * ns0[0] + (py - qs0[1]) * ns0[1] + (pz - qs0[2]) * ns0[2])
                wrapped[k] = tuple(qs[a] + ns[a] * sd0 for a in range(3))
        # a flat triangle between vertices of a curved face dips under the skin between them: where the middle of a triangle or of one of its
        # edges is closer than cfg.wrap_clear to the skin (or under it), its three vertices are lifted off the skin by the difference
        tri_list = [tuple(idx[i:i + 3]) for i in range(0, len(idx) - 2, 3)]
        lifted = {k: 0.0 for k in used}
        for _ in range(12):
            moved = False
            # the samples of all triangles are looked up together; a triangle with a vertex lifted earlier in this pass is looked up again, from where the
            # vertex is now
            samples = [smp for t in tri_list for smp in lift_samples(wrapped, t)]
            found = wrap_r.nearest_all(samples)
            changed = set()
            for n, t in enumerate(tri_list):
                if changed.isdisjoint(t):
                    here, hits = samples[4 * n:4 * n + 4], found[4 * n:4 * n + 4]
                else:
                    here = lift_samples(wrapped, t)
                    hits = wrap_r.nearest_all(here)
                for smp, (qs, ns, _) in zip(here, hits):
                    sd = sum((smp[a] - qs[a]) * ns[a] for a in range(3))
                    if sd < cfg.wrap_clear:
                        lift = cfg.wrap_clear - sd
                        for k in t:
                            step = min(lift, 0.0015 - lifted[k])
                            if step > 1e-6:
                                wrapped[k] = tuple(wrapped[k][a] + ns[a] * step for a in range(3))
                                lifted[k] += step
                                changed.add(k)
                                moved = True
            if not moved:
                break
        # the NPC goatee is a small patch of hair whose underside, laid on the underside of another chin, crumples into a flap that hangs behind the chin:
        # the triangles that lie wholly on skin facing down (normal y below -0.6) are left out of it (they are only the part under the chin)
        if D.name == GOATEE:
            nrm_y = {k: hit[1][1] for k, hit in zip(used, wrap_r.nearest_all([wrapped[k] for k in used]))}
            keep = [tuple(idx[i:i + 3]) for i in range(0, len(idx) - 2, 3)]
            keep = [tr for tr in keep if not all(nrm_y[k] < -0.6 for k in tr)]
            # the cut leaves a second, smaller island of triangles hanging under the jaw on the neck: only the largest connected piece is kept
            parent = {}

            def find(a):
                while parent.setdefault(a, a) != a:
                    parent[a] = parent[parent[a]]
                    a = parent[a]
                return a
            for tr in keep:
                parent[find(tr[0])] = find(tr[1])
                parent[find(tr[1])] = find(tr[2])
            size = {}
            for tr in keep:
                size[find(tr[0])] = size.get(find(tr[0]), 0) + 1
            biggest = max(size.values())
            idx = [k for tr in keep if size[find(tr[0])] >= biggest * 0.5 for k in tr]
        if cfg.end_trim > 0 and is_beard and D.name != GOATEE:
            tris = [tuple(idx[i:i + 3]) for i in range(0, len(idx) - 2, 3)]
            for side in (1, -1):
                zs = [wrapped[k][2] for k in used if side * wrapped[k][0] > 0.02]
                if zs:
                    z0 = min(zs) + cfg.end_trim
                    tris = [tr for tr in tris if not all(side * wrapped[k][0] > 0.02 and wrapped[k][2] < z0 for k in tr)]
            idx = [k for tr in tris for k in tr]
        # vertices no triangle uses any more (after the cuts above) are not written
        used = sorted(set(idx))
        local = {o: n for n, o in enumerate(used)}
        verts = bytearray()
        require(vb['attrs'][0] == (0, 12) and vb['attrs'][1] == (3, 4), 'the vertices of a facial hair mesh do not start with a position and a weight index')
        require(not P.get('uv_const') or vb['attrs'][2] == (5, 8), 'the vertices of a facial hair mesh have no 2 float texture coordinate as their third attribute')
        for k in used:
            v = bytearray(raw_verts[k])
            put32(v, 12, weight(D, bone_map, slot, u32(v, 12)))
            struct.pack_into('<3f', v, 0, *wrapped[k])
            if P.get('uv_const'):
                struct.pack_into('<2f', v, 16, *P['uv_const'](struct.unpack_from('<3f', raw_verts[k], 0)))
            verts += v
        aoff = place(b''.join(struct.pack('<HH', t, s) for t, s in vb['attrs']))
        vb_desc.append((place(verts), len(used), vb['stride'], aoff, len(vb['attrs']), 0))
        for comp in P['comps']:
            # every mesh has an index buffer of its own: the game keeps per-index-buffer state, and two meshes on one buffer made it crash
            ib_desc.append((place(struct.pack('<%dH' % len(idx), *[local[i] for i in idx])), len(idx), 0, 0))
            raw = list(me)
            raw[0] |= 0x100   # a facial-hair draw (an NPC's beard mesh is a plain one)
            raw[2], raw[3], raw[5] = len(vb_desc) - 1, len(ib_desc) - 1, P.get('material', material)
            raw[8] = (raw[8] & ~0xff0000) | (ext_index(comp) << 16)
            raw[10] = 0
            new_meshes.append(raw)
    for mesh, comps in aliases:
        for comp in comps:
            raw = list(R.meshes[mesh])
            src = R.ibs[raw[3]]
            ib_desc.append((place(bytes(R.vd[src['off']:src['off'] + src['count'] * 2])), src['count'], src['a'], src['b']))
            raw[3] = len(ib_desc) - 1
            raw[8] = (raw[8] & ~0xff0000) | (ext_index(comp) << 16)
            new_meshes.append(raw)
    for slot, extra in added.items():
        old = R.vbs[wbi[slot]]
        data = bytes(R.vd[old['off']:old['off'] + old['count'] * 16]) + bytes(extra)
        vb_desc.append((place(data), old['count'] + len(extra) // 16, 16, old['aoff'], 2, 0))
        wbi[slot] = len(vb_desc) - 1

    # the vertex region (stream entry 0) grows in 0x1000 steps; the shader and low-texture regions move up with it
    entries = [list(e) for e in R.entries]
    delta = max(0, align(pos, 0x1000) - entries[0][1])
    if delta:
        vd[entries[0][1]:entries[0][1]] = b'\0' * delta
        entries[0][1] += delta
        for e in entries[1:]:
            e[0] += delta
    for at, data in writes:
        vd[at:at + len(data)] = data
    hdr_end = 0x30 + 24 * len(R.vbs) + 12 * len(R.ibs)
    require(not any(vd[hdr_end:0x1000]), 'the vertex stream does not have free space after its header')
    vbo = align(hdr_end, 16)
    ibo = align(vbo + 24 * len(vb_desc), 16)
    require(ibo + 12 * len(ib_desc) <= 0x1000, 'the buffer descriptions of the extended model do not fit in the vertex stream header')
    for i, t in enumerate(vb_desc):
        struct.pack_into('<6I', vd, vbo + 24 * i, *t)
    for i, t in enumerate(ib_desc):
        struct.pack_into('<IIHH', vd, ibo + 12 * i, *t)
    for o, v in ((0, vbo), (4, len(vb_desc)), (8, ibo), (12, len(ib_desc))):
        put32(vd, o, v)
    struct.pack_into('<6H', vd, 16, *wbi)

    def alloc(data, al=4):
        while len(w) % al:
            w.append(0)
        at = len(w)
        w.extend(data)
        return at

    m = R.models
    if len(exts) != len(R.ext):
        arr = bytearray()
        for name, bone, a, b in exts:
            arr += struct.pack('<IIII', alloc(name.encode() + b'\0', 1) - m, alloc(bone.encode() + b'\0', 1) - m, a, b)
        put32(w, m + 112, alloc(bytes(arr)) - m)
        put32(w, m + 116, len(exts))
    old = bytearray(w[m + u32(w, R.model_at):m + u32(w, R.model_at) + 64 * len(R.meshes)])
    for raw in new_meshes:
        old += struct.pack('<16I', *raw)
    put32(w, R.model_at, alloc(bytes(old)) - m)
    put32(w, R.model_at + 4, len(old) // 64)
    require(u32(w, m + 92) == len(R.ibs), 'the model\'s index buffer count word does not match its index buffers')   # the game sizes its per-index-buffer arrays by this word
    put32(w, m + 92, len(ib_desc))

    # the textures of other heads that the added materials use: each donor's small Mibl goes to the end of the low-resolution region, and the texture
    # tables of the streaming block (the low textures, the indices of the full-size ones, the chr/tex names with their sizes) get one entry each, so the
    # game streams the donor's full-size texture by its name (the files of chr/tex/nx are shared by all models). The block itself stays where it is
    # (the game takes its size from the distance to the next block, and its tail holds more structures); the three tables move to the end of the file
    sb = R.streaming
    hdr_len = R.xbc_pos - 0x10
    blk = bytearray(R.w[sb:sb + hdr_len])
    if add_tex:
        ti_c, ti_o, lt_p, ct_c, ct_o = u32(blk, 0x34), u32(blk, 0x38), u32(blk, 0x3c), u32(blk, 0x44), u32(blk, 0x48)
        ti = [struct.unpack_from('<H', blk, ti_o + 2 * i)[0] for i in range(ti_c)]
        chrs = [bytes(blk[ct_o + 20 * i:ct_o + 20 * i + 20]) for i in range(ct_c)]
        cnt, off, unk2, _ = [u32(blk, lt_p + 4 * i) for i in range(4)]
        lows = []
        for i in range(cnt):
            e = struct.unpack_from('<4I', blk, lt_p + off + 16 * i)
            lows.append([e[0], e[1], e[2], cstr(blk, lt_p + e[3])])
        low_start, low_size = entries[2][0], entries[2][1]
        require(len(vd) == low_start + low_size, 'the low-resolution textures are not at the end of the stream')
        for D, k in add_tex:
            dsb, dh = D.streaming, D.xbc_pos - 0x10
            dblk = bytes(D.w[dsb:dsb + dh])
            d_lt, d_ct_c, d_ct_o = u32(dblk, 0x3c), u32(dblk, 0x44), u32(dblk, 0x48)
            e = struct.unpack_from('<4I', dblk, d_lt + u32(dblk, d_lt + 4) + 16 * k)
            name = cstr(dblk, d_lt + e[3])
            slot_start = e[2] + D.entries[2][0]
            data = D.vd[slot_start:slot_start + e[1]]
            require(data[-4:] == b'LBIM', 'a texture slot of the donor is not a Mibl')
            lows.append([e[0], len(data), low_size, name])
            vd.extend(data)
            low_size += len(data)
            for j in range(d_ct_c):
                ch = dblk[d_ct_o + 20 * j:d_ct_o + 20 * j + 20]
                if u32(ch, 0) == int(name, 16):
                    chrs.append(bytes(ch))
                    ti.append(len(lows) - 1)
        entries[2][1] = low_size

        def alloc_tail(data):
            while len(w) % 4:
                w.append(0)
            at = len(w)
            w.extend(data)
            return at
        at_ti = alloc_tail(b''.join(struct.pack('<H', x) for x in ti))
        at_ct = alloc_tail(b''.join(chrs))
        strs = 0x10 + 16 * len(lows)
        lt = (struct.pack('<4I', len(lows), 0x10, unk2, strs)
              + b''.join(struct.pack('<4I', u, l, o, strs + 9 * i) for i, (u, l, o, n) in enumerate(lows))
              + b''.join(n.encode() + b'\0' for u, l, o, n in lows))
        at_lt = alloc_tail(lt)
        put32(blk, 0x34, len(ti)); put32(blk, 0x38, at_ti - sb)
        put32(blk, 0x3c, at_lt - sb)
        put32(blk, 0x44, len(chrs)); put32(blk, 0x48, at_ct - sb)

    # both copies of the streaming block (the wimdo's and the wismt header's) carry the stream and entry sizes
    comp = zlib.compress(bytes(vd), 9)
    xbc = b'xbc1' + struct.pack('<4I', 1, len(vd), len(comp), R.xbc_hash) + R.xbc_name + comp
    total = align(len(xbc), 16)

    def patch(buf, base):
        eo, so = u32(buf, base + 12), u32(buf, base + 20)
        for i, e in enumerate(entries):
            struct.pack_into('<2I', buf, base + eo + 20 * i, e[0], e[1])
        put32(buf, base + so, total)
        put32(buf, base + so + 4, len(vd))

    if add_tex:
        w[sb:sb + hdr_len] = blk
    patch(w, sb)
    s = bytearray(R.s[:R.xbc_pos]) + xbc + b'\0' * (total - len(xbc))
    s[0x10:0x10 + hdr_len] = w[sb:sb + hdr_len]
    return bytes(w), bytes(s)


# The shared style lists, in the order the creator's grids show them (item n of the Mustache or Beard grid is style n; item 0 is "none").
# A style is the donor head's own draw of that kind.
DONORS_UPPER = ('fc121003', 'fc131001', 'fc131002', 'fc131003')    # the mustaches of faces 3 to 6
DONORS_LOWER = ('fc121001', 'fc121002', 'fc121003', 'fc131001', 'fc131002', 'fc131003', GOATEE, 'fc181030')   # the beards of faces 1 to 6, the NPC goatee, then the NPC full beard
# --upper and --lower build only the first n of these
# The NPC full beard's own texture is only the thin edge of a beard (2 percent opaque, semi-transparent): the body of that beard is painted into the NPC's face
# texture. Its shape is used with the beard material of face 5 (20 percent opaque; its beard is about the same size, 142 x 91 mm against 139 x 80 mm), and every
# vertex takes the texture coordinate of the nearest point of face 5's beard mesh (uv_transfer), so the strands run along the jaw and the edge fades out as it does
# there.
FULL_BEARD = 'fc181030'
FULL_BEARD_TEXTURE = 'fc131002'
BONE = {'U': 'JU_head', 'D': 'FC_jaw'}


def add_donor_materials(R, specs, host):
    """Gives recipient R one new material per spec, each a copy of its material number `host` (the eyebrow material, whose shader takes the hair
    colour) whose textures are the donor material's: specs are (donor head, donor material number). Returns (wimdo, {spec: new material number},
    add_tex), add_tex being the donor textures in the order of their new texture numbers (the recipient's own count, then one per entry)."""
    w = bytearray(R.w)
    mt = R.materials
    mo, mc = u32(w, mt), u32(w, mt + 4)
    nlow = u32(R.w, R.streaming + u32(R.w, R.streaming + 0x3c))
    mats = bytearray(w[mt + mo:mt + mo + 0x88 * mc])
    add_tex, tex_no, new_of = [], {}, {}
    for n, (D, dm) in enumerate(specs):
        dtex = material_texture_indexes(D, dm)
        flags = [struct.unpack_from('<HH', D.w, D.materials + u32(D.w, D.materials + u32(D.w, D.materials) + 0x88 * dm + 0x3c) + 4 * k)[1] for k in range(len(dtex))]
        while len(w) % 8:
            w.append(0)
        tex_at = len(w)
        for k, f in zip(dtex, flags):
            if (D.name, k) not in tex_no:
                tex_no[(D.name, k)] = nlow + len(add_tex)
                add_tex.append((D, k))
            w.extend(struct.pack('<HH', tex_no[(D.name, k)], f))
        mats += mats[0x88 * host:0x88 * (host + 1)]
        new = 0x88 * (mc + n)
        put32(mats, new + 0x3c, tex_at - mt)
        mats[new + 4:new + 8] = D.w[D.materials + u32(D.w, D.materials) + 0x88 * dm + 4:D.materials + u32(D.w, D.materials) + 0x88 * dm + 8]   # the donor's own render flags
        put32(mats, new + 0x40, len(dtex))
        new_of[(D.name, dm)] = mc + n
    while len(w) % 8:
        w.append(0)
    at = len(w)
    w.extend(mats)
    put32(w, mt, at - mt)
    put32(w, mt + 4, mc + len(specs))
    return bytes(w), new_of, add_tex


def host_material(head):
    """The material the added draws are copied from: the head's eyebrow material (whose shader takes the hair colour), or its beard material."""
    names = [n.lower() for n in head.material_names]
    pick = [i for i, n in enumerate(names) if n.startswith('mayu')] or [i for i, n in enumerate(names) if 'hige' in n]   # face 6 has no eyebrow material
    if not pick:
        raise SystemExit('%s has neither a beard nor an eyebrow material' % head.name)
    return pick[0]


def build_head(R, donors, upper, lower, cfg):
    """(wimdo, wismt, report) of head R with every style of the donor lists `upper` and `lower` as components higeU<n> / higeD<n>."""
    parts, aliases = [], []
    native = {k: [(i, c) for i, c, _ in R.facial_hair() if c[4] == k] for k in 'UD'}
    material = host_material(R)
    # a draw of the same kind is shared between its styles' components: the draws of one donor are added once per style
    for kind, lst in (('U', upper), ('D', lower)):
        for n, name in enumerate(lst, 1):
            comp = ('hige%s%d' % (kind, n), BONE[kind], 1, 0)
            D = donors[name]
            draws = [i for i, c, _ in D.facial_hair() if c[4] == kind]
            if not draws:
                raise SystemExit('%s has no %s part' % (name, 'mustache' if kind == 'U' else 'beard'))
            for mesh in draws:
                if name == R.name:
                    aliases.append((mesh, [comp]))
                else:
                    comps = [comp]
                    # a head without a native draw of this kind gets the first style under the game's own name too, so the game's
                    # switch finds a component (faces 0 to 2 lack some)
                    if n == 1 and not native[kind]:
                        comps.append(('hige%sA' % kind, BONE[kind], 1, 0))
                    parts.append(dict(D=D, mesh=mesh, comps=comps))
    # every added draw wears its donor's own material and texture: the recipient gets one new material per donor material (a copy of its eyebrow
    # material with the donor's textures) and the donor's textures in its streaming tables
    # (the NPC full beard wears the beard texture of another head instead: its own is nearly empty)
    for P in parts:
        P['spec'] = (P['D'], P['D'].meshes[P['mesh']][5])
        if P['D'].name == FULL_BEARD:
            T = donors[FULL_BEARD_TEXTURE]
            src = next(i for i, c, _ in T.facial_hair() if c[4] == 'D')
            P['spec'] = (T, T.meshes[src][5])
            # the same height anchor on both heads (the tip of the chin), so the points of this shape land where the texture's own beard sits
            P['uv_const'] = uv_transfer(T, src, chin_front(T) - chin_front(P['D']))
    specs = list(dict.fromkeys(P['spec'] for P in parts))
    w_in, new_of, add_tex = add_donor_materials(R, specs, material)
    for P in parts:
        P['material'] = new_of[(P['spec'][0].name, P['spec'][1])]
    wimdo, wismt = transplant(R, parts, aliases, material, cfg, w_in=w_in, add_tex=add_tex)
    return wimdo, wismt, '%d added draws, %d aliases, %d added materials, %d added textures' % (len(parts), len(aliases), len(specs), len(add_tex))


def fit_manifest(name, wimdo_path, wismt_path):
    """The lines the runtime's Modify window needs to move a style's vertices in memory (runtime/avatar_beard.c, the "fit").

    One line per numbered facial-hair mesh of the written head (higeU<n>, higeD<n>):
      mesh <head> <U|D><n> <vertex buffer offset in the vertex stream> <stride> <first used vertex> <last used vertex> <first vertex's bytes> <last vertex's bytes> <used vertices>
    where the used vertices are the ones the mesh's index buffer reaches, as ranges ("3-17,20,22-40"). The runtime finds the vertex stream in the guest's memory
    by the two vertices' bytes, then edits the positions (and the packed normals and tangents) of the used vertices.
    """
    H = Head(name, open(wimdo_path, 'rb').read(), open(wismt_path, 'rb').read())
    out = []
    for i, me in enumerate(H.meshes):
        if not me[0] & 0x100:
            continue
        ext = H.ext[(me[8] >> 16) & 0xff][0]
        if not (ext.startswith('hige') and ext[4] in 'UD' and ext[5:].isdigit()):
            continue
        vb, ib = H.vbs[me[2]], H.ibs[me[3]]
        idx = sorted(set(struct.unpack_from('<%dH' % ib['count'], H.vd, ib['off'])))
        if vb['attrs'][0] != (0, 12) or not 1 <= vb['stride'] <= MAX_STRIDE or idx[-1] >= vb['count']:
            raise ValueError('%s %s: the vertices must start with a position, be 1 to %d bytes long and cover every index' % (name, ext, MAX_STRIDE))
        raw = lambda k: H.vd[vb['off'] + k * vb['stride']:vb['off'] + (k + 1) * vb['stride']].hex()
        runs, a = [], idx[0]
        for p, q in zip(idx, idx[1:] + [None]):
            if q != p + 1:
                runs.append(str(a) if a == p else '%d-%d' % (a, p))
                a = q
        out.append('mesh %s %s %d %d %d %d %s %s %s' % (name, ext[4:], vb['off'], vb['stride'], idx[0], idx[-1], raw(idx[0]), raw(idx[-1]), ','.join(runs)))
    return out


# ---- the style counts, the environment and the manifest --------------------------------------------------------------------------------------------

MAX_SUBDIVIDE = 3               # --subdivide cuts every triangle into 4**n: 3 already gives 64 per triangle


def clamp_count(value, top, what):
    """`value` limited to 0..top; says so when it had to change."""
    n = max(0, min(top, value))
    if n != value:
        print('%s %d is outside 0 to %d, using %d' % (what, value, top, n), file=sys.stderr)
    return n


def check_environment():
    """Stops with a plain message when this Python or its packages cannot run the build, before any game file is read."""
    if sys.version_info < (3, 14):
        raise SystemExit('beard_mod.py needs Python 3.14 or newer (the game\'s archive is zstd, which Python 3.14 reads with compression.zstd); this is Python %d.%d.%d' % sys.version_info[:3])
    try:
        from compression import zstd  # noqa: F401
    except ImportError:
        raise SystemExit('this Python has no compression.zstd (it was built without zstd); use a Python 3.14 build that has it')
    try:
        import numpy  # noqa: F401
    except ImportError:
        raise SystemExit('beard_mod.py needs numpy, which this Python (%s) does not have:\n'
                         '    python -m pip install numpy==2.5.4' % sys.executable)


def style_lists(upper, lower):
    """The donor heads of the first `upper` mustache and `lower` beard styles, the counts limited to 0..MAX_UPPER and 0..MAX_LOWER."""
    return DONORS_UPPER[:clamp_count(upper, MAX_UPPER, '--upper')], DONORS_LOWER[:clamp_count(lower, MAX_LOWER, '--lower')]


def check_mod(folder):
    """--check: what the manifest of a finished mod says, and whether its heads and styles are all there. Returns the exit code."""
    path = os.path.join(folder, MANIFEST_NAME)
    try:
        with open(path, encoding='utf-8') as f:
            m = parse_manifest(f.read())
    except OSError as e:
        print('cannot read %s: %s' % (path, e), file=sys.stderr)
        return 1
    except ManifestError as e:
        print('%s: %s' % (path, e), file=sys.stderr)
        return 1
    heads = list(dict.fromkeys(x['head'] for x in m['meshes']))
    print('%s: format version %d, %d mustache styles, %d beard styles, %d meshes on %d heads' % (path, m['version'], m['upper'], m['lower'], len(m['meshes']), len(heads)))
    ours = styles_hash(DONORS_UPPER[:m['upper']], DONORS_LOWER[:m['lower']])
    if m['styles'] is None:
        print('the manifest has no styles line, so its donor list is not known')
    elif m['styles'] != ours:
        print('styles %s: not the donor list of this tool (%s): style numbers may name other styles than a mod built by it would' % (m['styles'], ours))
    else:
        print('styles %s: the donor list of this tool' % ours)
    bad = 0
    for head in heads:
        for ext in ('wimdo', 'wismt'):
            if not os.path.isfile(os.path.join(folder, 'romfs', 'chr', 'fc', '%s.%s' % (head, ext))):
                print('missing: romfs/chr/fc/%s.%s' % (head, ext), file=sys.stderr)
                bad += 1
        have = {(x['upper'], x['n']) for x in m['meshes'] if x['head'] == head}
        for upper, count in ((True, m['upper']), (False, m['lower'])):
            for n in range(1, count + 1):
                if (upper, n) not in have:
                    print('missing: %s has no mesh line for %s %d' % (head, 'mustache' if upper else 'beard', n), file=sys.stderr)
                    bad += 1
    if not heads:
        print('the manifest lists no mesh', file=sys.stderr)
        bad += 1
    return 1 if bad else 0


def ranged(lo, hi):
    """An argparse type for a number between lo and hi (metres, or a plain factor); NaN and the values outside it are refused."""
    def parse(text):
        try:
            value = float(text)
        except ValueError:
            raise argparse.ArgumentTypeError('%r is not a number' % text)
        if not lo <= value <= hi:
            raise argparse.ArgumentTypeError('%s is outside %g to %g' % (text, lo, hi))
        return value
    return parse


def finish_note(out):
    """What the tool says when a mod is written: it is not switched on, and what has to control the numbered components."""
    return ('wrote %s. It is not switched on: add its folder name to mods/romfs-enabled.txt on a game build that controls the numbered facial hair components '
            '(higeU1.., higeD1..); without one every style shows at once (docs/facial-hair-mod.md). '
            'The mod needs a build of the 2.0.0 game that has the character creator hooks; a build without them ignores the heads (the runtime guard drops them).' % out)


def other_heads(folder, heads):
    """The heads of the mod folder that a run writing `heads` would leave as they are: the ones with a model file there that are not in the list."""
    out = os.path.join(folder, 'romfs', 'chr', 'fc')
    return [h for h in HEADS if h not in heads and any(os.path.exists(os.path.join(out, h + ext)) for ext in ('.wimdo', '.wismt'))]


def write_mod(folder, heads, donors, upper, lower, cfg):
    """Writes the head files and then the manifest into the mod folder.

    The runtime knows a facial hair mod by its manifest and reads the styles from it, so the folder has one at every moment and it never describes
    heads that are not there. The first thing written is a manifest of a mod without styles (upper 0, lower 0), which replaces any old one before the
    first head changes; the manifest of the finished mod replaces that one last. A run that fails or is interrupted leaves heads and the manifest
    without styles: the game shows its own grids.
    """
    out = os.path.join(folder, 'romfs', 'chr', 'fc')
    os.makedirs(out, exist_ok=True)
    write_manifest(folder, manifest_text((), (), []))
    for name in heads:
        wimdo, wismt, what = build_head(donors[name], donors, upper, lower, cfg)
        with open(os.path.join(out, name + '.wimdo'), 'wb') as f:
            f.write(wimdo)
        with open(os.path.join(out, name + '.wismt'), 'wb') as f:
            f.write(wismt)
        print('%s: %s, %d + %d bytes' % (name, what, len(wimdo), len(wismt)))
    mesh_lines = [line for name in heads for line in fit_manifest(name, os.path.join(out, name + '.wimdo'), os.path.join(out, name + '.wismt'))]
    write_manifest(folder, manifest_text(upper, lower, mesh_lines))


def main(argv=None):
    d = Placement()
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0] + '\n\nNeeds Python 3.14+ and numpy (python -m pip install numpy==2.5.4). See docs/facial-hair-mod.md.')
    ap.add_argument('--romfs', help='extracted RomFS folder (index.json, romfs.bin), the update\'s')
    ap.add_argument('--out', help='mod folder to write (gets romfs/chr/fc/... and facial-hair-styles.txt)')
    ap.add_argument('--check', metavar='MOD_FOLDER', help='read the facial-hair-styles.txt of a finished mod, report the styles and heads it lists and stop (no game files needed)')
    ap.add_argument('--wrap', type=ranged(0, 0.01), default=d.wrap, help='metres added to the distance a borrowed shape\'s vertices keep from the skin (they keep the distance they had from the donor\'s skin); 0 to 0.01, default %(default)g')
    ap.add_argument('--wrap-clear', type=ranged(0, 0.005), default=d.wrap_clear, help='the least distance in metres from the skin that the middle of a triangle and of its edges keeps; vertices are lifted to keep it (0 to 0.005, default %(default)g)')
    ap.add_argument('--smooth', type=ranged(0, 1), default=d.smooth, help='smoothing of the thin-plate field that carries a shape to another face (0 to 1, default %(default)g; 0 places every vertex on its own)')
    ap.add_argument('--smooth-fix', type=ranged(0, 0.05), default=d.smooth_fix, help='with --smooth: the most (metres) a vertex is moved along the skin\'s normal after the field to bring it to its distance from the skin (0 to 0.05, default %(default)g)')
    ap.add_argument('--no-stretch', action='store_true', help='move the beards as a whole by the difference of the lower lip heights instead of stretching them from the chin')
    ap.add_argument('--end-trim', type=ranged(0, 0.05), default=d.end_trim, help='cut this many metres off the rear end of every beard (each side behind the jaw; 0 to 0.05, default %(default)g)')
    ap.add_argument('--beard-shrink', type=ranged(0.5, 1.5), default=d.beard_shrink, help='multiply the height of a beard above the chin by this after the lip stretch (0.5 to 1.5, default %(default)g; 0.93 puts the top 4 mm lower)')
    ap.add_argument('--beard-drop', type=ranged(-0.02, 0.02), default=d.beard_drop, help='move the beards this many metres down on every face (-0.02 to 0.02, default %(default)g)')
    ap.add_argument('--no-mouth', action='store_true', help='do not move a shape up or down by the difference of the two faces\' mouth heights (MOUTH)')
    ap.add_argument('--subdivide', type=int, choices=range(0, MAX_SUBDIVIDE + 1), default=d.subdivide, help='cut the triangles of every borrowed shape into 4**n (the shape then follows the curve of the face instead of cutting through it); 0 keeps the donor\'s triangles')
    ap.add_argument('--rear-rise', type=ranged(0, 0.05), default=d.rear_rise, help='lift the rear end of the strip beards (1, 2, 6) up the jaw by up to this many metres (0 to 0.05, default %(default)g; 0 = off)')
    ap.add_argument('--heads', default=','.join(HEADS), help='the heads to write, a comma separated list of: ' + ', '.join(HEADS))
    ap.add_argument('--upper', type=int, default=MAX_UPPER, help='only the first n mustache styles (0 to %d)' % MAX_UPPER)
    ap.add_argument('--lower', type=int, default=MAX_LOWER, help='only the first n beard styles (0 to %d)' % MAX_LOWER)
    args = ap.parse_args(argv)
    upper, lower = style_lists(args.upper, args.lower)
    if not args.check and not upper and not lower:
        ap.error('--upper and --lower are both 0: there is no style to build')
    cfg = Placement(wrap=args.wrap, wrap_clear=args.wrap_clear, smooth=args.smooth, smooth_fix=args.smooth_fix, mouth=not args.no_mouth, stretch=not args.no_stretch,
                    beard_shrink=args.beard_shrink, beard_drop=args.beard_drop, end_trim=args.end_trim, rear_rise=args.rear_rise, subdivide=args.subdivide)
    if args.check:
        return check_mod(args.check)
    if not args.romfs or not args.out:
        ap.error('--romfs and --out are needed to build a mod (or --check MOD_FOLDER to look at one)')
    heads = list(dict.fromkeys(h for h in args.heads.split(',') if h))
    unknown = [h for h in heads if h not in HEADS]
    if unknown or not heads:
        ap.error('--heads takes some of: %s (got %s)' % (', '.join(HEADS), args.heads or 'nothing'))
    if ANCHOR_HEAD not in heads:
        ap.error('--heads must include %s: the game finds the manifest beside chr/fc/%s.wimdo, so a mod without that head is not seen (got %s)' % (ANCHOR_HEAD, ANCHOR_HEAD, ','.join(heads)))
    left = other_heads(args.out, heads)
    if left:
        ap.error('%s already holds %s, which this run would not write, and the new manifest would not describe them (the manifest lists the heads of one run). '
                 'List all the heads of the mod in --heads, delete those files, or use another --out' % (args.out, ', '.join(left)))
    # one BLAS thread, set before numpy is first imported: the threaded solver's last bits differ, and where a vertex is equally near two triangles of the
    # skin they decide which one places it. The spline's systems are a few hundred unknowns, so threads would save nothing
    os.environ['OPENBLAS_NUM_THREADS'] = '1'
    check_environment()
    arc = Archive(args.romfs)

    def load(name):
        path = '/chr/fc/%s.' % name
        try:
            return Head(name, arc.get(path + 'wimdo'), arc.get(path + 'wismt'))
        except KeyError:
            raise SystemExit('%swimdo is not in the game archive of %s: --romfs must be the RomFS of the Definitive Edition update (2.0.0)' % (path, args.romfs))

    try:
        donors = {n: load(n) for n in dict.fromkeys(upper + lower + HEADS)}
    finally:
        arc.close()
    write_mod(args.out, heads, donors, upper, lower, cfg)
    print(finish_note(args.out))
    return 0


if __name__ == '__main__':
    sys.exit(main())
