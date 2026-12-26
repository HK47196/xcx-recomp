"""The settings "Copy system info" lists: tests/cfg_shown_check.c against runtime/cfg.c shows COOP_SECRET, COOP_ADDRESS
and COOP_START as "(set)", from xcx.ini and from the environment, with none of their values in the text; and
runtime/sysinfo.c takes its settings from cfg_each_shown. No game files.

    python tests/cfg_shown_test.py     (needs clang: MSYS2 UCRT64, or XCX_CLANG=<path to clang>; it skips without one,
                                        unless XCX_REQUIRE_CLANG=1, as on CI, makes that a failure)
"""
import os
import re
import shutil
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import cfg_rows  # noqa: E402


def clang():
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


class SystemInfoSettings(unittest.TestCase):
    def test_sysinfo_lists_the_shown_settings(self):
        text = (ROOT / 'runtime' / 'sysinfo.c').read_text(encoding='utf-8')
        self.assertIn('cfg_each_shown(put_setting', text)
        self.assertIsNone(re.search(r'\bcfg_each_active\s*\(', text), 'sysinfo.c lists the settings unmasked')

    def test_bug_report_packs_the_shown_ini(self):
        text = (ROOT / 'runtime' / 'bug_report.c').read_text(encoding='utf-8')
        self.assertEqual(re.findall(r'\w+\(&z, "xcx\.ini", path[^)]*\)', text), ['zip_file_as(&z, "xcx.ini", path, ZIP_INI)'])
        self.assertIn('cfg_ini_shown(', text)

    def test_private_values_are_set(self):
        cc = clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')
        work = ROOT / 'build' / 'test' / 'cfg_shown'
        gen = work / 'gen'
        cfg_rows.write_list(gen)
        exe = work / ('cfg_shown_check.exe' if os.name == 'nt' else 'cfg_shown_check')
        env = {k: v for k, v in os.environ.items() if not k.upper().startswith('XCX_')}
        if os.name == 'nt':
            env['PATH'] = str(Path(cc).parent) + os.pathsep + env.get('PATH', '')
        cfg_c = (ROOT / 'runtime' / 'cfg.c').as_posix()
        # -Wno-bitwise-instead-of-logical: Ubuntu's clang warns on runtime/simd_fp.h (macro FOK, through host.h)
        subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-bitwise-instead-of-logical',
                        '-Wno-unknown-warning-option', '-I', str(ROOT / 'runtime'), '-I', str(gen),
                        f'-DCFG_C="{cfg_c}"', str(ROOT / 'tests' / 'cfg_shown_check.c'), '-o', str(exe)],
                       check=True, env=env)
        env.update(XCX_COOP_SECRET='ENVSECRET', XCX_COOP_ADDRESS='192.0.2.44', XCX_COOP_START='ENVSTART',
                   XCX_COOP_NETWORK='1')
        r = subprocess.run([str(exe)], capture_output=True, text=True, env=env)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('cfg_shown_check: ok', r.stdout)


if __name__ == '__main__':
    unittest.main()
