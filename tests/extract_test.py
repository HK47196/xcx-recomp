"""tools/extract.py manifest loading, base handling and upd cache discovery on synthetic files. No game files.

    python tests/extract_test.py
"""
import hashlib
import json
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import extract  # noqa: E402


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def write_exefs(exefs, files):
    exefs.mkdir(parents=True, exist_ok=True)
    for name, data in files.items():
        (exefs / name).write_bytes(data)


def fake_manifests():
    base_files = {name: f'base-{name}'.encode() for name in (*extract.EXEFS_CODE, 'main.npdm')}
    upd_files = {name: f'upd-{name}'.encode() for name in (*extract.EXEFS_CODE, 'main.npdm')}
    romfs_bytes = b'synthetic-merged-romfs'
    base_manifest = {
        'version': 0,
        'display_version': '1.0.0',
        'title_id': '0100453019AA8000',
        'exefs_sha256': {k: sha256(v) for k, v in base_files.items()},
    }
    upd_manifest = {
        'version': '2.0.0',
        'display_version': 'XCX DE 2.0.0',
        'title_id': '0100453019AA8000',
        'exefs_sha256': {k: sha256(v) for k, v in upd_files.items()},
        'romfs': {'size': len(romfs_bytes), 'sha256': sha256(romfs_bytes)},
    }
    return base_files, upd_files, romfs_bytes, {'1.0.0': base_manifest, '2.0.0': upd_manifest}


def write_romfs(romfs, data):
    romfs.mkdir(parents=True, exist_ok=True)
    (romfs / 'romfs.bin').write_bytes(data)
    report = {
        'status': 'pass',
        'romfs_size': len(data),
        'romfs_sha256': sha256(data),
        'files': [],
    }
    (romfs / 'index.json').write_text(json.dumps(report), encoding='utf-8')


class ExtractTest(unittest.TestCase):
    def test_load_expected_uses_only_xcx_manifests_and_canonical_keys(self):
        versions = extract.load_expected()
        self.assertEqual(sorted(versions), ['1.0.0', '2.0.0'])
        self.assertEqual(versions['1.0.0']['version'], 0)
        self.assertNotIn('romfs', versions['1.0.0'])
        self.assertEqual(versions['2.0.0']['version'], '2.0.0')
        self.assertEqual(versions['2.0.0']['display_version'], 'XCX DE 2.0.0')
        self.assertIn('romfs', versions['2.0.0'])

    def test_version_dir_maps_base_and_200_and_rejects_unknown(self):
        self.assertEqual(extract.version_dir({'version': 0}), 'v0')
        self.assertEqual(extract.version_dir({'version': '2.0.0'}), 'upd')
        with self.assertRaises(ValueError):
            extract.version_dir({'version': '9.9.9'})

    def test_identify_update_matches_200_and_rejects_base_or_unknown(self):
        base_files, upd_files, _, versions = fake_manifests()
        with tempfile.TemporaryDirectory() as tmp:
            upd_exefs = Path(tmp) / 'upd'
            base_exefs = Path(tmp) / 'base'
            other_exefs = Path(tmp) / 'other'
            write_exefs(upd_exefs, upd_files)
            write_exefs(base_exefs, base_files)
            write_exefs(other_exefs, {'main': b'unknown-main'})
            self.assertEqual(extract.identify_update(upd_exefs, versions)['version'], '2.0.0')
            with self.assertRaises(ValueError):
                extract.identify_update(base_exefs, versions)
            with self.assertRaises(ValueError):
                extract.identify_update(other_exefs, versions)

    def test_main_skips_base_romfs_when_manifest_has_no_romfs(self):
        base_files, upd_files, romfs_bytes, versions = fake_manifests()
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            base_nsp = tmp / 'base.nsp'
            upd_nsp = tmp / 'update.nsp'
            keys = tmp / 'dummy.keys'
            work = tmp / 'work'
            base_nsp.write_bytes(b'base')
            upd_nsp.write_bytes(b'upd')
            keys.write_text('', encoding='utf-8')
            calls = []

            def fake_extract_exefs(game, _keys, out, _logs, *, update):
                calls.append(('exefs', update, out.name))
                write_exefs(out / 'exefs', upd_files if update else base_files)
                out.mkdir(parents=True, exist_ok=True)
                (out / 'extraction-manifest.json').write_text(
                    json.dumps({'source': str(game.resolve())}), encoding='utf-8')
                return out / 'exefs'

            def fake_merge(_base, _update, _keys, _hactool, output, _logs):
                calls.append(('merge', output.parent.name))
                write_romfs(output, romfs_bytes)

            def fail_base_romfs(*_args, **_kwargs):
                raise AssertionError('extract_base_romfs must not run without base romfs metadata')

            argv = ['extract.py', '--base', str(base_nsp), '--update', str(upd_nsp),
                    '--keys', str(keys), '--work', str(work)]
            with mock.patch.object(sys, 'argv', argv), \
                    mock.patch.object(extract, 'load_expected', return_value=versions), \
                    mock.patch.object(extract, 'extract_exefs', side_effect=fake_extract_exefs), \
                    mock.patch.object(extract, 'extract_base_romfs', side_effect=fail_base_romfs), \
                    mock.patch.object(extract, 'merge_update_romfs', side_effect=fake_merge), \
                    redirect_stdout(StringIO()):
                extract.main()
            self.assertEqual(calls, [('exefs', False, 'v0'), ('exefs', True, 'update-staging'), ('merge', 'upd')])
            self.assertTrue((work / 'extracted' / 'upd' / 'romfs' / 'index.json').is_file())

    def test_extract_update_reuses_upd_cache_on_repeat_run(self):
        _, upd_files, romfs_bytes, versions = fake_manifests()
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            base_nsp = tmp / 'base.nsp'
            upd_nsp = tmp / 'update.nsp'
            keys = tmp / 'dummy.keys'
            extracted = tmp / 'extracted'
            logs = tmp / 'logs'
            base_nsp.write_bytes(b'base')
            upd_nsp.write_bytes(b'upd')
            keys.write_text('', encoding='utf-8')
            extracted.mkdir()
            logs.mkdir()
            exefs_calls, merge_calls = [], []

            def fake_extract_exefs(game, _keys, out, _logs, *, update):
                exefs_calls.append((game.name, out.name, update))
                write_exefs(out / 'exefs', upd_files)
                (out / 'extraction-manifest.json').write_text(
                    json.dumps({'source': str(game.resolve())}), encoding='utf-8')
                return out / 'exefs'

            def fake_merge(_base, _update, _keys, _hactool, output, _logs):
                merge_calls.append(output.parent.name)
                write_romfs(output, romfs_bytes)

            with mock.patch.object(extract, 'extract_exefs', side_effect=fake_extract_exefs), \
                    mock.patch.object(extract, 'merge_update_romfs', side_effect=fake_merge), \
                    redirect_stdout(StringIO()):
                extract.extract_update(base_nsp, upd_nsp, keys, tmp / 'hactool', extracted, logs, versions)
                marker = extracted / 'upd' / 'keep.marker'
                marker.write_text('kept', encoding='utf-8')
                extract.extract_update(base_nsp, upd_nsp, keys, tmp / 'hactool', extracted, logs, versions)
            self.assertEqual(exefs_calls, [('update.nsp', 'update-staging', True)])
            self.assertEqual(merge_calls, ['upd'])
            self.assertTrue(marker.is_file())

    def test_extract_update_preserves_valid_upd_when_replacement_fails_identification(self):
        _, upd_files, romfs_bytes, versions = fake_manifests()
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            base_nsp = tmp / 'base.nsp'
            good_nsp = tmp / 'good.nsp'
            bad_nsp = tmp / 'bad.nsp'
            keys = tmp / 'dummy.keys'
            extracted = tmp / 'extracted'
            logs = tmp / 'logs'
            base_nsp.write_bytes(b'base')
            good_nsp.write_bytes(b'good')
            bad_nsp.write_bytes(b'bad')
            keys.write_text('', encoding='utf-8')
            upd_dir = extracted / 'upd'
            write_exefs(upd_dir / 'exefs', upd_files)
            write_romfs(upd_dir / 'romfs', romfs_bytes)
            (upd_dir / 'extraction-manifest.json').write_text(
                json.dumps({'source': str(good_nsp.resolve())}), encoding='utf-8')
            logs.mkdir()

            def fake_extract_bad(game, _keys, out, _logs, *, update):
                write_exefs(out / 'exefs', {'main': b'not-xcx-200'})
                (out / 'extraction-manifest.json').write_text(
                    json.dumps({'source': str(game.resolve())}), encoding='utf-8')
                return out / 'exefs'

            with mock.patch.object(extract, 'extract_exefs', side_effect=fake_extract_bad), \
                    redirect_stdout(StringIO()):
                with self.assertRaises(ValueError):
                    extract.extract_update(base_nsp, bad_nsp, keys, tmp / 'hactool', extracted, logs, versions)
            self.assertEqual(extract.exefs_problems(upd_dir / 'exefs', versions['2.0.0']), [])
            self.assertTrue(extract.romfs_verified(upd_dir / 'romfs', versions['2.0.0']))


if __name__ == '__main__':
    unittest.main()
