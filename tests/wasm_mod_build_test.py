"""The builder of WebAssembly mods (runtime/wasm_check.c, wasm_build.c, platform/tool_run.c, called through tools/wasm_mod/build_mod.py):
what it refuses, what it builds, its tools' limits, and that a built mod is stopped. The modules are made here, byte by byte. No game files.

    python tests/wasm_mod_build_test.py    (needs clang, or XCX_CLANG=<path>, with its clang++ beside it; it skips without one, unless
                                            XCX_REQUIRE_CLANG=1 makes that a failure. Builds wasm2c first, or takes XCX_WASM2C=<path>)
"""
import ctypes
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(ROOT / 'tools'), str(ROOT / 'tools' / 'wasm_mod')]
import build_mod as B   # noqa: E402
import build_wasm2c as W   # noqa: E402


def clang():
    found = shutil.which(os.environ.get('XCX_CLANG', '')) or os.environ.get('XCX_CLANG') or shutil.which('clang') or \
        ('C:/msys64/ucrt64/bin/clang.exe' if os.name == 'nt' else None)
    return found if found and Path(found).is_file() else None


CC = clang()
needs_clang = unittest.skipUnless(CC or os.environ.get('XCX_REQUIRE_CLANG'), 'no clang')
FILE, CODE, BODY, FUNCS = 1 << 20, 256 << 10, 32 << 10, 1000    # wasm_check.c's
TABLE = json.loads((ROOT / 'tools' / 'data' / 'mod_calls.json').read_text(encoding='utf-8'))
OK, OUT_OF_STEPS, BAD_POINTER, NO_STACK, NOT_LIVE, REFUSED, NO_MEMORY = 0, 100, 101, 102, 103, 104, 105   # runtime/wasm_mod.h's
LOG, HAS_, LIMIT, FLAG, VALUE, SETTING, SET_FLAG, GIVE, TOAST = range(1, 10)
U, ptr = ctypes.c_uint32, ctypes.POINTER


class Ask(ctypes.Structure):
    _fields_ = [('what', U), ('len', U), ('a', U), ('b', U), ('c', U), ('text', ctypes.c_void_p)]


ANSWER = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ptr(Ask), ptr(U))


class Api(ctypes.Structure):
    _fields_ = [('abi', U), ('size', U), ('handlers', ptr(ctypes.c_char_p)), ('host', ctypes.CFUNCTYPE(None, ANSWER, ctypes.c_void_p)),
                ('start', ctypes.CFUNCTYPE(ctypes.c_int, U)), ('call', ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_int, ptr(U), U)),
                ('steps_used', ctypes.CFUNCTYPE(U)), ('memory', ctypes.CFUNCTYPE(U)), ('end', ctypes.CFUNCTYPE(None))]


def leb(n):
    out = b''
    while True:
        n, c = n >> 7, n & 0x7f
        out += bytes([c | (0x80 if n else 0)])
        if not n:
            return out


def vec(items):
    return leb(len(items)) + b''.join(items)


def sec(i, body):
    return bytes([i]) + leb(len(body)) + body


def text(s):
    return leb(len(s)) + s.encode()


def func(code, local=b'\0'):
    body = local + code + b'\x0b'
    return leb(len(body)) + body


def form(nin, nout):
    return b'\x60' + leb(nin) + b'\x7f' * nin + leb(nout) + b'\x7f' * nout


NOTHING, LINE, HAS, SET, GET = range(5)                        # the forms of a handler, log, has and its like, action_flag and _give, event_get
TYPES = [form(0, 0), form(2, 0), form(2, 1), form(3, 1), form(1, 1)]
LOOP = b'\3\x40\x0c\0\x0b'                                     # loop br 0 end
WORK = b'\x23\0\x41\1\x6a\x24\0'                               # global += 1
COUNT = b'\x23\0'                                              # the global
MEMORY = text('memory') + b'\2\0'


def f32(v):
    return b'\x43' + struct.pack('<f', v)


def in_use():
    """Bytes this process has from the PC."""
    if os.name != 'nt':
        return int(Path('/proc/self/statm').read_text().split()[5]) * os.sysconf('SC_PAGESIZE')
    counters = (ctypes.c_size_t * 9)(72)   # PROCESS_MEMORY_COUNTERS: PagefileUsage is the eighth
    assert ctypes.WinDLL('kernel32').K32GetProcessMemoryInfo(ctypes.c_void_p(-1), counters, 72)
    return counters[7]


def memory_limit(more):
    """This process may take so many more bytes from the PC; None: as many as it likes."""
    if os.name != 'nt':
        import resource
        now = int(Path('/proc/self/statm').read_text().split()[0]) * resource.getpagesize()   # addresses, which is what is limited
        hard = resource.getrlimit(resource.RLIMIT_AS)[1]
        resource.setrlimit(resource.RLIMIT_AS, (hard if more is None else now + more, hard))
        return
    k, z = ctypes.WinDLL('kernel32', use_last_error=True), ctypes.c_size_t
    me = ctypes.c_void_p(-1)
    memory_limit.job = getattr(memory_limit, 'job', None) or ctypes.c_void_p(k.CreateJobObjectW(None, None))
    limits = (z * 18)()   # JOBOBJECT_EXTENDED_LIMIT_INFORMATION: LimitFlags in the third, ProcessMemoryLimit in the fifteenth
    if more is not None:
        limits[2], limits[14] = 0x100, in_use() + more
    assert k.SetInformationJobObject(memory_limit.job, 9, limits, 144), ctypes.get_last_error()
    if not getattr(memory_limit, 'inside', False):
        assert k.AssignProcessToJobObject(memory_limit.job, me), ctypes.get_last_error()
        memory_limit.inside = True


def out_of_memory(big, grows):
    """In a process of its own: the two libraries on a PC that has nothing left, then again when it has."""
    def api(path):
        lib = ctypes.CDLL(path)
        lib.wasm_mod_api.restype = ptr(Api)
        return lib.wasm_mod_api().contents
    big, grows = api(big), api(grows)
    said = [grows.start(1000)]
    memory_limit(256 << 10)
    said += [big.start(1000), big.start(1000), grows.call(0, None, 1000), grows.call(1, None, 1000)]
    memory_limit(None)
    said += [big.start(1000), big.memory(), grows.start(1000), grows.call(0, None, 1000), grows.memory()]
    print(json.dumps(said))


def small_thread(fn):
    """Runs fn on a thread with 128 KB of stack."""
    if os.name == 'nt':   # Python's own stack_size leaves the reserved size as it was
        k = ctypes.WinDLL('kernel32', use_last_error=True)
        k.CreateThread.restype, k.CreateThread.argtypes = ctypes.c_void_p, [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_void_p, U, ctypes.c_void_p]
        entry = ctypes.WINFUNCTYPE(U, ctypes.c_void_p)(lambda _: fn() or 0)
        h = ctypes.c_void_p(k.CreateThread(None, 128 << 10, ctypes.cast(entry, ctypes.c_void_p), None, 0x10000, None))   # ..._IS_A_RESERVATION
        assert h.value and not k.WaitForSingleObject(h, 60000)
        k.CloseHandle(h)
        return
    was = threading.stack_size(128 << 10)
    try:
        t = threading.Thread(target=fn)
        t.start()
    finally:
        threading.stack_size(was)
    t.join()


def give(value, f=0):
    """Hands a value to the game: function f is action_give."""
    return value + b'\x41\0\x41\0\x10' + leb(f) + b'\x1a'


def imp(name, t, who='host', kind=b'\0'):
    return text(who) + text(name) + kind + leb(t)


def module(init=b'', more_handlers=(), memory=b'\1\1\x10', imports=(), exports=(MEMORY,), more=(), start=None, after=b'', custom=b'', table=b'', before=b''):
    """A module: its functions are the imports, init (None: it has none), the other handlers as (name, code), and more."""
    n = len(imports)
    named = [('init', init)] * (init is not None) + list(more_handlers)
    exp = [text(name) + b'\0' + leb(n + i) for i, (name, _) in enumerate(named)] + [*exports]
    bodies = [func(code) for _, code in named] + [*more]
    return b''.join([b'\0asm\1\0\0\0', custom, sec(1, vec(TYPES)), sec(2, vec(list(imports))) if imports else b'',
                     sec(3, vec([b'\0'] * len(bodies))), table, sec(5, vec([memory])), sec(6, vec([b'\x7f\1\x41\0\x0b'])),
                     sec(7, vec(exp)), sec(8, leb(n + start)) if start is not None else b'', before, sec(10, vec(bodies)), after])


GIVES = [imp('action_give', SET)]


@needs_clang
class Check(unittest.TestCase):
    def refused(self, data, why):
        with self.assertRaises(B.Refused) as e:
            B.check(data, CC)
        self.assertRegex(str(e.exception), why)

    def test_good(self):
        forms = {'log': LINE, 'event_get': GET, 'action_flag': SET, 'action_give': SET}
        every = [imp(c['name'], forms.get(c['name'], HAS)) for c in TABLE['calls']]
        for data in (module(), module(imports=every, more_handlers=[(h, b'') for h in TABLE['handlers'][1:]])):
            self.assertEqual(B.check(data, CC), data)

    def test_custom_parts_are_dropped(self):
        self.assertEqual(B.check(module(custom=sec(0, text('name') + b'*/ #include "x"'), after=sec(0, text('x') + b'y' * 999)), CC), module())

    def test_refused(self):
        init = text('init') + b'\0'
        for data, why in (
                (b'', 'ends too early'), (b'MZ' + bytes(99), 'not a WebAssembly'), (module() + bytes(FILE), 'too large'),
                (module(imports=[imp('system', NOTHING)]), 'host.system'), (module(imports=[imp('has', HAS, 'env')]), 'env.has'),
                (module(imports=[imp('has', LINE)]), 'another form'), (module(imports=[imp('has', HAS)] * 2), 'twice'),
                (module(imports=[imp('has', 0, kind=b'\2')]), 'does not have'),
                (module(imports=[imp('h"; x', HAS)]), 'characters'), (module(exports=[text('main') + b'\0\0']), 'offers main'),
                (module(exports=[init + b'\0']), 'twice'), (module(init=None, more=[func(b'')]), 'no function the game calls'),
                (module(exports=()), 'no memory'), (module(memory=b'\0\x11'), 'memory pages'), (module(memory=b'\0\xff\xff\3'), 'memory pages'),
                (module(memory=b'\0\1'), 'largest size'), (module(memory=b'\1\1\x11'), 'largest size'), (module(memory=b'\3\1\1'), 'kind'),
                (module(memory=b'\5\1\1'), 'kind'), (module(memory=b'\1\2\1'), 'smallest'),
                (module(more=[func(b'')] * FUNCS), 'functions'), (module(more=[func(b'', b'\1\xff\xff\xff\xff\x0f\x7f')]), 'local'),
                (module(more=[func(b'', b'\3' + b'\xf4\3\x7f' * 3)]), 'local'), (module(more=[func(b'\1' * (BODY + 1))]), 'one function'),
                (module(more=[func(b'\1' * 30000)] * 10), 'too much code'),
                (module(after=sec(1, vec(TYPES))), 'wrong place'), (module(after=sec(13, b'')), 'unknown'),
                (module(after=b'\x0b\xff\xff\xff\xff\x7f'), 'too large'), (module(after=sec(11, b'\0')) + b'\0', 'too early')):
            with self.subTest(why=why):
                self.refused(data, why)

    def test_exports_that_are_not_there_or_of_another_form(self):
        data, init = module(imports=[imp('has', HAS)]), text('init') + b'\0'
        self.refused(data.replace(init + b'\1', init + b'\0'), 'no function init')      # the import
        self.refused(data.replace(init + b'\1', init + b'\x63'), 'no function init')
        self.refused(data.replace(sec(3, vec([b'\0'])), sec(3, vec([b'\2']))), 'no function init')

    def test_every_cut_and_every_byte(self):
        """Cut short anywhere, or with any byte changed: an answer or Refused, never another error."""
        data = module(imports=[imp('has', HAS)], more=[func(LOOP)], start=1)
        B.check(data, CC)
        for i in range(len(data)):
            for d in [data[:i]] + [data[:i] + bytes([v]) + data[i + 1:] for v in range(256)]:
                try:
                    B.check(d, CC)
                except B.Refused:
                    pass

    def test_c_the_step_limit_does_not_know(self):
        """wasm2c writes none of these: another version might, and then a loop must not run without a limit."""
        lib = B.builder(CC)
        lib.wasm_step_pass.restype = ctypes.c_void_p
        head, end = 'void w2c_mod_f(w2c_mod* instance) {\n  FUNC_PROLOGUE;\n', '  FUNC_EPILOGUE;\n}\n'

        def limited(c):
            n, why, c = ctypes.c_size_t(), ctypes.create_string_buffer(300), c.encode()
            made = lib.wasm_step_pass(c, ctypes.c_size_t(len(c)), ctypes.byref(n), why, ctypes.c_size_t(300))
            return ctypes.string_at(made, n.value).decode() if made else why.value.decode()
        turn = '  var_L1: \n  var_i0 = 1;\n  if (var_i0) {goto var_L1;}\n'
        for loops in (0, 1, 3):
            self.assertEqual(limited(head + ''.join(turn.replace('L1', f'L{i}') for i in range(loops)) + end).count('MOD_STEP('), 1 + loops)
        for c, why in ((turn + head + end, 'outside the functions'), (head + end + turn, 'outside the functions'), ('int x;\n', 'does not know'),
                       (head + turn.replace(': ', ' :') + end, 'a loop in a form'), (head, 'does not know'), (head + turn.replace('L1', 'L70000') + end, 'too many loops'),
                       (head + '  memory_fill(&instance->w2c_memory, a, b, c + 1);\n' + end, 'a bulk memory call')):
            with self.subTest(c=c):
                self.assertIn(why, limited(c))

    def test_the_authors_header_is_the_tables(self):
        import make_api
        self.assertEqual((B.R / 'wasm_calls.inc').read_text(encoding='utf-8'), make_api.calls(TABLE), 'run tools/wasm_mod/make_api.py')
        self.assertEqual((B.HERE / 'mod_api.h').read_text(encoding='utf-8'), make_api.header(TABLE), 'run tools/wasm_mod/make_api.py')
        shim = (B.HERE / 'shim.c').read_text(encoding='utf-8')
        for c in TABLE['calls']:
            self.assertIn(f"w2c_host_{c['name']}(", shim)
            self.assertTrue(c.get('say'), c['name'])


class ToolRun(ctypes.Structure):
    _fields_ = [('exe', ctypes.c_char_p), ('args', ptr(ctypes.c_char_p)), ('dir', ctypes.c_char_p), ('ms', U), ('memory', ctypes.c_uint64),
                ('stop', ctypes.CFUNCTYPE(ctypes.c_int))]


# A game that runs argv[1], a Python, in the folder argv[2], says the number of its process and stays right behind its start.
AS_IT_STARTS = r"""
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
static BOOL start(LPCWSTR exe, LPWSTR line, LPSECURITY_ATTRIBUTES a, LPSECURITY_ATTRIBUTES b, BOOL inherit, DWORD flags, LPVOID env, LPCWSTR dir,
                  LPSTARTUPINFOW si, LPPROCESS_INFORMATION p) {
    const BOOL ok = CreateProcessW(exe, line, a, b, inherit, flags, env, dir, si, p);
    printf("%lu\n", ok ? p->dwProcessId : 0), fflush(stdout), getchar();
    return ok;
}
#define CreateProcessW start
#include "platform/tool_run.c"
uint64_t plat_now_ns(void) { return GetTickCount64() * 1000000; }
int wmain(int n, wchar_t **v) {
    char out[100], exe[2048], dir[2048];
    WideCharToMultiByte(CP_UTF8, 0, v[1], -1, exe, sizeof exe, NULL, NULL), WideCharToMultiByte(CP_UTF8, 0, v[2], -1, dir, sizeof dir, NULL, NULL);
    const char *const args[] = {"-I", "-c", "import time; time.sleep(60)", NULL};
    return tool_run(&(ToolRun){exe, args, dir, 60000, 1ull << 30}, out, sizeof out);
}
"""


@needs_clang
class Limits(unittest.TestCase):
    """runtime/platform/tool_run.c"""

    def run_py(self, code, *more, ms=20000, memory=2 << 30, stop=None, cap=4096, folder=None, exe=sys.executable):
        """(exit code, what it printed) of this Python code."""
        with tempfile.TemporaryDirectory() as t:
            t = folder or t
            (Path(t) / 'code.py').write_text(code, encoding='utf-8')
            args = ['-I', 'code.py', *more]
            r = ToolRun(exe.encode(), (ctypes.c_char_p * (len(args) + 1))(*[a.encode() for a in args]), str(t).encode(), ms, memory,
                        ctypes.CFUNCTYPE(ctypes.c_int)(stop) if stop else ctypes.CFUNCTYPE(ctypes.c_int)())
            out = ctypes.create_string_buffer(cap)
            n = B.builder(CC).tool_run(ctypes.byref(r), out, ctypes.c_size_t(cap))
            return n, out.value.decode('utf-8', 'replace').replace('\r', '')

    def test_what_it_gets(self):
        code, said = self.run_py('import os, sys; print(sorted(os.environ), ascii(sys.argv[1:])); sys.stderr.write("both"); sys.exit(7)', 'a b', '--c=d', '\u0142 e')
        self.assertEqual(code, 7, said)
        self.assertIn("['a b', '--c=d', '\\u0142 e']", said)
        self.assertIn('both', said)
        for ours in ('XCX_CLANG', 'HOME', 'USERPROFILE', 'LD_PRELOAD'):
            self.assertNotIn(f"'{ours}'", said)

    def test_a_folder_with_letters(self):
        with tempfile.TemporaryDirectory(prefix='\u0142 \u96ea ') as t:
            code, said = self.run_py('import os; open("here", "w").close(); print("ok")', folder=t)
            self.assertEqual((code, said, sorted(os.listdir(t))), (0, 'ok\n', ['code.py', 'here']))

    def test_too_long_with_what_it_started(self):
        with tempfile.TemporaryDirectory() as t:
            t0 = time.time()
            child = 'import time, os\nwhile 1:\n open("beat", "w").write(str(time.time())); time.sleep(.05)'
            code, _ = self.run_py(f'import subprocess, sys; subprocess.run([sys.executable, "-c", {child!r}])', ms=2000, folder=t)
            self.assertEqual(code, -1)
            self.assertLess(time.time() - t0, 10)
            time.sleep(.3)
            was = (Path(t) / 'beat').read_text()
            time.sleep(.5)
            self.assertEqual((Path(t) / 'beat').read_text(), was)

    def test_stopped(self):
        t0 = time.time()
        self.assertEqual(self.run_py('import time; time.sleep(60)', stop=lambda: time.time() - t0 > .5)[0], -2)
        self.assertLess(time.time() - t0, 10)

    def test_too_much_memory(self):
        code, said = self.run_py('x = bytearray(1 << 30); x[::4096] = b"1" * len(x[::4096]); print("had", "it")', memory=512 << 20)
        self.assertGreater(code, 0)
        self.assertNotIn('had it', said)

    def test_a_tool_that_never_stops_printing(self):
        self.assertEqual(self.run_py('import sys\nwhile 1: sys.stdout.write("x" * 65536)', ms=1500)[0], -1)

    def test_our_open_files_stay_ours(self):
        """Also one that may be passed on. The tool looks at our number for it: is that a file of this size?"""
        with tempfile.TemporaryFile() as f:
            f.write(b'x' * 54321), f.flush()
            if os.name == 'nt':
                import msvcrt
                number = msvcrt.get_osfhandle(f.fileno())
                os.set_handle_inheritable(number, True)
            else:
                number = f.fileno()
                os.set_inheritable(number, True)
            look = 'import os\nn = %d\ntry:\n    if os.name == "nt": import msvcrt; n = msvcrt.open_osfhandle(n, 0)\n' \
                   '    print("size", os.fstat(n).st_size)\nexcept OSError: print("not there")' % number
            passed_on = subprocess.run([sys.executable, '-c', look], close_fds=False, capture_output=True, text=True).stdout
            self.assertEqual(passed_on.strip(), 'size 54321')   # a usual start does pass it on
            code, said = self.run_py(look)
        self.assertEqual(code, 0, said)
        self.assertNotIn('54321', said)

    def test_it_never_waits_for_us(self):
        self.assertEqual(self.run_py('import sys; sys.stdout.write("x" * 5000000); sys.exit(3)', cap=100), (3, 'x' * 99))

    def test_not_there(self):
        self.assertEqual(self.run_py('', exe=str(ROOT / 'no such program'))[0], -3)

    def test_the_game_ends_as_it_starts(self):
        """The game ends when Windows has made the tool's process and tool_run has done nothing with it yet: here it waits there to
        be killed. The tool must end too, as nobody else would ever end it."""
        if os.name != 'nt':
            return   # there its limit on processor time ends it, which it has from its start
        with tempfile.TemporaryDirectory() as made, tempfile.TemporaryDirectory(prefix='\u0142 ') as t:   # GNU ld writes to no such folder
            game = Path(made) / 'game.exe'
            (Path(made) / 'game.c').write_text(AS_IT_STARTS, encoding='utf-8')
            subprocess.run([CC, '-std=gnu17', '-w', '-municode', '-I', ROOT / 'runtime', Path(made) / 'game.c', '-o', game], check=True,
                           env=dict(os.environ, PATH=str(Path(CC).parent) + os.pathsep + os.environ.get('PATH', '')))
            k = ctypes.WinDLL('kernel32', use_last_error=True)
            k.OpenProcess.restype = ctypes.c_void_p
            with subprocess.Popen([game, sys.executable, t], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as p:
                try:
                    number = int(p.stdout.readline())
                    tool = ctypes.c_void_p(k.OpenProcess(0x100001, False, number))   # to wait for it and to end it
                    error = ctypes.get_last_error()
                    ran = k.WaitForSingleObject(tool, 0) == 258     # not over yet
                finally:
                    p.kill()
            self.assertTrue(tool, error)
            ended = k.WaitForSingleObject(tool, 10000) == 0
            if not ended:
                k.TerminateProcess(tool, 1), k.WaitForSingleObject(tool, 10000)
            k.CloseHandle(tool)
            self.assertTrue(ran, 'the tool was over before the game')
            self.assertTrue(ended, 'the tool is left for good')


@needs_clang
class Build(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        t = tempfile.TemporaryDirectory()
        cls.addClassCleanup(t.cleanup)
        cls.wasm2c = os.environ.get('XCX_WASM2C') or W.build(Path(CC).with_name('clang++' + W.EXE), Path(t.name) / ('wasm2c' + W.EXE))

    def setUp(self):
        t = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)   # Windows keeps a loaded library
        self.addCleanup(t.cleanup)
        self.dir = Path(t.name)

    def build(self, data):
        f = self.dir / 'm.wasm'
        f.write_bytes(data)
        return B.build(f, self.dir / 'out', CC, self.wasm2c, os.environ.get('XCX_SYSROOT'))

    def test_it_needs_windows_alone(self):
        """Not a DLL that is only in the compiler's folder. Loading it from here would not always tell."""
        if os.name != 'nt':
            return
        objdump = shutil.which('llvm-objdump', path=Path(CC).parent) or shutil.which('objdump', path=Path(CC).parent)
        dump = subprocess.run([objdump, '-p', self.build(module())], capture_output=True, text=True, check=True).stdout
        needs = [n.lower() for n in re.findall(r'DLL Name: (\S+)', dump)]
        self.assertIn('kernel32.dll', needs)
        self.assertEqual([n for n in needs if not n.startswith(('api-ms-win-crt-', 'kernel32.'))], [])

    def load(self, data, says=1, answer=0):
        """The library's api. What the mod asks for lands in self.asked and is answered with answer; says 0: refused."""
        lib = ctypes.CDLL(str(self.build(data)))
        lib.wasm_mod_api.restype = ptr(Api)
        api, self.asked = lib.wasm_mod_api().contents, []

        def host(mod, ask, out):
            k = ask.contents
            self.asked.append((mod, k.what, ctypes.string_at(k.text, k.len), k.a, k.b, k.c))
            out[0] = answer
            return says
        self.host = ANSWER(host)   # kept: the library has only its address
        self.assertEqual((api.abi, api.size), (1, ctypes.sizeof(Api)))
        api.host(self.host, 77)
        return api

    def given(self):
        """The values the mod handed over with give()."""
        got = [a[3] for a in self.asked if a[1] == GIVE]
        self.asked.clear()
        return got

    def test_runs_and_starts_fresh(self):
        api = self.load(module(WORK + give(COUNT), imports=GIVES))   # counts its own calls
        self.assertEqual((api.call(0, None, 10000), api.memory()), (NOT_LIVE, 0))
        for _ in range(2):
            self.assertEqual((api.start(1000000), api.memory()), (OK, 65536))
            self.assertEqual([api.call(0, None, 10000) for _ in range(3)], [OK] * 3)
            self.assertEqual(self.given(), [1, 2, 3])

    def test_its_handlers_by_name(self):
        api = self.load(module(None, [('on_zone_moved', give(b'\x41\7')), ('on_started', give(b'\x41\5'))], imports=GIVES))
        names = [api.handlers[i] for i in range(3)]
        self.assertEqual(names, [b'on_started', b'on_zone_moved', None])   # the table's order, not the module's
        self.assertEqual([api.start(1000), api.call(0, None, 1000), api.call(1, None, 1000), self.given()], [OK, OK, OK, [5, 7]])

    def test_an_events_fields(self):
        field = lambda n: give(b'\x41' + bytes([n]) + b'\x10\1')
        api = self.load(module(field(0) + field(6) + field(7) + field(0x7f), imports=GIVES + [imp('event_get', GET)]))
        api.start(1000)
        self.assertEqual([api.call(0, (U * 7)(*range(10, 17)), 10000), self.given()], [OK, [10, 16, 0, 0]])
        self.assertEqual([api.call(0, None, 10000), self.given()], [OK, [0] * 4])   # no event: nothing of the last one

    def test_what_it_asks_for(self):
        """Every call with a text reaches the game under its number, with the mod's own memory, and its answer reaches the mod."""
        hello = sec(11, b'\1\0\x41\0\x0b\7chain\xc3\xa9')
        for name, what, extra in (('has', HAS_, 0), ('limit', LIMIT, 0), ('flag', FLAG, 0), ('value', VALUE, 0), ('setting', SETTING, 0),
                                  ('action_toast', TOAST, 0), ('action_flag', SET_FLAG, 1), ('log', LOG, None)):
            with self.subTest(name=name):
                ask = b'\x41\0\x41\7' + b'\x41\x09' * bool(extra) + b'\x10\1'
                body = ask if extra is None else give(ask)
                api = self.load(module(body, imports=GIVES + [imp(name, LINE if extra is None else SET if extra else HAS)], after=hello), answer=42)
                self.assertEqual((api.start(1000), api.call(0, None, 1000)), (OK, OK))
                self.assertEqual(self.asked[0], (77, what, 'chain\u00e9'.encode(), 9 if extra else 0, 0, 0))
                self.assertEqual(self.given(), [] if extra is None else [42])
        api = self.load(module(b'\x41\1\x41\2\x41\3\x10\0\x1a', imports=GIVES))
        self.assertEqual((api.start(1000), api.call(0, None, 1000), self.asked), (OK, OK, [(77, GIVE, b'', 1, 2, 3)]))

    def test_rounding(self):
        # calls into the C library, which a Linux library has to name (-lm): ceil, floor, trunc and nearest of row * 0.0025
        x = b'\x41\2\x10\1\xb3' + f32(.0025) + b'\x94'
        api = self.load(module(b''.join(give(x + bytes([op]) + b'\xa8') for op in (0x8d, 0x8e, 0x8f, 0x90)), imports=GIVES + [imp('event_get', GET)]))
        api.start(1000)
        self.assertEqual((api.call(0, (U * 7)(0, 0, 600), 10000), self.given()), (OK, [2, 1, 1, 2]))

    def test_stopped(self):
        """However a mod goes wrong the call comes back, and it runs again only from a new start."""
        for name, want, body, more, says in (
                ('a loop', OUT_OF_STEPS, LOOP, {}, 1), ('itself for ever', None, b'\x10\1', {'imports': GIVES}, 1),
                ('outside its memory', None, b'\x41\x7f\x28\2\0\x1a', {}, 1), ('unreachable', None, b'\0', {}, 1),
                ('a division by 0', None, b'\x41\1\x41\0\x6d\x1a', {}, 1),
                ('a text outside its memory', BAD_POINTER, b'\x41\x7f\x41\2\x10\0\x1a', {'imports': [imp('has', HAS)]}, 1),
                ('a text over its end', BAD_POINTER, b'\x41\xff\xff\3\x41\2\x10\0\x1a', {'imports': [imp('has', HAS)]}, 1),
                ('a text too long for its steps', OUT_OF_STEPS, b'\x41\0\x41\x80\x80\2\x10\0\x1a', {'imports': [imp('has', HAS)]}, 1),
                ('the game says no', REFUSED, give(COUNT), {'imports': GIVES}, 0)):
            with self.subTest(name):
                api = self.load(module(body, [('on_started', b'')], **more), says=says)
                for _ in range(2):
                    self.assertEqual(api.start(1000000), OK)
                    self.assertEqual(api.call(1, None, 10000), OK)
                    code = api.call(0, None, 10000)
                    self.assertNotIn(code, (OK, NOT_LIVE))
                    if want:
                        self.assertEqual(code, want)
                    self.assertEqual((api.call(1, None, 10000), api.memory()), (NOT_LIVE, 0))
        self.assertEqual(self.load(module(more=[func(LOOP)], start=1)).start(1000000), OUT_OF_STEPS)

    def test_memory_grows_to_its_size_and_no_further(self):
        grow = give(b'\x41\1\x40\0')
        api = self.load(module(grow, memory=b'\1\1\3', imports=GIVES))
        api.start(1000)
        self.assertEqual([api.call(0, None, 1000) for _ in range(3)] + [api.memory()], [OK] * 3 + [3 * 65536])
        self.assertEqual(self.given(), [1, 2, 0xffffffff])

    def test_memory_that_moves_keeps_what_is_in_it(self):
        """Growing may give the memory another address: a function that was running, and its caller, go on in the new one."""
        put = lambda at, v: b'\x41' + leb(at) + b'\x41' + leb(v) + b'\x36\2\0'
        get = lambda at: give(b'\x41' + leb(at) + b'\x28\2\0')
        grow = b'\x41\1\x40\0\x1a'
        body = put(0, 5) + grow + put(4, 6) + b'\x10\2' + put(8, 7) + get(0) + get(4) + get(8) + get(12)
        api = self.load(module(body, [('on_started', put(12, 8) + grow * 12 + put(12, 9))], imports=GIVES))
        self.assertEqual((api.start(1000), api.call(0, None, 5000), self.given()), (OK, OK, [5, 6, 7, 9]))

    def test_its_memory_is_given_back(self):
        api = self.load(module(memory=b'\1\x10\x10'))
        api.end()   # before any start too
        before = in_use()
        for _ in range(100):
            self.assertEqual((api.start(1000), api.memory()), (OK, 16 * 65536))
            api.end()
            self.assertEqual((api.memory(), api.call(0, None, 1000)), (0, NOT_LIVE))
            api.end()
        self.assertLess(in_use() - before, 8 << 20)   # of 100 MB; the heap may keep a little for the next one
        self.assertEqual((api.start(1000), api.call(0, None, 1000)), (OK, OK))

    def test_a_pc_without_memory(self):
        # one asks for 16 pages at its start; the other starts with none, asks for 16 and writes to them whether or not it got them
        big = self.build(module(memory=b'\1\x10\x10'))
        grows = self.build(module(b'\x41\x10\x40\0\x1a\x41\0\x41\1\x36\2\0', [('on_started', b'')], memory=b'\1\0\x10'))
        r = subprocess.run([sys.executable, __file__, '--out-of-memory', big, grows], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stderr)
        said = json.loads(r.stdout)
        self.assertEqual(said[:3], [OK, NO_MEMORY, NO_MEMORY])
        self.assertNotIn(said[3], (OK, NOT_LIVE))   # stopped at its write
        self.assertEqual(said[4:], [NOT_LIVE, OK, 16 * 65536, OK, OK, 16 * 65536])

    def test_a_note_that_is_being_read(self):
        """Windows replaces no file another program has open: the builder waits for it."""
        lib = self.build(module())
        note = lib.with_name(f'{hashlib.sha256(module()).hexdigest()}{lib.suffix}.json')
        good = note.read_text()
        note.write_text('{}')
        f, built = open(note), threading.Event()

        def reader():
            while not built.is_set() and not list(note.parent.glob('work-*/mod.json')):   # the new note, about to replace this one
                time.sleep(0.005)
            built.wait(0.5)
            f.close()
        late = threading.Thread(target=reader)
        late.start()
        try:
            self.build(module())
        finally:
            built.set()
            late.join()
        self.assertEqual(note.read_text(), good)

    def test_a_thread_with_little_stack(self):
        """Less than the mod and the game's answers may need: not run, and still as it was."""
        api, got = self.load(module(WORK + give(COUNT), imports=GIVES)), []
        api.start(1000)
        small_thread(lambda: got.append(api.call(0, None, 1000)))
        self.assertEqual((got, self.given()), ([NO_STACK], []))
        self.assertEqual((api.call(0, None, 1000), self.given()), (OK, [1]))

    def test_two_mods_on_two_threads(self):
        mods = [self.load(module(WORK * n + b'\x23\0\x41' + leb(n) + b'\x70\x04\x40\0\x0b')) for n in (50, 51)]   # stops itself on a wrong count
        bad = []

        def run(api):
            if api.start(1000000) or any(api.call(0, None, 10000) for _ in range(3000)):
                bad.append(api)
        threads = [threading.Thread(target=run, args=(m,)) for m in mods]
        [t.start() for t in threads]
        [t.join() for t in threads]
        self.assertEqual(bad, [])

    def test_long_bodies_cost_their_length(self):
        for body in (WORK * 3000, b'\3\x40' + WORK * 3001 + b'\x23\0\x41\1\x71\x45\x0d\0\x0b'):   # straight on; in a loop
            api = self.load(module(body))
            self.assertEqual((api.start(1000000), api.call(0, None, 1000000)), (OK, OK))
            self.assertGreater(api.steps_used(), 150)
            self.assertEqual(api.call(0, None, 50), OUT_OF_STEPS)

    def test_the_note_names_the_library(self):
        # by the hash of the .wasm as its author made it
        for data in (module(), module(custom=sec(0, text('note'))), module(WORK)):
            lib = self.build(data)
            found = json.loads((lib.parent / f'{hashlib.sha256(data).hexdigest()}{lib.suffix}.json').read_text())
            self.assertEqual((found['library'], found['sha256']), (lib.name, hashlib.sha256(lib.read_bytes()).hexdigest()))
        self.assertEqual(len(list(lib.parent.iterdir())), 6)   # three of each, and nothing left of the work
        ctypes.CDLL(str(lib))
        self.assertEqual(self.build(module(WORK)), lib)       # again, while it is loaded

    def test_function_pointers_and_bulk_calls(self):
        """The table's number in five bytes is how clang writes a call through a pointer since version 20."""
        n = lambda *v: b''.join(b'\x41' + leb(x) for x in v)
        through = lambda i: n(i) + b'\x11\0\x80\x80\x80\x80\0'
        body = (n(0, 0, 1) + b'\xfc\x0c\0\0' + n(1, 0, 1) + b'\xfc\x0e\0\0' + through(0) + through(1) + give(COUNT) +   # a table's init and copy
                n(0, 7, 5) + b'\xfc\x0b\0' + n(8, 0, 3) + b'\xfc\x08\0\0' + n(16, 8, 4) + b'\xfc\x0a\0\0' +          # a memory's fill, init and copy
                give(n(1) + b'\x28\2\0') + give(n(16) + b'\x28\2\0'))
        big = n(0, 7, 60) + b'\x41\x80\x08\x6c\xfc\x0b\0'   # fill 61440 bytes
        api = self.load(module(body, [('on_started', big), ('on_save_loaded', through(3))], imports=GIVES, more=[func(WORK)], table=sec(4, vec([b'\x70\1\4\4'])),
                               before=sec(9, vec([b'\1\0' + vec([leb(4)])])) + sec(12, b'\1'), after=sec(11, vec([b'\1' + text('abc')]))))
        self.assertEqual((api.start(1000), api.call(0, None, 1000), self.given()), (OK, OK, [2, 0x07070707, 0x00636261]))
        self.assertEqual((api.call(1, None, 2000), api.call(1, None, 500)), (OK, OUT_OF_STEPS))
        api.start(1000)
        self.assertNotIn(api.call(2, None, 1000), (OK, OUT_OF_STEPS))   # an entry with nothing in it

    def test_references_are_refused(self):
        table = sec(4, vec([b'\x70\0\1']))   # without a largest size
        for name, body in (('grow', b'\xd0\x70\x41\1\xfc\x0f\0\x1a'), ('get', b'\x41\0\x25\0\x1a'), ('set', b'\x41\0\xd0\x70\x26\0'),
                           ('fill', b'\x41\0\xd0\x70\x41\1\xfc\x11\0'), ('null', b'\xd0\x6f\xd1\x1a')):
            with self.subTest(name), self.assertRaisesRegex(B.Refused, 'references'):
                self.build(module(body, table=table))

    def test_a_function_that_needs_much_stack_is_refused(self):
        # one function calls another that returns 32 numbers 200 times before any of them is used, so all of them wait on the stack
        many, times = b'\x7e' * 32, 200
        out = b''.join(b'\x41\0\x29\3' + leb(8 * i) for i in range(32))
        into = b''.join(b'\x41\0\x20' + leb(i) + b'\x37\3' + leb(8 * i) for i in range(32))
        data = b'\0asm\1\0\0\0' + sec(1, vec([form(0, 0), b'\x60\0' + leb(32) + many, b'\x60' + leb(32) + many + b'\0'])) + \
            sec(3, vec([b'\0', b'\1', b'\2'])) + sec(5, vec([b'\1\1\1'])) + sec(7, vec([text('init') + b'\0\0', MEMORY])) + \
            sec(10, vec([func(b'\x10\1' * times + b'\x10\2' * times), func(out), func(into)]))
        with self.assertRaisesRegex(B.Refused, 'stack frame size'):
            self.build(data)

    def test_refused_leaves_nothing(self):
        for data in (module(b'\x1a'), module(b'\xff'), module(b'\2\x40' * 15000 + b'\x0b' * 15000), module(b'\x20\x09\x1a'),
                     module(after=sec(11, b'\1\0\x41\0\x0b\x7f'))):
            with self.subTest(size=len(data)), self.assertRaises(B.Refused):
                self.build(data)
            self.assertEqual(list((self.dir / 'out').glob('*')), [])

    def test_another_wasm2c_is_refused(self):
        self.wasm2c = sys.executable
        with self.assertRaisesRegex(B.Refused, 'wasm2c here is not version'):
            self.build(module())


if __name__ == '__main__':
    if sys.argv[1:2] == ['--out-of-memory']:
        out_of_memory(*sys.argv[2:])
    else:
        unittest.main()
