"""runtime/coop_addon.c through tests/coop_addon_check.c: the built-in co-op add-on. The host around it is the
test's own (settings, log, registration, the cards' waits and reports, the toast, online_ext_session); the session, the
transport and its loopback backend are the real ones, and the other members of a room are sessions the test opens. It
registers only when asked and when no other add-on did; the create and the join card answer their waits with the
room's passcode, a failure with its words; members join, leave and are lost; a wait that timed out is answered
nothing; coop_start makes a room with no card; the game's end tells the members, through plat_exit too. No game files.

    python tests/coop_addon_test.py       (needs clang: MSYS2 UCRT64, or XCX_CLANG=<path to clang>; it skips without
                                            one, unless XCX_REQUIRE_CLANG=1, as on CI, makes that a failure)
"""
import os
import shutil
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
sys.path.insert(0, str(ROOT / 'tests'))
import mbedtls_units  # noqa: E402
import tsan_util  # noqa: E402


def clang():
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


class CoopAddon(unittest.TestCase):
    def test_check(self):
        cc = clang()
        if not cc:
            if os.environ.get('XCX_REQUIRE_CLANG'):
                self.fail('no clang (XCX_CLANG)')
            self.skipTest('no clang')
        tsan = tsan_util.enabled()
        work = tsan_util.build_dir(ROOT / 'build' / 'test' / 'coop_addon', tsan=tsan)
        exe = work / ('coop_addon_check.exe' if os.name == 'nt' else 'coop_addon_check')
        env = tsan_util.run_env(tsan=tsan, cc=cc)
        if os.name == 'nt':
            env['PATH'] = str(Path(cc).parent) + os.pathsep + env.get('PATH', '')
            plat = 'win32.c'
            libs = ['-lpdh', '-lbcrypt', '-lpsapi', '-lshell32', '-lwinmm', '-lntdll', '-lws2_32']
        else:
            plat = 'linux.c'
            libs = ['-lpthread', '-ldl', '-lm']
        rt = ROOT / 'runtime'
        # the game is left out: the check stubs the one call the platform file makes into it
        # the check includes coop_addon.c and platform/udp.c itself
        sources = [ROOT / 'tests' / 'coop_addon_check.c', rt / 'coop_session.c', rt / 'coop_transport.c',
                   rt / 'coop_hub.c', rt / 'coop_wire.c', rt / 'coop_invite.c',
                   rt / 'platform' / plat, rt / 'platform' / 'common.c']
        sources.append(rt / 'coop_link.c')
        library = mbedtls_units.build(cc, work, env, extra_flags=tsan_util.compile_flags(tsan=tsan, opt=None))
        include = [f'-I{d}' for d in mbedtls_units.INCLUDES]
        opts = ('-O1',) if tsan else ('-O0', '-O2')
        for opt in opts:
            subprocess.run([cc, opt, *tsan_util.compile_flags(tsan=tsan, opt=None), '-std=gnu11', '-Wall',
                            '-Wno-unused-function', '-I', str(rt), *include, *map(str, sources), *library,
                            *tsan_util.link_flags(tsan=tsan), '-o', str(exe), *libs],
                           check=True, env=env, cwd=ROOT)
            r = subprocess.run(tsan_util.wrap_cmd([str(exe)], tsan=tsan), capture_output=True, text=True,
                               env=env, timeout=600)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            print(opt, r.stdout.splitlines()[-1])
            for code in (0, 71):    # the window closed, and a crash report's end
                r = subprocess.run(tsan_util.wrap_cmd([str(exe), 'exit', str(code)], tsan=tsan), capture_output=True,
                                   text=True, env=env, timeout=60)
                self.assertEqual((r.returncode, r.stdout.strip()), (code, 'exit hook: the member was told'), r.stderr)
        # the game's own hook leaves the room, and before the run marker goes
        main = (rt / 'main.c').read_text(encoding='utf-8')
        self.assertIn('plat_exit_hook(exit_hook);', main)
        self.assertRegex(main, r'static void exit_hook\(void\) \{\s*coop_addon_exit\(\);\s*run_marker_clear\(\);\s*\}')


if __name__ == '__main__':
    unittest.main()
