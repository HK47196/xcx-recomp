"""Makes the pictures of the creator's facial hair grids (assets/creator-facial-hair): every Mustache and Beard style of
the facial hair head mod on each of the seven male base faces, and each grid's "none" (style 0, no mustache and no beard),
photographed in the running game. It also packs them into mustache.bc7 and beard.bc7 beside them.

    python tools/creator_facial_hair_icons.py build/upd --mod-dir <mods folder> --profile <profile>

It needs, besides tools/requirements-py314.txt (numpy and Pillow):
- the 2.0.0 game, built with the test hooks (not --no-test-hooks) and with gen.py --avatar-hair-hook, on a machine that
  holds 60 frames a second at 3840x2160 (the plans count frames);
- the facial hair head mod of tools/beard_mod.py, enabled in --mod-dir (default <build>/mods);
- a profile whose first save slot loads into the field with a male avatar that wears no headgear. tools/run_game.py
  works on a copy of it, and the run's state file sets the face, hair and hair colour and takes away party and weapons.

The pictures are cut out with the depth picture of a frame dump (about 2 GB each, deleted once its mask is saved; the run
needs some 40 GB free). --plans <folder> only writes the plans and the state file, and --cut <run folder>... only makes
the pictures from finished runs (folders holding plan.txt, its pictures and dump/capNN). --cells takes only some pictures
again (such as face2-beard4 face0-mustache0) and leaves the other files as they are; each view's "none" picture is shot
and written with them, since the margin check needs it.

A .bc7 file holds its kind's pictures as BC7 blocks, face by face (0 to 6) and in each face by style (0 none, then 1 up,
as the grid lists them). One picture is 13520 bytes: its 104x104 blocks (26 x 26, row by row), then its 52x52 blocks (13 x
13). The file has no header. --pack only packs the PNGs that are there; the PNGs are the source.

Poses, crops and light are in creator_facial_hair_icons.json. The plan waits and the camera pushes of one picture decide
how far the head's idle sway has moved, so a change there needs the crops measured again.
"""
import argparse
import json
import re
import shutil
import subprocess
import sys
import threading
from pathlib import Path

import numpy as np
from PIL import Image

from collectopedia_pictures import encode_bc7, mip_chain

ROOT = Path(__file__).resolve().parent.parent
CONFIG = json.loads(Path(__file__).with_suffix('.json').read_text(encoding='utf-8'))
CELL = 104
STYLES = {'mustache': 4, 'beard': 8}
FACES = 7
PLAN_MAX = 1024          # runtime/ui/menu.cpp keeps that many plan lines, so the set takes several games
MARGIN = 3               # least free cell pixels between a style and the cell's edge
NEED_GB = 40             # the dumps of one plan, should none be deleted before the game ends
REJECT = r'plan line not understood|NOT set|NOT moved|MISSED|capture \d+ not made'


# ---- plans -----------------------------------------------------------------------------------------------------------------------------------------

def pulses(dx, dy):
    """One short push of the right stick per step, so the camera stops at the same angle in every run."""
    out = []
    for n, stick in ((dx, '{} 0'), (dy, '0 {}')):
        out += [f'pad 0 0 {stick.format(16000 if n > 0 else -16000)}', 'wait 1', 'pad 0 0 0 0', 'wait 20'] * abs(n)
    return out


def block(label, style, poses):
    """One picture. The idle sway moves the head with time, so every picture first walks a few steps and warps back, which
    starts the idle pose again, and then points the camera the same way. The clock runs on by itself, hence time 12:00."""
    home = CONFIG['home']
    out = [f'facialhair {style[0]} {style[1]}', 'wait 30', 'time 12:00', f'warp {home}', 'wait 30',
           'pad 0 32000 0 0', 'wait 20', 'pad 0 0 0 0', 'wait 60', f'warp {home}', 'wait 30', 'pos here',
           'pad 0 0 0 30000', 'button L 110', 'pad 0 0 0 0', 'wait 15', 'pad 0 0 0 -30000', 'button L 87', 'pad 0 0 0 0',
           'wait 20', 'cam start', 'turn @90 0', 'wait 30']
    at = (0, 0)
    for n, pose in enumerate(poses):
        out += pulses(pose[0] - at[0], pose[1] - at[1])
        at = pose
        if n + 1 < len(poses):
            out += ['cam first', f'shot skip-{label}', 'wait 40']
    return out + ['cam closeup', 'pos closeup', f'shot {label}']


def labels(faces, cells=None):
    """The pictures of these faces as (face, kind, style), in the order they are taken: all of them, or those named in
    `cells` (face<F>-<kind><N>) with the "none" picture of every view named."""
    every = [(f, kind, n) for f in faces for kind, count in STYLES.items() for n in range(count + 1)]
    if cells is None:
        return every
    unknown = sorted(set(cells) - {f'face{f}-{kind}{n}' for f, kind, n in every})
    if unknown:
        raise ValueError(f'no such picture: {", ".join(unknown)}')
    views = {c.rstrip('0123456789') for c in cells}
    return [(f, kind, n) for f, kind, n in every
            if f'face{f}-{kind}{n}' in cells or n == 0 and f'face{f}-{kind}' in views]


def plans(faces, cells=None):
    """The plan texts for these faces, each at most PLAN_MAX lines. Picture n of a view wears style n, 0 none; every
    picture gets a frame dump."""
    head = ['nomenu', 'world 20', 'time 12:00', 'weather clear', 'wait 150', 'hideui on', 'turn @90 0', 'wait 30']
    out, lines, wearing = [], list(head), CONFIG['state_face']
    for face, kind, n in labels(faces, cells):
        style = (n, 0) if kind == 'mustache' else (0, n)
        pic = block(f'face{face}-{kind}{n}', style, CONFIG['faces'][str(face)][kind]['poses']) + ['framedump', 'wait 30']
        # a new face shows on the model the game builds after a map jump there and back
        change = [f'face {face}', 'wait 30', f"warp {CONFIG['away']}", 'wait 120', f"warp {CONFIG['home']}", 'wait 60']
        if len(lines) + len(change) + len(pic) > PLAN_MAX:
            out.append(lines)
            lines, wearing = list(head), CONFIG['state_face']
        if face != wearing:
            lines += change
            wearing = face
        lines += pic
    return ['\n'.join(p) + '\n' for p in out + [lines]]


# ---- cut-out ---------------------------------------------------------------------------------------------------------------------------------------

def erode(mask, times=1):
    for _ in range(times):
        out = mask.copy()
        out[1:] &= mask[:-1]
        out[:-1] &= mask[1:]
        out[:, 1:] &= mask[:, :-1]
        out[:, :-1] &= mask[:, 1:]
        mask = out
    return mask


def dilate(mask, times=1):
    return ~erode(~mask, times)


def pieces(mask, least=1):
    """The 4-connected pieces of a mask with at least `least` pixels, largest first, each a mask of its own."""
    h, w = mask.shape
    todo, found = set(np.flatnonzero(mask).tolist()), []
    while todo:
        stack, piece = [todo.pop()], []
        while stack:
            i = stack.pop()
            piece.append(i)
            for j in (i - w, i + w, i - 1 if i % w else -1, i + 1 if (i + 1) % w else -1):
                if j in todo:
                    todo.remove(j)
                    stack.append(j)
        if len(piece) >= least:
            found.append(piece)
    out = []
    for piece in sorted(found, key=len, reverse=True):
        one = np.zeros(h * w, bool)
        one[piece] = True
        out.append(one.reshape(h, w))
    return out


def without_grass(rgb, mask):
    """The grass and leaves behind show through the ends of soft hair: olive and dark green pixels within 8 pixels of the
    outline are dropped. Neither skin, the dark hair nor a blue-grey chin has these colours."""
    r, g, b = (rgb[..., i].astype(np.int16) for i in range(3))
    grass = (g > b + 10) & (g > r - 10) | (g > r + 6) & (g >= b)
    return pieces(mask & ~(~erode(mask, 8) & grass))[0]


def player_mask(rgb, depth):
    """The character in a picture: the largest near piece of the depth picture. The dump is taken a few frames after the
    shot, so the outline is moved (up to 6 pixels) onto the picture's own edges and then trimmed by one pixel, and what
    shows of the background near it is dropped."""
    mask = pieces(depth < 120)[0]
    r, g, b = (rgb[..., i].astype(np.float32) for i in range(3))
    gy, gx = np.gradient(0.3 * r + 0.59 * g + 0.11 * b)
    edge = np.zeros(mask.shape, bool)
    edge[12:-12, 12:-12] = True
    ys, xs = np.nonzero(mask & ~erode(mask) & edge)
    grad = np.hypot(gx, gy)
    _, dy, dx = max((grad[ys + dy, xs + dx].mean(), dy, dx) for dy in range(-6, 7) for dx in range(-6, 7))
    return without_grass(rgb, erode(np.roll(mask, (dy, dx), (0, 1))))


def area(crop, size):
    """Weights (size, pixels of the source) that average the source span crop = (start, length) down to `size` pixels."""
    start, step = crop[0], crop[1] / size
    edges = start + step * np.arange(size + 1)
    src = np.arange(int(np.ceil(edges[-1])) + 1)
    over = np.minimum(edges[1:, None], src + 1) - np.maximum(edges[:-1, None], src)
    return np.clip(over, 0, None) / step


def shrink(rgb, mask, crop):
    """The 104x104 RGBA cell: cell = s * shot + (tx, ty), each cell pixel the mean of the shot area it covers. Never
    enlarges, and transparent pixels carry no colour."""
    s, tx, ty = crop
    assert s <= 1, f'the crop would enlarge the picture ({s})'
    wx, wy = area((-tx / s, CELL / s), CELL), area((-ty / s, CELL / s), CELL)
    a = mask[:wy.shape[1], :wx.shape[1]].astype(np.float64)
    alpha = wy @ a @ wx.T
    colour = np.stack([wy @ (rgb[:a.shape[0], :a.shape[1], i] * a) @ wx.T for i in range(3)], -1)
    colour /= np.maximum(alpha, 1e-6)[..., None]
    out = np.dstack([colour, alpha * 255]).round().clip(0, 255).astype(np.uint8)
    out[out[..., 3] == 0] = 0
    return out


def spread(colours, weight, count):
    """Median cut, the k-means' start: split the group with the largest squared error at its widest channel, so that rare
    colours at the edges get entries too."""
    def error(i):
        c, w = colours[i], weight[i]
        return (w[:, None] * (c - (w @ c) / w.sum()) ** 2).sum(0)

    groups = [(error(np.arange(len(colours))), np.arange(len(colours)))]
    while len(groups) < count:
        e, i = groups.pop(max(range(len(groups)), key=lambda g: groups[g][0].sum()))
        order = i[np.argsort(colours[i, e.argmax()], kind='stable')]
        total = np.cumsum(weight[order])
        cut = min(max(int(np.searchsorted(total, total[-1] / 2)), 1), len(order) - 1)
        groups += [(error(part), part) for part in (order[:cut], order[cut:])]
    return np.array([weight[i] @ colours[i] / weight[i].sum() for _, i in groups], np.float32)


def save_palette(path, rgba):
    """An 8-bit palette PNG with alpha, about half the size of RGBA. Entry 0 is fully transparent; the other 255 are a
    weighted k-means over the cell's colours, the same on every run and without a quantizer library."""
    flat = rgba.reshape(-1, 4)
    seen = flat[:, 3] > 0
    colours, back, weight = np.unique(flat[seen], axis=0, return_inverse=True, return_counts=True)
    colours = colours.astype(np.float32)
    if len(colours) > 255:
        centres = spread(colours, weight, 255)
        for _ in range(20):
            near = ((colours ** 2).sum(1)[:, None] - 2 * colours @ centres.T + (centres ** 2).sum(1)).argmin(1)
            total = np.zeros((255, 4))
            np.add.at(total, near, colours * weight[:, None])
            count = np.bincount(near, weight, 255)
            centres = np.where(count[:, None] > 0, total / np.maximum(count, 1)[:, None], centres).astype(np.float32)
    else:
        centres, near = colours, np.arange(len(colours))
    centres = centres.round().clip(0, 255).astype(np.uint8)
    centres[centres[:, 3] >= 250, 3] = 255
    index = np.zeros(len(flat), np.uint8)
    index[seen] = near[back.ravel()] + 1
    im = Image.frombytes('P', (rgba.shape[1], rgba.shape[0]), index.tobytes())
    im.putpalette(bytes(4) + centres.tobytes(), rawmode='RGBA')
    im.save(path, optimize=True)


# ---- checks ----------------------------------------------------------------------------------------------------------------------------------------

def hair_box(styled, none, crop, kind):
    """Where a styled picture differs from the same view without a style, as (left, top, right, bottom) margins in cell
    pixels. A beard's jaw strip may leave the cell at the left and top left, as in the game's own beard cell, so a beard
    has no left margin and its top margin counts from cell column 20 on. None when nothing differs."""
    s, tx, ty = crop
    top = 10 if kind == 'mustache' else -20          # above this cell row there is no such facial hair
    x0, x1 = max(int((-45 - tx) / s), 0), int((150 - tx) / s)
    y0, y1 = max(int((top - ty) / s), 0), int((150 - ty) / s)
    diff = np.abs(styled[y0:y1, x0:x1].astype(int) - none[y0:y1, x0:x1]).max(-1) > 30
    diff = dilate(erode(diff, 2), 2)
    found = pieces(diff, 400)
    if not found:
        return None
    ys, xs = np.nonzero(np.any(found, axis=0))
    cx, cy = s * (xs + x0) + tx, s * (ys + y0) + ty
    out = {'top': cy.min(), 'right': CELL - cx.max(), 'bottom': CELL - cy.max()}
    if kind == 'mustache':
        out['left'] = cx.min()
    else:
        out['top'] = cy[cx >= 20].min()
    return {k: round(float(v), 1) for k, v in out.items()}


def outline(mask, rows):
    """The rightmost mask pixel in each of these picture rows."""
    return [int(np.flatnonzero(mask[y]).max()) if mask[y].any() else -1 for y in rows]


def margin_flaws(box):
    if box is None:
        return ['no facial hair in the picture']
    return [f'{side} margin {v:+.1f}' for side, v in box.items() if v < MARGIN]


# ---- runs ------------------------------------------------------------------------------------------------------------------------------------------

def dumped(run):
    """The labels of the run's plan that have a frame dump, in the plan's order (capture 1 is the first)."""
    out, label = [], None
    for line in (run / 'plan.txt').read_text(encoding='utf-8').splitlines():
        if line.startswith('shot '):
            label = line[5:]
        elif line == 'framedump':
            out.append(label)
    return out


def shot(run, label):
    return run / f'menu-shot-0--{label}.png'


def load(path):
    return np.asarray(Image.open(path).convert('RGB'))


def region(label):
    """The part of a shot that a view's cell comes from, grown a little: the crop's corner and size in shot pixels."""
    face, kind = re.fullmatch(r'face(\d)-(mustache|beard)\d', label).groups()
    s, tx, ty = CONFIG['faces'][face][kind]['crop']
    x, y, side = int(-tx / s) - 24, int(-ty / s) - 24, int(CELL / s) + 48
    return x, y, side, [s, tx + s * x, ty + s * y]


def save_masks(run, finished):
    """Saves the mask of every finished frame dump of the run beside its picture and deletes the dump. While the game runs
    a capture is finished once the next one has begun."""
    labels = dumped(run)
    caps = sorted(run.glob('dump/cap*'), key=lambda p: int(p.name[3:]))
    for cap in caps if finished else caps[:-1]:
        label = labels[int(cap.name[3:]) - 1]
        depth = sorted(cap.glob('pass_*_td_3840x2160_*.png'))
        if len(depth) < 2:
            raise OSError(f'{cap}: no depth picture in this frame dump (is the output 3840x2160?)')
        x, y, side, _ = region(label)
        # the first depth picture of a field frame is not the camera's; the second is
        mask = player_mask(load(shot(run, label))[y:y + side, x:x + side],
                           np.asarray(Image.open(depth[1]).convert('L'))[y:y + side, x:x + side])
        Image.fromarray(mask.astype(np.uint8) * 255).save(run / f'{label}.mask.png')
        shutil.rmtree(cap)
        print(f'mask {label}', flush=True)


def cut(runs, out, cells=None):
    """Makes the cells from the runs' pictures and masks, lists what is wrong with any of them, and packs the .bc7 files
    once every cell is there. `cells` names the pictures the runs were to take, when not all of their faces' ones."""
    pictures, flaws = {}, []
    for run in runs:
        save_masks(run, True)
        for p in run.glob('menu-shot-0--face*.png'):
            pictures[p.stem[len('menu-shot-0--'):]] = run
    out.mkdir(parents=True, exist_ok=True)
    for label, run in sorted(pictures.items()):
        face, kind, n = re.fullmatch(r'face(\d)-(mustache|beard)(\d)', label).groups()
        view = CONFIG['faces'][face][kind]
        x, y, side, crop = region(label)
        rgb = load(shot(run, label))[y:y + side, x:x + side]
        mask = np.asarray(Image.open(run / f'{label}.mask.png')) > 127
        # the upper face's outline does not depend on the style: it says whether the head is where the crop was measured
        rows, want = zip(*view['outline'])
        off = max(abs(a + x - b) for a, b in zip(outline(mask, [r - y for r in rows]), want))
        found = [f'the head is {off} pixels from where the crop expects it'] if off > 10 else []
        none = f'face{face}-{kind}0'
        if n == '0':
            pass                                             # no facial hair, so no margin to check
        elif none in pictures:
            found += margin_flaws(hair_box(rgb, load(shot(pictures[none], none))[y:y + side, x:x + side], crop, kind))
        else:
            found.append(f'no picture {none} to check the margins against')
        flaws += [f'{label}: {f}' for f in found]
        save_palette(out / f'{label}.png', shrink(rgb, mask, crop))
    faces = sorted({int(k[4]) for k in pictures}) if cells is None else list(range(FACES))
    want = {f'face{f}-{kind}{n}' for f, kind, n in labels(faces, cells)}
    flaws += [f'{label}: no picture' for label in sorted(want - set(pictures))]
    for f in flaws:
        print('FLAW', f)
    print(f'{len(list(out.glob("face*.png")))} pictures in {out}, {len(flaws)} flaws')
    if all(p.is_file() for kind in STYLES for p in cell_files(out, kind)):
        pack(out)
    return 1 if flaws else 0


# ---- pack ------------------------------------------------------------------------------------------------------------------------------------------

def cell_files(folder, kind):
    """A kind's PNGs in the order of its .bc7 file."""
    return [folder / f'face{f}-{kind}{n}.png' for f in range(FACES) for n in range(STYLES[kind] + 1)]


def fill_colour(rgba):
    """Gives the fully transparent pixels the colour of the visible pixels around them, ring by ring outwards. The PNGs have
    them black, which a texture filter and a BC7 block's shared endpoints would blend into the outline as a dark rim."""
    colour = rgba[..., :3].astype(np.float64)
    known = rgba[..., 3] > 0
    if not known.any():
        return rgba
    while not known.all():
        c = np.pad(colour * known[..., None], ((1, 1), (1, 1), (0, 0)))
        k = np.pad(known.astype(np.float64), 1)
        total = c[:-2, 1:-1] + c[2:, 1:-1] + c[1:-1, :-2] + c[1:-1, 2:]
        count = k[:-2, 1:-1] + k[2:, 1:-1] + k[1:-1, :-2] + k[1:-1, 2:]
        new = ~known & (count > 0)
        colour[new] = total[new] / count[new][:, None]
        known = known | new
    return np.dstack([colour.round().astype(np.uint8), rgba[..., 3]])


def pack_cell(path):
    """One picture's BC7 blocks: 104x104, then 52x52, the two sizes of the game's sheet that hold whole blocks."""
    with Image.open(path) as im:
        rgba = np.asarray(im.convert('RGBA'))
    return b''.join(encode_bc7(fill_colour(m)) for m in mip_chain(rgba)[:2])


def pack(folder):
    """Writes mustache.bc7 and beard.bc7 from the folder's PNGs."""
    for kind in STYLES:
        data = b''.join(pack_cell(p) for p in cell_files(folder, kind))
        (folder / f'{kind}.bc7').write_bytes(data)
        print(f'{folder / f"{kind}.bc7"}: {len(data)} bytes')


def write_plans(work, faces, cells=None):
    work.mkdir(parents=True, exist_ok=True)
    (work / 'state.txt').write_text('\n'.join(CONFIG['state']) + '\n', encoding='utf-8')
    (work / 'xcx.ini').write_text('', encoding='utf-8')   # every setting at its default
    out = []
    for i, text in enumerate(plans(faces, cells), 1):
        out.append(work / f'plan{i}.txt')
        out[-1].write_text(text, encoding='utf-8')
    return out


def play(build, plan, work, profile, mod_dir, env):
    """Runs one plan through tools/run_game.py, taking the masks as the dumps come in."""
    run = work / plan.stem
    if shutil.disk_usage(work).free < NEED_GB << 30:
        sys.exit(f'creator_facial_hair_icons: less than {NEED_GB} GB free for the frame dumps in {work}')
    keys = dict(CONFIG['env'], XCX_DEV_STATE=work / 'state.txt', XCX_DUMP_DIR=run / 'dump', XCX_MOD_DIR=mod_dir)
    cmd = [sys.executable, ROOT / 'tools' / 'run_game.py', build, '--plan', plan, '--out', run, '--tag', f'icons-{plan.stem}',
           '--ini', work / 'xcx.ini', '--timeout', '3600', '--expect', 'test facialhair .*: set', '--reject', REJECT]
    cmd += ['--profile', profile] if profile else []
    for k, v in [*keys.items(), *(e.split('=', 1) for e in env)]:
        cmd += ['--env', f'{k}={v}']
    done = threading.Event()

    def watch():
        while not done.wait(5):
            if (run / 'plan.txt').is_file():
                try:
                    save_masks(run, False)
                except (OSError, IndexError) as e:   # a picture still being written: the next turn, or cut(), takes it
                    print(f'creator_facial_hair_icons: mask later: {e}', flush=True)

    watcher = threading.Thread(target=watch, daemon=True)
    watcher.start()
    try:
        code = subprocess.run([str(c) for c in cmd]).returncode
    finally:
        done.set()
        watcher.join()
    if code:
        sys.exit(f'creator_facial_hair_icons: the run of {plan.name} failed (exit code {code}), see {run / "xcx.log"}')
    return run


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('build', nargs='?', type=Path, help='build folder holding the game (as for tools/run_game.py)')
    ap.add_argument('--mod-dir', type=Path, help='mod folder with the facial hair head mod (default <build>/mods)')
    ap.add_argument('--profile', type=Path, help='profile to copy (default build/profile)')
    ap.add_argument('--faces', default='0,1,2,3,4,5,6', help='base faces to picture (default all seven)')
    ap.add_argument('--cells', nargs='+', metavar='PICTURE', help='take only these pictures again, such as face2-beard4')
    ap.add_argument('--pack', action='store_true', help='only pack the PNGs in --out into mustache.bc7 and beard.bc7')
    ap.add_argument('--work', type=Path, default=ROOT / 'build' / 'facial-hair-icons', help='plans, runs, masks')
    ap.add_argument('--out', type=Path, default=ROOT / 'assets' / 'creator-facial-hair')
    ap.add_argument('--env', action='append', default=[], metavar='KEY=VALUE', help='more settings for the game')
    ap.add_argument('--plans', type=Path, metavar='FOLDER', help='only write the plans and the state file')
    ap.add_argument('--cut', nargs='+', type=Path, metavar='RUN', help='only make the pictures from finished runs')
    a = ap.parse_args()
    if a.pack:
        pack(a.out)
        return 0
    faces = [int(f) for f in a.faces.split(',')]
    if not faces or not all(0 <= f <= 6 for f in faces):
        ap.error('--faces: numbers from 0 to 6')
    if a.cells:
        try:
            labels(faces, a.cells)
        except ValueError as e:
            ap.error(f'--cells: {e}')
    if a.cut:
        return cut([r.resolve() for r in a.cut], a.out, a.cells)
    if a.plans:
        for p in write_plans(a.plans.resolve(), faces, a.cells):
            print(p)
        return 0
    if not a.build:
        ap.error('give the build folder, or --plans or --cut')
    work = a.work.resolve()
    mod_dir = (a.mod_dir or a.build / 'mods').resolve()
    if not (mod_dir / 'romfs-enabled.txt').is_file():
        ap.error(f'{mod_dir}: no romfs-enabled.txt, so the game would load no mod there')
    runs = [play(a.build, p, work, a.profile, mod_dir, a.env) for p in write_plans(work, faces, a.cells)]
    return cut(runs, a.out, a.cells)


if __name__ == '__main__':
    sys.exit(main())
