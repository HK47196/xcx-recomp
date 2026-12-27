""".nup game files (installer/nup.py): the base game, its update and add-on content read in place, with no keys. The
packages here are synthetic, written by the small packer below from SPEC.md of github.com/a55uka/nup. No game data.

Run: python tests/installer_nup_test.py   (needs the installer's packages: tools/requirements-installer.txt)
"""
import contextlib
import errno
import hashlib
import io
import json
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(ROOT), str(ROOT / 'tools')]
from installer import cli, extracted, game_files, nup, steps  # noqa: E402
from installer.guilogic import Form  # noqa: E402
from installer.runner import InstallError  # noqa: E402
from installer.steps import aoc_index  # noqa: E402
from romfs_files import path_key  # noqa: E402

APP = 0x0100453019AA8000
try:
    import compression.zstd as zstd
except ImportError:   # before Python 3.14: the members are stored raw
    zstd = None


def nest(flat):
    """{'a/b': data} as {'a': {'b': data}}."""
    out = {}
    for path, data in flat.items():
        *dirs, name = path.split('/')
        node = out
        for d in dirs:
            node = node.setdefault(d, {})
        node[name] = data
    return out


def pack(packages, compress=False):
    """A .nup of packages [(title id, kind, version, {'exefs': {...}, 'romfs': {...}})], as SPEC.md lays it out."""
    dirs, files = [], []   # dirs: [name, [('d', index) or ('f', index)]]; files: (name, data)

    def add_dir(name, tree):
        index = len(dirs)
        dirs.append([name, []])
        for key in sorted(tree, key=str.encode):
            value = tree[key]
            if isinstance(value, dict):
                dirs[index][1].append(('d', add_dir(key, value)))
            else:
                files.append((key, value))
                dirs[index][1].append(('f', len(files) - 1))
        return index

    records = []
    for title_id, kind, version, content in packages:
        root = add_dir('', {name: nest(tree) if name == 'romfs' else tree for name, tree in content.items()})
        named = {dirs[i][0]: i for t, i in dirs[root][1] if t == 'd'}
        records.append((title_id, root, named.get('exefs', nup.NO_DIR), named.get('romfs', nup.NO_DIR), version,
                        kind))
    pool, where = b'', {}
    for name in [d[0] for d in dirs] + [f[0] for f in files]:
        raw = name.encode()
        if raw not in where:
            where[raw] = len(pool)
            pool += raw
    children = []
    firsts = []
    for _, kids in dirs:
        firsts.append(len(children))
        children += [i if t == 'd' else len(dirs) + i for t, i in kids]
    head = 0x30 + 0x40 * len(records) + 0x18 * len(dirs) + 0x50 * len(files)
    pool_off = head + 4 * len(children)
    toc_size = pool_off + len(pool)
    blob_offset = -(-(0x80 + toc_size) // 16) * 16
    blob, extents = bytearray(), []
    for _, data in files:
        stored, codec = data, nup.RAW
        if compress and zstd and data:
            stored, codec = zstd.compress(data), nup.ZSTD
        blob += bytes(-len(blob) % 16)
        extents.append((blob_offset + len(blob) if data else 0, len(stored) if data else 0, codec))
        blob += stored
    toc = bytearray(struct.pack('<4sIQQQQQ', b'TOC\x01', len(records), len(dirs), len(files), pool_off, len(pool), 0))
    for title_id, root, exefs, romfs, version, kind in records:
        toc += struct.pack('<QIIIIBBHIQI20s', title_id, root, exefs, romfs, version, kind, 0, 0, 0, 0, 0, b'')
    for (name, kids), first in zip(dirs, firsts):
        toc += struct.pack('<IIIIQ', where[name.encode()], len(name.encode()), first, len(kids), 0)
    for (name, data), (offset, size, codec) in zip(files, extents):
        toc += struct.pack('<IIQQQ32sBBH12s', where[name.encode()], len(name.encode()), len(data), offset, size,
                           hashlib.sha256(data).digest(), codec, 0, 0, b'')
    toc += struct.pack(f'<{len(children)}I', *children) + pool
    assert len(toc) == toc_size
    file_size = blob_offset + len(blob)
    head = struct.pack('<4sHHQQ32sQQII16s32s', b'NUP\x01', 0x80, 1, 0x80, toc_size, hashlib.sha256(toc).digest(),
                       blob_offset, file_size, len(records), 0, b'', b'')
    return head + bytes(toc) + bytes(blob_offset - 0x80 - toc_size) + bytes(blob)


BASE_ROMFS = {'a/b.dat': os.urandom(3000), 'c.bin': b'base c', 'd/e/f.x': b''}
UPDATE_ROMFS = {'c.bin': b'updated c', 'g/new.dat': os.urandom(70000)}
DLC_ROMFS = {'dlc/one.bin': b'add-on'}


def full_game(compress=False):
    return pack([
        (APP, nup.BASE, 0, {'exefs': {'main': b'base main', 'main.npdm': b'npdm'}, 'romfs': BASE_ROMFS}),
        (APP + 0x800, nup.UPDATE, 0x20000, {'exefs': {'main': b'2.0 main', 'main.npdm': b'npdm'},
                                            'romfs': UPDATE_ROMFS}),
        (APP + 0x1001, nup.ADDON, 0, {'romfs': DLC_ROMFS}),
        (0x0100000000010000, nup.ADDON, 0, {'romfs': {'other.bin': b'another game'}}),
    ], compress)


def read(member):
    with member.open('rb') as f:
        out = b''
        while piece := f.read(1000):
            out += piece
        return out


class NupTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, data, name='game.nup'):
        path = self.dir / name
        path.write_bytes(data)
        return path

    def test_recognised_by_its_contents(self):
        self.assertTrue(nup.is_nup(self.write(full_game(), 'renamed.bin')))
        self.assertFalse(nup.is_nup(self.write(b'PFS0' + bytes(60), 'x.nup')))
        self.assertFalse(nup.is_nup(self.dir))

    def test_update_over_base_and_add_on_content(self):
        for compress in (False, True):
            found = nup.game(self.write(full_game(compress)), APP)
            self.assertEqual(read(found['exefs']['main']), b'2.0 main')
            self.assertEqual({p: read(m) for p, m in found['romfs'].items()}, BASE_ROMFS | UPDATE_ROMFS)
            self.assertEqual(list(found['aoc']), [f'{APP + 0x1001:016X}'])   # the other game's add-on is left out
            self.assertEqual(aoc_index(next(iter(found['aoc']))), 1)
            self.assertEqual(found['versions'], [0x20000])

    def test_base_alone_is_the_program(self):
        found = nup.game(self.write(pack([(APP, nup.BASE, 0, {'exefs': {'main': b'm'}, 'romfs': BASE_ROMFS})])), APP)
        self.assertEqual(read(found['exefs']['main']), b'm')
        self.assertEqual((found['aoc'], found['versions']), ({}, []))

    def test_another_game_is_refused(self):
        path = self.write(pack([(0x0100000000010000, nup.BASE, 0, {'exefs': {'main': b'm'}})]))
        with self.assertRaisesRegex(nup.NupError, 'no program'):
            nup.game(path, APP)

    def test_damage_is_found(self):
        data = bytearray(full_game())
        data[0x100] ^= 1   # inside the table of contents
        with self.assertRaisesRegex(nup.NupError, 'SHA-256'):
            nup.Package(self.write(bytes(data)))
        with self.assertRaisesRegex(nup.NupError, 'bytes'):
            nup.Package(self.write(full_game()[:-1], 'short.nup'))

    def test_names_that_leave_a_folder_are_refused(self):
        for name in ('..', 'x:name', 'main:x', 'a\\b'):
            path = self.write(pack([(APP, nup.BASE, 0, {'exefs': {'main': b'm'}, 'romfs': {name: b'x'}})]))
            with self.subTest(name), self.assertRaisesRegex(nup.NupError, 'bad name'):
                nup.game(path, APP)

    def test_romfs_goes_through_the_loose_file_check(self):
        found = nup.game(self.write(full_game(True)), APP)
        files = BASE_ROMFS | UPDATE_ROMFS
        table = {'version': '2.0.0', 'romfs_sha256': 'ab' * 32,
                 'files': {path_key(p): [len(d), hashlib.sha256(d).hexdigest()] for p, d in files.items()}}
        members = sorted(found['romfs'].items(), key=lambda e: e[0].encode())
        checked = extracted.check_loose(self.dir / 'game.nup', table, files=members)
        report = extracted.pack_loose(checked, table, self.dir / 'out')
        image = (self.dir / 'out' / 'romfs.bin').read_bytes()
        for e in report['files']:
            self.assertEqual(image[e['offset']:e['offset'] + e['size']], files[e['path']])
        table['files'][path_key('c.bin')] = [6, hashlib.sha256(b'base c').hexdigest()]   # wants the base game's file
        with self.assertRaises(InstallError) as caught:
            extracted.check_loose(self.dir / 'game.nup', table, files=members)
        self.assertEqual(caught.exception.id, 'check.romfs_files_wrong')

    @unittest.skipUnless(zstd, 'compression.zstd needs Python 3.14')
    def test_damaged_zstd_data_in_the_romfs_says_so(self):
        path = self.write(full_game(True))
        options = SimpleNamespace(game=path, base=None, update=None, dlc=None, keys=None)
        game_files.resolve(options, self.dir / 'temp')
        with path.open('r+b') as f:   # the start of the file's zstd frame
            f.seek(dict(options.extracted['files'])['g/new.dat'].offset)
            f.write(bytes(4))
        files = BASE_ROMFS | UPDATE_ROMFS
        table = {'version': '2.0.0', 'romfs_sha256': 'ab' * 32,
                 'files': {path_key(p): [len(d), hashlib.sha256(d).hexdigest()] for p, d in files.items()}}
        ctx = SimpleNamespace(options=options, dest=self.dir / 'out', reporter=mock.Mock(), layout=None, state={},
                              forced=set())
        with mock.patch.object(steps, 'expected_update'), \
                mock.patch.object(steps.extract, 'exefs_problems', return_value=[]), \
                mock.patch.object(steps.extract, 'romfs_verified', return_value=False), \
                mock.patch.object(steps.extracted, 'table_of', return_value=table), \
                self.assertRaises(InstallError) as caught:
            steps.Extract().run_extracted(ctx)
        self.assertEqual((caught.exception.id, caught.exception.params['path']), ('check.input_damaged', str(path)))

    def test_add_on_content_is_written_as_hactool_would(self):
        found = nup.game(self.write(full_game(True)), APP)
        nup.write_tree(next(iter(found['aoc'].values())), self.dir / 'aoc' / '1')
        self.assertEqual((self.dir / 'aoc' / '1' / 'dlc' / 'one.bin').read_bytes(), b'add-on')

    def test_a_changed_byte_in_add_on_content_is_found(self):
        data = full_game()
        self.assertEqual(data.count(b'add-on'), 1)   # stored raw, so nothing else would notice
        found = nup.game(self.write(data.replace(b'add-on', b'add-oN')), APP)
        with self.assertRaisesRegex(nup.NupError, 'one.bin: fails its SHA-256'):
            nup.write_tree(next(iter(found['aoc'].values())), self.dir / 'aoc' / '1')

    def run_dlc(self, data=None, **options):
        """The add-on step into self.dir/out, from the .nup data given or the options (dlc, keys)."""
        options = SimpleNamespace(**{'dlc': None, 'keys': None, 'extracted': None} | options)
        if data is not None:
            path = self.write(data)
            options.extracted = {'nup': path, 'aoc': nup.game(path, APP)['aoc']}
        ctx = SimpleNamespace(options=options, dest=self.dir / 'out', temp=self.dir / 'temp', reporter=mock.Mock(),
                              layout=SimpleNamespace(hactool=Path('hactool')),
                              state={'steps': {'dlc': {'key': 'k', 'indices': [1, 2]}}})
        return steps.Dlc().run(ctx)

    def installed_add_on_content(self):
        """{path under aoc/: contents}; the step's own folder must be gone."""
        self.assertFalse((self.dir / 'out' / 'aoc.part').exists())
        aoc = self.dir / 'out' / 'aoc'
        return {p.relative_to(aoc).as_posix(): p.read_bytes() for p in aoc.rglob('*') if p.is_file()}

    @staticmethod
    def add_ons(*contents):
        """A .nup whose add-on content 1, 2, ... hold one.bin with these contents."""
        return pack([(APP, nup.BASE, 0, {'exefs': {'main': b'main'}, 'romfs': BASE_ROMFS}),
                     *((APP + 0x1001 + n, nup.ADDON, 0, {'romfs': {'one.bin': c}}) for n, c in enumerate(contents))])

    def test_damaged_add_on_content_is_not_installed(self):
        (self.dir / 'out').mkdir()
        good = self.add_ons(b'first', b'second')
        damaged = self.add_ons(b'newer', b'second').replace(b'second', b'secOnd')
        with self.assertRaises(InstallError) as caught:
            self.run_dlc(damaged)
        self.assertEqual(caught.exception.id, 'check.input_damaged')
        self.assertEqual(self.installed_add_on_content(), {})   # the game mounts any aoc/<index>/ there is
        self.assertEqual(self.run_dlc(good), {'indices': [1, 2]})
        with self.assertRaises(InstallError):
            self.run_dlc(damaged)
        self.assertEqual(self.installed_add_on_content(), {'1/one.bin': b'first', '2/one.bin': b'second'})

    def test_add_on_content_replaces_an_earlier_copy(self):
        for stale in ('aoc/1/old.bin', 'aoc.part/7/killed.bin'):
            (self.dir / 'out' / stale).parent.mkdir(parents=True)
            (self.dir / 'out' / stale).write_bytes(b'old')
        self.assertEqual(self.run_dlc(self.add_ons(b'first')), {'indices': [1]})
        self.assertEqual(self.installed_add_on_content(), {'1/one.bin': b'first'})

    def test_add_on_content_with_an_empty_romfs_is_installed(self):
        (self.dir / 'out').mkdir()
        self.assertEqual(self.run_dlc(pack([
            (APP, nup.BASE, 0, {'exefs': {'main': b'main'}, 'romfs': BASE_ROMFS}),
            (APP + 0x1001, nup.ADDON, 0, {'romfs': {}})])), {'indices': [1]})
        self.assertTrue((self.dir / 'out' / 'aoc' / '1').is_dir())

    def test_a_damaged_nsp_leaves_the_add_on_content_as_it_was(self):
        (self.dir / 'out').mkdir()
        nsp, keys = self.dir / 'dlc.nsp', self.dir / 'prod.keys'
        nsp.write_bytes(b'')
        keys.write_bytes(b'')
        code, log = 0, ''

        def hactool(cmd, env):
            out = Path(next(a for a in cmd if a.startswith('--romfsdir=')).split('=', 1)[1])
            out.mkdir()
            (out / 'one.bin').write_bytes(b'bad' if code or 'FAIL' in log else b'whole')
            return code, log

        with mock.patch.multiple(steps, load_keys=mock.Mock(), hactool_prod_keys=mock.Mock(), copy_range=mock.Mock(),
                                 plain_input=lambda ctx, path: path,
                                 dlc_record=lambda f, path, k: (f'{APP + 0x1001:016X}', {'nca_offset': 0, 'size': 0})), \
                mock.patch.object(steps.extract, 'run_hactool', hactool):
            # hactool that stops part way, and one that writes all of it with a failed hash, which exits 0
            failures = ((1, '', 'dlc.extract_failed'), (0, '    Level 5 (FAIL):\n', 'check.input_damaged'))
            for earlier in ({}, {'1/one.bin': b'whole'}):
                for code, log, error in failures:
                    with self.subTest(error, earlier=earlier):
                        with self.assertRaises(InstallError) as caught:
                            self.run_dlc(dlc=[nsp], keys=keys)
                        self.assertEqual(caught.exception.id, error)
                        self.assertEqual(self.installed_add_on_content(), earlier)
                code, log = 0, '    Level 5 (GOOD):\n'
                self.assertEqual(self.run_dlc(dlc=[nsp], keys=keys), {'indices': [1]})
                self.assertEqual(self.installed_add_on_content(), {'1/one.bin': b'whole'})

    def test_add_on_content_that_cannot_be_swapped_in_leaves_the_earlier_copy(self):
        (self.dir / 'out').mkdir()
        self.run_dlc(self.add_ons(b'first', b'second', b'third'))
        rename = os.rename

        def fails(src, dst):
            if Path(src).name == '2' and Path(src).parent.name == 'aoc.part':
                raise OSError(errno.EIO, 'no')
            rename(src, dst)

        with mock.patch.object(steps.os, 'rename', fails), self.assertRaises(OSError):
            self.run_dlc(self.add_ons(b'new 1', b'new 2', b'new 3'))
        self.assertEqual(self.installed_add_on_content(),
                         {'1/one.bin': b'new 1', '2/one.bin': b'second', '3/one.bin': b'third'})

    def test_a_swap_that_stopped_half_way_is_undone_by_the_next_run(self):
        (self.dir / 'out').mkdir()
        self.run_dlc(self.add_ons(b'first', b'second'))
        rename = os.rename

        def fails(src, dst):   # neither the new copy nor the earlier one can go to aoc/1
            if Path(dst).name == '1':
                raise OSError(errno.EIO, 'no')
            rename(src, dst)

        with mock.patch.object(steps.os, 'rename', fails), self.assertRaises(OSError):
            self.run_dlc(self.add_ons(b'new 1', b'new 2'))
        self.assertTrue((self.dir / 'out' / 'aoc.part' / '1.old').is_dir())   # as a run killed there leaves it
        self.assertEqual(self.run_dlc(), {'indices': [1, 2]})   # nothing chosen
        self.assertEqual(self.installed_add_on_content(), {'1/one.bin': b'first', '2/one.bin': b'second'})

    def test_a_folder_held_for_a_moment_does_not_fail_the_swap(self):
        (self.dir / 'out').mkdir()
        self.run_dlc(self.add_ons(b'first'))
        rename, held = os.rename, [True, True]

        def refused(src, dst):   # as Windows does while another program has a file of the folder open
            if held:
                held.pop()
                raise PermissionError(errno.EACCES, 'held')
            rename(src, dst)

        with mock.patch.object(steps.os, 'rename', refused), mock.patch.object(steps.time, 'sleep') as sleep:
            self.run_dlc(self.add_ons(b'newer'))
        self.assertEqual(sleep.call_count, 2)
        self.assertEqual(self.installed_add_on_content(), {'1/one.bin': b'newer'})

    def test_add_on_content_goes_where_a_linked_aoc_folder_points(self):
        real = self.dir / 'elsewhere' / 'content'
        real.mkdir(parents=True)
        (self.dir / 'out').mkdir()
        if os.name == 'nt':
            import _winapi
            _winapi.CreateJunction(str(real), str(self.dir / 'out' / 'aoc'))
        else:
            (self.dir / 'out' / 'aoc').symlink_to(real)
        for content in (b'first', b'newer'):
            self.run_dlc(self.add_ons(content))
            self.assertEqual((real / '1' / 'one.bin').read_bytes(), content)
        self.assertEqual([p.name for p in real.parent.iterdir()], ['content'])

    def test_game_option_needs_no_keys_or_update(self):
        path = self.write(full_game())
        options = SimpleNamespace(game=path, base=None, update=self.dir / 'update.nsp', dlc=None, keys=None)
        game_files.resolve(options, self.dir / 'temp')
        self.assertIsNone(options.update)
        found = options.extracted
        self.assertEqual((found['exefs'] / 'main').read_bytes(), b'2.0 main')
        self.assertEqual(found['nup'], path)
        self.assertEqual([p for p, _ in found['files']], sorted(BASE_ROMFS | UPDATE_ROMFS, key=str.encode))

    def test_damaged_file_says_so(self):
        options = SimpleNamespace(game=self.write(full_game()[:-1]), base=None, update=None, dlc=None, keys=None)
        with self.assertRaises(InstallError) as caught:
            game_files.resolve(options, self.dir / 'temp')
        self.assertEqual(caught.exception.id, 'check.input_damaged')

    def test_a_disk_error_before_the_steps_ends_with_the_events(self):
        path = self.write(full_game())
        blocked = self.dir / 'blocked'
        blocked.write_bytes(b'')   # a file where the temp folder should be
        full = OSError(errno.ENOSPC, 'No space left on device')
        for temp, error in ((self.dir / 'temp', full), (blocked, None)):
            out = io.StringIO()
            with self.subTest(temp.name), contextlib.redirect_stdout(out), \
                    mock.patch.object(nup, 'write_tree', side_effect=error):
                code = cli.main(['--game', str(path), '--lang', 'en-US', '--dest', str(self.dir / 'out'),
                                 '--temp', str(temp)])
            events = [json.loads(line) for line in out.getvalue().splitlines()]
            self.assertEqual((code, [e['type'] for e in events]), (1, ['error', 'end']))
            self.assertEqual((events[0]['id'], events[1]['result']), ('internal', 'failed'))

    def test_window_asks_for_no_update_or_keys(self):
        path = self.write(full_game())
        form = Form(base=str(path), lang='en-US', dest=str(self.dir / 'out'))
        self.assertTrue(form.nup_game())
        self.assertEqual(form.problems(), [])
        cmd = form.command('py.exe')
        self.assertEqual(cmd[cmd.index('--base') + 1], str(path))
        self.assertNotIn('--update', Form(base=str(path), update=str(path), lang='en-US',
                                          dest=str(self.dir / 'out')).command('py.exe'))
        self.assertEqual(Form(base=str(path), dlc=str(path), lang='en-US', dest=str(self.dir / 'out')).problems(),
                         ['ui.need_keys'])   # an add-on content file beside it still opens with the keys


if __name__ == '__main__':
    unittest.main()
