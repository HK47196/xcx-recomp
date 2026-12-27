"""The F12 screenshot (runtime/screenshot.c) through tests/screenshot_check.c: the PNG files read back to the pixels that
went in, are named by version and time, never replace one another, and a file that can't be written is reported.

    python tests/screenshot_test.py        (needs clang: MSYS2 UCRT64, or XCX_CLANG=<path to clang>; it skips without
                                            one, unless XCX_REQUIRE_CLANG=1, as on CI, makes that a failure)
"""
import os
import shutil
import struct
import subprocess
import unittest
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
W, H = 61, 40


def clang():
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


def read_png(path):
    """The rows of an 8-bit RGB PNG, every checksum checked by zlib, not by our own code."""
    d = path.read_bytes()
    assert d[:8] == b'\x89PNG\r\n\x1a\n'
    at, chunks = 8, []
    while at < len(d):
        n, kind = struct.unpack('>I4s', d[at:at + 8])
        body = d[at + 8:at + 8 + n]
        assert struct.unpack('>I', d[at + 8 + n:at + 12 + n])[0] == zlib.crc32(kind + body), kind
        chunks.append((kind, body))
        at += 12 + n
    assert [k for k, _ in chunks] == [b'IHDR', b'sRGB', b'IDAT', b'IEND']
    w, h, *rest = struct.unpack('>IIBBBBB', chunks[0][1])
    assert rest == [8, 2, 0, 0, 0]
    raw = zlib.decompress(chunks[2][1])   # checks the Adler-32 too
    assert len(raw) == h * (1 + 3 * w)
    rows, up = [], bytes(3 * w)
    for y in range(h):
        line = bytearray(raw[y * (1 + 3 * w) + 1:(y + 1) * (1 + 3 * w)])
        assert raw[y * (1 + 3 * w)] == 4   # Paeth
        for i in range(3 * w):
            a, b, c = line[i - 3] if i > 2 else 0, up[i], up[i - 3] if i > 2 else 0
            p = a + b - c
            pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
            line[i] = line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c) & 255
        up = bytes(line)
        rows.append(up)
    return w, h, b''.join(rows)


def picture():
    """tests/screenshot_check.c's picture: noise, a ramp, one flat color; RGBA."""
    seed, px = 1, bytearray()
    for y in range(H):
        for x in range(W):
            for c in range(4):
                seed = (seed * 1103515245 + 12345) & 0xffffffff
                px.append((seed >> 16 if y < 10 else 3 * x + 5 * y + 40 * c if y < 25 else 200) & 255)
    return px


class Screenshot(unittest.TestCase):
    def test_files(self):
        cc = clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')
        work = ROOT / 'build' / 'test' / 'screenshot'
        shutil.rmtree(work, ignore_errors=True)
        shots = work / 'screenshots'
        shots.mkdir(parents=True)
        exe = work / ('screenshot_check.exe' if os.name == 'nt' else 'screenshot_check')
        env = dict(os.environ)
        if os.name == 'nt':
            env['PATH'] = str(Path(cc).parent) + os.pathsep + env.get('PATH', '')
        subprocess.run([cc, '-O1', '-std=gnu11', '-Wall', '-Wextra', '-Wno-unused-parameter', '-ffunction-sections',
                        '-Wl,--gc-sections', '-I', str(ROOT / 'runtime'), str(ROOT / 'tests' / 'screenshot_check.c'),
                        str(ROOT / 'runtime' / 'screenshot.c'), str(ROOT / 'runtime' / 'png_pack.c'),
                        str(ROOT / 'runtime' / 'mod_zip.c'), '-o', str(exe)],
                       check=True, env=env)
        r = subprocess.run([str(exe), str(work)], capture_output=True, text=True, env=env)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        px = picture()
        rgb = bytes(v for i, v in enumerate(px) if i % 4 != 3)
        bgr = bytes(px[i + 2 - k] for i in range(0, len(px), 4) for k in range(3))
        files = sorted(shots.iterdir(), key=lambda p: (len(p.name), p.name))
        self.assertEqual(len(files), 3)
        for path, want in zip(files, (rgb, bgr, rgb)):
            self.assertEqual(read_png(path), (W, H, want), path.name)


if __name__ == '__main__':
    unittest.main()
