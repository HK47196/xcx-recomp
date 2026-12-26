"""tools/creator_facial_hair_icons.py without the game: its plans keep to the plan runner's line limit and picture every
style and "none", a finished run of made-up pictures and depth dumps becomes cells, the cut-out drops stray pieces and the
green rim, the palette PNG keeps the cell's alpha, the margin check finds a style that reaches the cell's edge, and the
.bc7 files in assets/creator-facial-hair hold the PNGs' pictures in the documented order.

    python tests/creator_facial_hair_icons_test.py        (needs numpy and Pillow: tools/requirements.txt)
"""
import contextlib
import io
import re
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))

try:
    import numpy as np
    from PIL import Image
    import creator_facial_hair_icons as icons
except ImportError:   # pragma: no cover
    np = None

SKIN = (200, 150, 120)
BACK = (40, 50, 90)


@unittest.skipIf(np is None, 'needs numpy and Pillow')
class Plans(unittest.TestCase):
    def test_every_picture_once_within_the_line_limit(self):
        texts = icons.plans(range(7))
        self.assertGreater(len(texts), 1)
        shots = []
        for text in texts:
            lines = text.splitlines()
            self.assertLessEqual(len(lines), icons.PLAN_MAX)
            face = icons.CONFIG['state_face']
            for i, line in enumerate(lines):
                if line.startswith('face '):
                    face = int(line[5:])
                elif line.startswith('shot face'):
                    shots.append(line[5:])
                    self.assertEqual(int(line[9]), face, line)   # the plan has changed to that face in this very game
                    self.assertEqual(lines[i + 1], 'framedump', line)
        want = [f'face{f}-{kind}{n}' for f in range(7) for kind, count in icons.STYLES.items() for n in range(count + 1)]
        self.assertEqual(shots, want)

    def test_some_pictures_again(self):
        text, = icons.plans(range(7), ['face2-beard4', 'face5-mustache0'])
        shots = [line[5:] for line in text.splitlines() if line.startswith('shot face')]
        self.assertEqual(shots, ['face2-beard0', 'face2-beard4', 'face5-mustache0'])
        with self.assertRaises(ValueError):
            icons.plans(range(7), ['face2-beard9'])

    def test_every_picture_resets_the_idle_pose(self):
        for text in icons.plans([0]):
            self.assertEqual(text.count('\nfacialhair '), text.count('\npad 0 32000 0 0\n'))
            self.assertEqual(text.count('\nfacialhair '), text.count('\ntime 12:00\nwarp '))


@unittest.skipIf(np is None, 'needs numpy and Pillow')
class CutOut(unittest.TestCase):
    def picture(self):
        """A round head on a dark backdrop with a rim of grass under its chin, olive and dark green, and its depth with
        a stray piece."""
        y, x = np.mgrid[0:200, 0:200]
        head = (x - 100) ** 2 + (y - 90) ** 2 < 60 ** 2
        rgb = np.zeros((200, 200, 3), np.uint8)
        rgb[:] = BACK
        rgb[head] = SKIN
        rim = head & (y > 140)
        rgb[rim] = (110, 130, 60)
        rgb[rim & (x > 100)] = (33, 46, 38)
        depth = np.full((200, 200), 255, np.uint8)
        depth[head] = 50
        depth[10:18, 10:18] = 50
        return rgb, depth, head, rim

    def test_stray_pieces_and_green_rim_go(self):
        rgb, depth, head, rim = self.picture()
        mask = icons.player_mask(rgb, depth)
        self.assertFalse(mask[14, 14])
        self.assertTrue(mask[90, 100])
        self.assertFalse((mask & ~head).any())
        self.assertLess(mask[rim].mean(), 0.2)
        self.assertGreater(mask[head & ~rim].mean(), 0.9)

    def test_shrink_is_the_mean_of_the_covered_area(self):
        rgb = np.zeros((300, 300, 3), np.uint8)
        rgb[:, ::2] = 200                       # stripes one pixel wide: their mean is 100
        mask = np.ones((300, 300), bool)
        mask[:, 150:] = False
        cell = icons.shrink(rgb, mask, [0.5, -10.0, -10.0])
        self.assertEqual(cell.shape, (104, 104, 4))
        self.assertEqual(cell[50, 20].tolist(), [100, 100, 100, 255])
        self.assertEqual(cell[50, 100].tolist(), [0, 0, 0, 0])
        with self.assertRaises(AssertionError):
            icons.shrink(rgb, mask, [1.5, 0.0, 0.0])

    def test_palette_png_keeps_alpha(self):
        r = np.random.default_rng(1)
        y, x = np.mgrid[0:104, 0:104]
        cell = np.dstack([x * 2, y * 2, r.integers(90, 110, x.shape), np.clip((x - 10) * 12, 0, 255)]).astype(np.uint8)
        cell[cell[..., 3] == 0] = 0
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'cell.png'
            icons.save_palette(path, cell)
            with Image.open(path) as im:
                self.assertEqual(im.mode, 'P')
                back = np.asarray(im.convert('RGBA'), int)
        self.assertEqual(int(np.count_nonzero((back[..., 3] == 0) != (cell[..., 3] == 0))), 0)
        self.assertTrue((back[cell[..., 3] == 255, 3] == 255).all())
        self.assertLess(np.abs(back - cell).mean(), 3)

    def test_margin_check(self):
        crop = [1.0, 0.0, -20.0]                # cell x = shot x, cell y = shot y - 20
        none = np.full((200, 200, 3), 150, np.uint8)
        styled = none.copy()
        styled[60:90, 30:70] = 0                # inside the cell
        self.assertEqual(icons.margin_flaws(icons.hair_box(styled, none, crop, 'mustache')), [])
        styled[60:90, 1:70] = 0                 # one cell pixel from the left edge
        self.assertEqual(icons.margin_flaws(icons.hair_box(styled, none, crop, 'mustache')), ['left margin +1.0'])
        self.assertEqual(icons.margin_flaws(icons.hair_box(styled, none, crop, 'beard')), [])
        self.assertEqual(icons.margin_flaws(icons.hair_box(none, none, crop, 'beard')), ['no facial hair in the picture'])


@unittest.skipIf(np is None, 'needs numpy and Pillow')
class Runs(unittest.TestCase):
    def test_a_finished_run_becomes_cells_and_loses_its_dumps(self):
        view = icons.CONFIG['faces']['0']['mustache']
        s, tx, ty = view['crop']
        picture = np.zeros((2160, 3840, 3), np.uint8)
        picture[:] = BACK
        depth = np.full((2160, 3840), 255, np.uint8)
        # a head that ends where the settings expect the face's outline
        rows = dict((int(y), int(x)) for y, x in view['outline'])
        ys = sorted(rows)
        left = int(-tx / s) - 100
        for y in range(int(-ty / s) - 100, int((104 - ty) / s) + 100):
            right = int(np.interp(y, ys, [rows[k] for k in ys]))
            picture[y, left:right + 1] = SKIN
            depth[y, left:right + 1] = 40
        styled = picture.copy()
        my, mx = int((60 - ty) / s), int((40 - tx) / s)
        styled[my:my + 30, mx:mx + 60] = (20, 20, 30)
        with tempfile.TemporaryDirectory() as tmp:
            run, out = Path(tmp) / 'run', Path(tmp) / 'out'
            (run / 'dump' / 'cap01').mkdir(parents=True)
            (run / 'dump' / 'cap02').mkdir()
            (run / 'plan.txt').write_text('shot face0-mustache0\nframedump\nshot face0-mustache1\nframedump\n',
                                          encoding='utf-8')
            Image.fromarray(picture).save(icons.shot(run, 'face0-mustache0'), compress_level=1)
            Image.fromarray(styled).save(icons.shot(run, 'face0-mustache1'), compress_level=1)
            for name in ('pass_0001_td_3840x2160_130_d32fs8.png', 'pass_0002_td_3840x2160_130_d32fs8.png'):
                Image.fromarray(depth).save(run / 'dump' / 'cap01' / name, compress_level=1)
                Image.fromarray(depth).save(run / 'dump' / 'cap02' / name, compress_level=1)
            said = io.StringIO()
            with contextlib.redirect_stdout(said):
                code = icons.cut([run], out)
            self.assertFalse((run / 'dump' / 'cap01').exists())
            self.assertTrue((run / 'face0-mustache1.mask.png').is_file())
            self.assertEqual(sorted(p.name for p in out.iterdir()), ['face0-mustache0.png', 'face0-mustache1.png'])
            with Image.open(out / 'face0-mustache1.png') as im:
                self.assertEqual((im.size, im.mode), ((104, 104), 'P'))
        # the other pictures of the face have none in this run; this one has nothing wrong
        self.assertEqual(code, 1)
        self.assertNotIn('FLAW face0-mustache0:', said.getvalue())
        self.assertNotIn('FLAW face0-mustache1:', said.getvalue())
        self.assertIn('FLAW face0-mustache2: no picture', said.getvalue())

def decode_bc7(data, size):
    """BC7 mode 6 blocks, row by row, to a (size, size, 4) picture; the only mode the encoder writes."""
    bits = np.unpackbits(np.frombuffer(data, np.uint8).reshape(-1, 16), axis=1, bitorder='little').astype(np.int32)

    def field(at, width):
        return (bits[:, at:at + width] << np.arange(width)).sum(1)

    assert (field(0, 7) == 64).all(), 'not BC7 mode 6'
    e = np.array([[field(7 + 14 * ch + 7 * end, 7) * 2 + field(63 + end, 1) for ch in range(4)] for end in (0, 1)])
    weights = np.array([0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64])
    index = np.stack([field(65, 3)] + [field(68 + 4 * i, 4) for i in range(15)], 1)          # (blocks, 16)
    w = weights[index][..., None]
    px = ((64 - w) * e[0].T[:, None] + w * e[1].T[:, None] + 32) >> 6                        # (blocks, 16, 4)
    n = size // 4
    return px.reshape(n, n, 4, 4, 4).transpose(0, 2, 1, 3, 4).reshape(size, size, 4).astype(np.uint8)


def difference(a, b):
    """Mean squared difference of two RGBA pictures as seen: colour weighted by alpha, and alpha itself."""
    def seen(c):
        c = c.astype(np.float64)
        return np.dstack([c[..., :3] * c[..., 3:] / 255, c[..., 3]])
    return float(((seen(a) - seen(b)) ** 2).mean())


@unittest.skipIf(np is None, 'needs numpy and Pillow')
class Pack(unittest.TestCase):
    def test_transparent_pixels_take_the_colour_around_them(self):
        cell = np.zeros((8, 8, 4), np.uint8)
        cell[3:5, 3:5] = (200, 100, 50, 255)
        filled = icons.fill_colour(cell)
        self.assertTrue((filled[..., :3] == (200, 100, 50)).all())
        self.assertTrue((filled[..., 3] == cell[..., 3]).all())

    def test_the_committed_files_hold_the_pngs(self):
        folder = ROOT / 'assets' / 'creator-facial-hair'
        for kind, count in icons.STYLES.items():
            data = (folder / f'{kind}.bc7').read_bytes()
            files = icons.cell_files(folder, kind)
            self.assertEqual([p.stem for p in files][:count + 2],
                             [f'face0-{kind}{n}' for n in range(count + 1)] + [f'face1-{kind}0'])
            self.assertEqual(len(data), 7 * (count + 1) * 13520, kind)
            for i, path in enumerate(files):
                with Image.open(path) as im:
                    png = np.asarray(im.convert('RGBA'))
                at = i * 13520
                # The limits sit above the encoder's own loss (at most 9 and 35 on the set as made) and below the
                # difference of the two most alike pictures (67 and 54), so a swapped picture fails.
                for size, rgba, length, limit in zip((104, 52), icons.mip_chain(png), (10816, 2704), (20, 45)):
                    self.assertLess(difference(decode_bc7(data[at:at + length], size), rgba), limit, f'{path.stem} at {size}')
                    at += length


class Donors(unittest.TestCase):
    def test_the_program_knows_the_styles_the_pictures_show(self):
        """runtime/avatar_beard_icons.c shows the pictures only for the head mod built from these donor heads."""
        text = (ROOT / 'runtime' / 'avatar_beard_icons.c').read_text(encoding='utf-8')
        names = {kind: tuple(re.findall(r'"(fc\d{6})"', re.search(kind + r'_donors\[[^\]]*\] = \{(.*?)\};', text, re.S).group(1)))
                 for kind in ('mustache', 'beard')}
        source = (ROOT / 'tools' / 'beard_mod.py').read_text(encoding='utf-8')   # it needs Python 3.14 to import
        goatee = re.search(r"^GOATEE = '(fc\d+)'", source, re.M).group(1)
        for kind, var in (('mustache', 'DONORS_UPPER'), ('beard', 'DONORS_LOWER')):
            line = re.search('^' + var + r' = \((.*?)\)', source, re.M).group(1).replace('GOATEE', repr(goatee))
            self.assertEqual(names[kind], tuple(re.findall(r'fc\d{6}', line)), var)


if __name__ == '__main__':
    unittest.main()
