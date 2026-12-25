"""Incremental build of xcx.exe from this checkout in one command: lift, then compile and link.

    python tools/dev_build.py                                    # a dev checkout (docs/building.md), into build/upd
    python tools/dev_build.py --game <game folder>              # against a game folder the installer made
    <XCX-Setup>/python/python.exe tools/dev_build.py --setup <XCX-Setup> --game <game folder> [--install]

Two kinds of input:

  checkout   (default) the ExeFS and RomFS of build/extracted/upd (tools/extract_xcx.py), the lift into generated/upd
             and the build into build/upd: docs/building.md step 5 for 2.0.0, gen.py and build_game.py, in one command.
  --game     a game folder the installer made (exefs/, romfs/, mods/, profile/), lifted and compiled as the installer's
             Lift and Compile steps do (installer/steps.py): the built-in cheats and the mods' cheat files become patch
             sets (tools/cheats.py; when that fails, the build goes on without them and says so), with the mod menu
             hook, and the exe's default paths point into that folder. Unlike the installer it compiles runtime/ from
             this checkout instead of linking the release's libxcxrt.a, and --cpu is not detected. The work folder is
             build/dev/<folder name>-<hash of the folder and this checkout>/ (gen/, build/, logs/).

The toolchain is build_game.py's default (MSYS2 UCRT64 on Windows, clang, lld and ninja from PATH on Linux) or, with
--setup, the one an unpacked XCX-Setup release folder ships (llvm, the link dependencies, Ninja, the DLLs). With --setup
no MSYS2, .venv or uv is needed: run this script with the release's own Python. The execution profile is this
checkout's tools/data/pgo (it profiles the code being built), on Windows with --setup only, as installer/layout.py
Layout.pgo decides for the installer: the profile's format belongs to the release's LLVM. Without --setup there is none.

The generated C and the build folder stay between runs, so a second run only does what changed:
  - the lift is skipped when a hash of its inputs (recomp/, tools/check_content.py, the ExeFS, the gen.py options and,
    with --game, tools/cheats.py and the cheat lists) and a hash of its output's manifests both match what the last
    lift recorded; otherwise gen.py runs with --emit-cache where it has the option, which emits only the chunks whose
    inputs changed (--force-lift: every chunk)
  - build_game.py's Ninja recompiles only the changed C, generated or runtime
One run at a time per work folder: a lock file in it makes a second run wait.

--install (with --game; on Windows with --setup, whose DLLs the exe is linked for) copies xcx.exe first, then
romfs-index.bin, the cheat status and the DLLs into the game folder. While that folder's game runs it stops before
copying anything. The installer's own record (xcx-install.json) is left alone: its exe hash no longer matches, so the
next run of the setup compiles the release's code again. The exe it replaces is kept as xcx.exe.release (xcx.release on
Linux) unless it is a dev build itself, so renaming it back restores the release's exe; the next setup run restores the
rest. Each build writes xcx-build.json beside the exe (and --install
into the game folder): the commit, branch, changed and new source files, build time and the exe's SHA-256.

There is no FidelityFX step: the libraries upscaler = fsr4 and fsr3 load (installer/steps.py Ffx, Fsr3) are only in a
game folder the setup made, where --install leaves them; for an exe elsewhere set XCX_FFX_LIB to one (docs/building.md).

Stdlib only. The tools run with the checkout's tools/ and recomp/ first on sys.path, so a release's Python, whose
._pth names the release's own copies, runs this checkout's code.
"""
import argparse
import filecmp
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from installer.layout import release_layout  # noqa: E402

WIN = os.name == 'nt'
EXE = 'xcx' + ('.exe' if WIN else '')
VERSION = 'upd'   # XCX DE 2.0.0, the version the installer builds (installer/layout.py SUPPORTED, version_tag)
PATCHES = ROOT / 'recomp' / f'patches-{VERSION}.txt'
EXPECTED = ROOT / 'tools' / 'data' / 'expected-xcx-2.0.0.json'
# installer/steps.py CHEAT_PLACES: where tools/cheats.py finds a mod's cheat files (tests/dev_build_test.py compares)
CHEAT_PLACES = ('cheats', 'atmosphere/contents/0100453019AA8000/cheats', 'contents/0100453019AA8000/cheats',
                '0100453019AA8000/cheats')
STATUS = Path('build-cache') / 'cheats.status'   # beside xcx.exe, which runtime/cheats.c reads (steps.py cheats_status)
LIFT_KEY = '.dev-build-key'
LOCK = '.dev-build.lock'
STAMP = 'xcx-build.json'
RELEASE = EXE + '.release'   # the exe --install replaced, when it was not a dev build: going back is a rename
EXIT_MEMORY = 3   # recomp/gen.py EXIT_MEMORY

# Runs a script of this checkout with its tools/ and recomp/ first on sys.path: a release's embeddable Python ignores
# the script's folder and puts the release's own tools/ and recomp/ there instead.
RUN = ('import runpy, sys; s = sys.argv[1]; sys.path[:0] = sys.argv[2:4]; sys.argv = [s] + sys.argv[4:]; '
       'runpy.run_path(s, run_name="__main__")')


def run(python, script, args, log):
    """Runs a script of this checkout, its output to log and the gist to the console: Ninja's progress on one line,
    the cheat list and compiler warnings only in the log. Returns (exit code, seconds)."""
    cmd = [str(python), '-c', RUN, str(ROOT / script), str(ROOT / 'tools'), str(ROOT / 'recomp'), *map(str, args)]
    env = dict(os.environ, PYTHONUNBUFFERED='1', PYTHONIOENCODING='utf-8')
    t0 = time.time()
    with subprocess.Popen(cmd, cwd=ROOT, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                          encoding='utf-8', errors='replace', bufsize=1) as p, open(log, 'w', encoding='utf-8') as out:
        progress = False
        for line in p.stdout:
            out.write(line)
            s = line.rstrip()
            if s.startswith('[') and '/' in s[:16]:
                progress = True
                print('\r  ' + s[:100].ljust(100), end='', flush=True)
            elif s and not s.startswith('cheats: ') and not s.endswith(' generated.') and (
                    s.startswith('build_game:') or 'warning:' not in s):
                if progress:
                    print()
                    progress = False
                print('  ' + s[:160], flush=True)
        if progress:
            print()
    return p.returncode, time.time() - t0


def run_or_exit(python, script, args, log):
    code, seconds = run(python, script, args, log)
    if code == EXIT_MEMORY and script.endswith('gen.py'):
        sys.exit(f'gen.py ran out of memory even with one worker; log: {log}')
    if code:
        sys.exit(f'{Path(script).name} failed (exit {code}); log: {log}')
    return seconds


def digest(*parts):
    """SHA-256 over strings and the contents of files and directory trees: file names relative to the tree, so the
    same ExeFS in another folder hashes the same; __pycache__ skipped."""
    h = hashlib.sha256()
    for i, p in enumerate(parts):
        if isinstance(p, Path):
            files = sorted(f for f in p.rglob('*') if f.is_file() and '__pycache__' not in f.parts) if p.is_dir() \
                else [p] if p.is_file() else []
            h.update(f'{i}\0{p.is_dir()}\0{len(files)}\0'.encode())
            for f in files:
                h.update((f.relative_to(p) if p.is_dir() else Path(f.name)).as_posix().encode() + b'\0')
                h.update(hashlib.sha256(f.read_bytes()).digest())
        else:
            h.update(f'{i}\0{p}\0'.encode())
    return h.hexdigest()


def output_key(gen):
    """A hash of what the last lift left in gen: layout.json and each module's manifest.json. A lift by hand into
    the same folder (docs/building.md step 5) changes it, so the next run lifts again."""
    return digest(gen / 'layout.json', *sorted(gen.glob('*/manifest.json')))


def cheat_files(mods):
    if not mods.is_dir():
        return []
    return sorted(f for mod in mods.iterdir() if mod.is_dir() for where in CHEAT_PLACES
                  for f in ((mod / where).glob('*.txt') if (mod / where).is_dir() else ()))


def has_emit_cache(python, gen_py=ROOT / 'recomp' / 'gen.py'):
    """True when gen.py takes --emit-cache: asked through its --help, so how the option is written in the source does
    not matter."""
    cmd = [str(python), '-c', RUN, str(gen_py), str(ROOT / 'tools'), str(ROOT / 'recomp'), '--help']
    env = dict(os.environ, PYTHONIOENCODING='utf-8')
    out = subprocess.run(cmd, cwd=ROOT, env=env, capture_output=True, text=True, encoding='utf-8', errors='replace')
    return out.returncode == 0 and '--emit-cache' in out.stdout


def lifter_versions(python):
    """The Python and numpy versions of the Python that runs gen.py, which its output depends on (recomp/gen.py
    keys its --emit-cache on the same two). Read from numpy's metadata, without importing it."""
    code = ('import sys, importlib.metadata as m\n'
            'try:\n    v = m.version("numpy")\nexcept Exception:\n    v = "none"\n'
            'print(sys.version); print(v)')
    out = subprocess.run([str(python), '-c', code], capture_output=True, text=True, encoding='utf-8', errors='replace')
    return out.stdout.strip() if out.returncode == 0 else f'unknown {out.returncode}'


def git(*args):
    return subprocess.run(['git', '-C', str(ROOT), *args], capture_output=True, text=True).stdout.rstrip()


def build_stamp(exe):
    """What the exe was built from. Changed tracked files anywhere, and new files where the build reads sources."""
    changed = git('status', '--porcelain', '--untracked-files=no').splitlines()
    new = git('status', '--porcelain', '--untracked-files=all', '--', 'runtime', 'recomp', 'tools').splitlines()
    dirty = changed + [n for n in new if n.startswith('??')]
    return {'commit': git('rev-parse', 'HEAD'), 'short': git('rev-parse', '--short', 'HEAD'),
            'branch': git('rev-parse', '--abbrev-ref', 'HEAD'), 'dirty': bool(dirty), 'dirty_files': dirty[:20],
            'built': time.strftime('%Y-%m-%dT%H:%M:%S'), 'exe_sha256': hashlib.sha256(exe.read_bytes()).hexdigest()}


class Lock:
    """An exclusive lock on <folder>/.dev-build.lock, held while lifting and compiling: a second run waits."""

    def __init__(self, folder):
        folder.mkdir(parents=True, exist_ok=True)
        self.f = open(folder / LOCK, 'a+b')

    def __enter__(self):
        said = False
        while True:
            try:
                if WIN:
                    import msvcrt
                    self.f.seek(0)
                    msvcrt.locking(self.f.fileno(), msvcrt.LK_NBLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(self.f, fcntl.LOCK_EX | fcntl.LOCK_NB)
                return self
            except OSError:
                if not said:
                    print(f'dev_build: another build is using {Path(self.f.name).parent}; waiting', flush=True)
                    said = True
                time.sleep(1)

    def __exit__(self, *exc):
        if WIN:
            import msvcrt
            self.f.seek(0)
            msvcrt.locking(self.f.fileno(), msvcrt.LK_UNLCK, 1)
        self.f.close()


def lift(python, src, gen, logs, force, game=None, avatar_hair=False):
    """gen.py (and with a game folder, cheats.py first) into gen, unless the inputs and gen are what the last lift
    recorded. avatar_hair adds gen.py --avatar-hair-hook, which the installer never passes. Returns the seconds it
    took, or None when skipped."""
    exefs = src / 'exefs' if game else src
    mods = game / 'mods' if game else None
    builtin = ROOT / 'tools' / 'data' / 'cheats'
    cheats = cheat_files(mods) if mods else []
    gen_opts = ['--mod-menu-hook'] if game else []   # installer/steps.py Lift: 2.0.0, the one version it builds
    if avatar_hair:   # the character creator's hooks (docs/character-creator.md), for testing only
        gen_opts.append('--avatar-hair-hook')
    # tools/cheats.py names each patch set after its mod folder, so the cheat files' paths count too
    key = digest('lift-2', lifter_versions(python), *gen_opts, ROOT / 'recomp', ROOT / 'tools' / 'check_content.py', exefs,
                 *([ROOT / 'tools' / 'cheats.py', builtin] if game else []),
                 *cheats, *(f.relative_to(mods).as_posix() for f in cheats))
    stamp = gen / LIFT_KEY
    if not force and (gen / 'layout.json').is_file() and stamp.is_file() and \
            stamp.read_text().split() == [key, output_key(gen)]:
        return None
    stamp.unlink(missing_ok=True)
    status = gen / STATUS
    status.unlink(missing_ok=True)   # no status: runtime/cheats.c treats every code cheat as not built
    cache = ['--emit-cache'] if not force and has_emit_cache(python) else []
    t, patches = 0.0, PATCHES
    if game:   # as installer/steps.py Lift: a failure costs the cheats, not the build
        status.parent.mkdir(parents=True, exist_ok=True)
        out = gen.parent / 'patches-cheats.txt'
        code, s = run(python, 'tools/cheats.py', ['--exefs', exefs, '--mods', mods, '--builtin', builtin, '--patches',
                                                  PATCHES, '--out', out, '--status', status], logs / 'cheats.log')
        t += s
        if code:
            status.unlink(missing_ok=True)
            print(f'dev_build: warning: the cheats could not be built in (log: {logs / "cheats.log"}); building '
                  'without them', flush=True)
        else:
            patches = out
    args = ['--exefs', exefs, '--out', gen, *gen_opts, *cache]
    code, s = run(python, 'recomp/gen.py', args + ['--patches', patches], logs / 'gen.log')
    t += s
    if code and code != EXIT_MEMORY and patches != PATCHES:
        status.unlink(missing_ok=True)
        print(f'dev_build: warning: the lift failed with the cheats (log: {logs / "gen.log"}); lifting without them',
              flush=True)
        t += run_or_exit(python, 'recomp/gen.py', args + ['--patches', PATCHES], logs / 'gen-plain.log')
    elif code:
        sys.exit(f'gen.py ran out of memory even with one worker; log: {logs / "gen.log"}' if code == EXIT_MEMORY
                 else f'gen.py failed (exit {code}); log: {logs / "gen.log"}')
    stamp.write_text(f'{key}\n{output_key(gen)}\n')
    return t


def copy_if_different(src, dst):
    if not dst.is_file() or not filecmp.cmp(src, dst, shallow=False):
        shutil.copy2(src, dst)


def replace(src, dst):
    """Copy through a temporary name, so an interrupted copy never leaves half a file under dst's name."""
    tmp = dst.with_name(dst.name + '.dev-build-tmp')
    try:
        shutil.copy2(src, tmp)
        os.replace(tmp, dst)
    except OSError:
        tmp.unlink(missing_ok=True)
        raise


def running_from(folder):
    """True when a process runs the xcx executable of folder (Linux). On Windows a running exe cannot be replaced,
    and install() stops at that copy."""
    exe = (folder / EXE).resolve()
    for p in Path('/proc').glob('[0-9]*'):
        try:
            if Path(os.readlink(p / 'exe')).resolve() == exe:
                return True
        except OSError:
            pass
    return False


def stamped_sha(folder):
    try:
        return json.loads((folder / STAMP).read_text(encoding='utf-8')).get('exe_sha256')
    except (OSError, ValueError, AttributeError):
        return None


def dev_built(build, game):
    """True when the game folder's exe is a dev build: the one an earlier --install recorded in the folder's
    xcx-build.json, or this build's own exe (a rerun after an install that stopped part way)."""
    sha = hashlib.sha256((game / EXE).read_bytes()).hexdigest()
    return sha in (stamped_sha(game), stamped_sha(build))


def install(build, game, dlls):
    left = 'the build is done; only the copy into the game folder is left'
    if not WIN and running_from(game):
        sys.exit(f'{game / EXE} is running: close the game, then run again ({left})')
    try:
        # the exe the setup (or anything but an earlier --install) put there is kept as xcx.exe.release; an earlier
        # dev build is not, so the release survives any number of installs
        if (game / EXE).is_file() and not dev_built(build, game):
            replace(game / EXE, game / RELEASE)
        # the exe first: on Windows a running one cannot be replaced, and nothing else has changed yet. Its stamp
        # right after, so the folder's xcx-build.json describes the exe there even when a later copy fails.
        replace(build / EXE, game / EXE)
        if (build / STAMP).is_file():
            replace(build / STAMP, game / STAMP)
    except PermissionError as ex:
        if (game / EXE).is_file() and os.access(game, os.W_OK):
            sys.exit(f'{game / EXE} is in use: close the game, then run again ({left})')
        sys.exit(f'{game / EXE}: cannot write ({ex}); {left}')
    except OSError as ex:
        sys.exit(f'{game / EXE}: {ex}; {left}')
    steps = [(build / 'romfs-index.bin', game / 'romfs-index.bin'), (build / STATUS, game / STATUS),
             *((dll, game / dll.name) for dll in dlls)]
    for src, dst in steps:
        try:
            dst.parent.mkdir(parents=True, exist_ok=True)
            if src.is_file():
                replace(src, dst)
            else:
                dst.unlink(missing_ok=True)   # no cheat status: none of this build's cheats is built in
        except OSError as ex:
            sys.exit(f'{dst}: {ex}. The new {EXE} is installed but this file and the ones after it are not: close '
                     'whatever holds it and run again')


def main():
    for stream in (sys.stdout, sys.stderr):   # game and mod folder names in the output, on any console code page
        stream.reconfigure(errors='replace')
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--game', type=Path, help='a game folder the installer made, to build against')
    ap.add_argument('--setup', type=Path, help='an unpacked XCX-Setup release folder whose toolchain to build with')
    ap.add_argument('--install', action='store_true', help='with --game: copy the build into the game folder')
    ap.add_argument('--force-lift', action='store_true', help='lift every chunk, even when the inputs look unchanged')
    ap.add_argument('--no-pgo', action='store_true', help='with --setup: build without the execution profile')
    ap.add_argument('--cpu', choices=('x86-64-v3', 'x86-64-v2'), default='x86-64-v3',
                    help='x86-64 level (default x86-64-v3; x86-64-v2 for CPUs without AVX2)')
    ap.add_argument('--work', type=Path, help='with --game: the work folder (default build/dev/<folder name>-<hash>)')
    ap.add_argument('--avatar-hair-hook', action='store_true',
                    help="lift with gen.py --avatar-hair-hook: the character creator's hooks (docs/character-creator.md), "
                         'which release builds leave out')
    args = ap.parse_args()
    if (args.install or args.work) and not args.game:
        ap.error('--install and --work need --game')
    if args.no_pgo and not args.setup:
        ap.error('--no-pgo needs --setup: without it there is no execution profile')
    if args.install and WIN and not args.setup:
        ap.error("--install needs --setup on Windows: the game folder has the release's DLLs, so the exe is built "
                 'with its toolchain')

    layout = None
    if args.setup:
        layout = release_layout(args.setup.resolve())
        missing = [p for p in (layout.python, layout.clang, layout.ninja, layout.deps / 'lib', *layout.dlls)
                   if not p.exists()]
        if missing:
            sys.exit(f'{args.setup}: not an unpacked XCX-Setup release folder ({missing[0]} missing)')
    python = layout.python if layout else Path(sys.executable)

    if args.game:
        game = args.game.resolve()
        if not (game / 'exefs' / 'main').is_file():
            sys.exit(f'{game}: no exefs/main (not a game folder the installer made)')
        name = f'{game}\0{ROOT}'
        work = (args.work or ROOT / 'build' / 'dev' /
                f'{game.name}-{hashlib.sha256((name.lower() if WIN else name).encode()).hexdigest()[:8]}').resolve()
        src, gen, build = game, work / 'gen', work / 'build'
        paths = ['--exefs', game / 'exefs', '--romfs', game / 'romfs', '--profile', game / 'profile']
    else:
        game = None
        src = ROOT / 'build' / 'extracted' / VERSION / 'exefs'
        if not (src / 'main').is_file():
            sys.exit(f'{src}: no ExeFS; extract the game first (tools/extract_xcx.py) or pass --game')
        work, gen, build = ROOT / 'build' / 'dev' / VERSION, ROOT / 'generated' / VERSION, ROOT / 'build' / VERSION
        paths = []
    logs = work / 'logs'
    logs.mkdir(parents=True, exist_ok=True)
    print(f'dev_build: {git("rev-parse", "--short", "HEAD")} ({git("rev-parse", "--abbrev-ref", "HEAD")}), '
          f'{"game " + str(game) if game else "checkout"}, toolchain {layout.root if layout else "default"}')
    times = {}

    with Lock(work):
        print('[1/3] lift')
        t = lift(python, src, gen, logs, args.force_lift, game, args.avatar_hair_hook)
        if t is None:
            print('  inputs and output unchanged, skipped')
        else:
            times['lift'] = t

        print('[2/3] compile')
        tc, pgo = [], []
        if layout:
            tc = ['--toolchain', layout.llvm, '--deps', layout.deps, '--ninja', layout.ninja,
                  *(['--sysroot', layout.sysroot] if layout.sysroot else [])]
            profile = ROOT / 'tools' / 'data' / 'pgo' / f'pgo-{VERSION}.profdata.xz'
            if WIN and profile.is_file() and not args.no_pgo:   # installer/layout.py Layout.pgo: Windows only
                pgo = ['--pgo', profile]
        times['compile'] = run_or_exit(python, 'tools/build_game.py', [
            '--version', VERSION, '--expected', EXPECTED, '--gen', gen, '--out', build, '--cpu', args.cpu,
            *tc, *pgo, *paths], logs / 'compile.log')
        exe = build / EXE
        dlls = layout.dlls if layout else ()
        for dll in dlls:   # build_game.py copies MSYS2's DLLs itself; a release's come from bin/ and llvm/bin/
            copy_if_different(dll, build / dll.name)
        (build / STATUS).parent.mkdir(parents=True, exist_ok=True)
        if (gen / STATUS).is_file():   # beside the exe, so the build runs from its own folder too
            copy_if_different(gen / STATUS, build / STATUS)
        else:
            (build / STATUS).unlink(missing_ok=True)
        (build / STAMP).write_text(json.dumps(build_stamp(exe), indent=1) + '\n', encoding='utf-8')

        if args.install:
            print('[3/3] install')
            t0 = time.time()
            install(build, game, dlls)
            times['install'] = time.time() - t0
            print(f'  {exe} -> {game}')
        else:
            print(f'[3/3] built {exe}' + (' (--install copies it into the game folder)' if game else ''))
    print('times: ' + ', '.join(f'{k} {v:.0f} s' for k, v in times.items()) + f', total {sum(times.values()):.0f} s')


if __name__ == '__main__':
    main()
