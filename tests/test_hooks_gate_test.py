"""The test hooks cost nothing while they are off: every call into hook code sits behind TEST_HOOKS_ON() (runtime/test_hooks.h).

A call to a hook function from anywhere in runtime/ must be
- on a line that tests TEST_HOOKS_ON(), or
- inside a block whose opening line (the nearest line above at a smaller indent) tests it, or
- inside a hook function itself (only ever reached through such a call).

Hook functions are the test hooks' API (test_hooks_*, test_plan_*, test_world_loaded) and each file's own hook code,
by name (HOOK_API, HOOK_LOCAL). A hook that runs on a hot path without the test (a call per draw, per frame or per input poll)
fails here before it can cost a frame. No game files, no compiler.

    python tests/test_hooks_gate_test.py
"""
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RUNTIME = ROOT / 'runtime'

# The test hooks' own file: everything in it is hook code.
SKIP = {'test_hooks.c', 'test_hooks.h'}
# Hook functions by name: the shared API and the hooks' functions other files call, then each file's own hook code
# (static functions, so the names count only in their file).
HOOK_API = re.compile(r'^(test_hooks_\w+|test_plan_\w+|test_world_loaded|input_fake_pad_\w+|input_script_done'
                      r'|opt_row_arrow|test_time_init|test_weather_init|test_world_probe_init|world_probe_\w+|test_draw_\w+'
                      r'|test_fight_lab_init|fight_lab_frame'
                      r'|vk_dump_poll|test_perf_init|rt_perf_step_\w+'
                      r'|test_traces_init|test_fnrec_hit|test_romfs_trace|rt_watch_arm'
                      r'|test_avatar_init|test_avatar_frame|avatar_beard_test_\w+'
                      r'|test_dev_grant_init|dev_grant_frame|test_save_meta_init|save_meta_committed|save_meta_flush'
                      r'|test_game_menu_init|game_menu_\w+|mod_archive_probe_init)$')
HOOK_LOCAL = {
    'input.c': re.compile(r'^fake_\w+$'),                                    # XCX_FAKE_PAD
    'menu.cpp': re.compile(r'^(plan_\w+|seen_\w+|ImGuiTestEngine\w*|perf_log_\w+|perf_step_draw)$'),   # the test plan,
                                                                     # ImGui's item hooks, the perf log
    'option_rows.cpp': re.compile(r'^geom_\w+$'),                             # XCX_MENU_GEOM, the plan's click
    'time_of_day.c': re.compile(r'^\w+$'),                                      # all of it: XCX_TIME_OF_DAY
    'weather.c': re.compile(r'^\w+$'),                                          # all of it: XCX_WEATHER
    'world_probe.c': re.compile(r'^\w+$'),                                      # all of it: the world probe
    'plan_challenge.c': re.compile(r'^\w+$'),                                   # all of it: the plan line challenges
    'test_avatar.c': re.compile(r'^\w+$'),                                      # all of it: the plan lines face and facialhair
    'avatar_beard.c': re.compile(r'^(test_note_ctl|avatar_beard_test_\w+)$'),        # the plan line facialhair
    'perf_step.c': re.compile(r'^\w+$'),                                        # all of it: the perf stepper
    'test_draw.c': re.compile(r'^\w+$'),                                        # all of it: what a draw is
    'nvn_api_cmd.c': re.compile(r'^draw_caller$'),                              # XCX_DRAW_CALLERS's stack walk
    'test_traces.c': re.compile(r'^\w+$'),                                      # all of it: the debug traces
    'mods_page.cpp': re.compile(r'^nav_trace$'),                                # XCX_NAV_TRACE
    'dev_grant.c': re.compile(r'^\w+$'),                                        # all of it: XCX_DEV_GRANT
    'fight_lab.c': re.compile(r'^\w+$'),                                        # all of it: the plan line lab
    'save_meta.c': re.compile(r'^\w+$'),                                        # all of it: XCX_SAVE_META
    'game_menu.c': re.compile(r'^\w+$'),                                        # all of it: the game's main menu
    'mod_archive_probe.c': re.compile(r'^\w+$'),                                # all of it: the plan line archive
}
# Calls outside the gate, each with why it costs nothing idle.
ALLOWED = {
    ('main.c', 'main', 'test_hooks_init'),   # sets the gate, once at start-up
    # an XCX_INPUT_SCRIPT line ending in "every <n> until world": only a script that has one, read only then
    ('input.c', 'script_apply', 'test_world_loaded'),
    # FN_ENTER (cpu.h) calls fnprof_hit only while g_fnprof is set, and only a plan's fnrec window (test_traces.c, behind
    # the gate) sets it: idle, every lifted function pays FN_ENTER's g_fnprof test and nothing more
    ('main.c', 'fnprof_hit', 'test_fnrec_hit'),
    # XCX_WATCH, a diagnostics key (not a test key): read once at start-up, nothing per frame
    ('main.c', 'main', 'rt_watch_arm'),
}


def is_hook(file_name, name):
    local = HOOK_LOCAL.get(file_name)
    return bool(HOOK_API.match(name) or (local and local.match(name)))


GATE = 'TEST_HOOKS_ON()'
CALL = re.compile(r'\b([A-Za-z_]\w*)\s*\(')
# a function definition starting in column 0: its name; the body ends at the next "}" in column 0
DEFINITION = re.compile(r'^(?:[A-Za-z_][\w\s\*&:<>,]*?[\s\*&])?([A-Za-z_]\w*)\s*\([^;]*$')
KEYWORDS = {'if', 'for', 'while', 'switch', 'return', 'sizeof', 'defined'}


def sources():
    for p in sorted([*RUNTIME.glob('*.c'), *RUNTIME.glob('*.cpp'), *(RUNTIME / 'ui').glob('*.cpp'),
                     *(RUNTIME / 'platform').glob('*.c')]):
        if p.name not in SKIP:
            yield p


def strip(line):
    """The line without its // comment and string literals (a log line naming a function is not a call)."""
    line = re.sub(r'"(?:[^"\\]|\\.)*"', '""', line)
    return line.split('//', 1)[0]


def indent(line):
    return len(line) - len(line.lstrip(' '))


def ungated_calls(path):
    """[(line number, function, called name)] of calls to hook functions outside the gate."""
    lines = path.read_text(encoding='utf-8', errors='replace').splitlines()
    out = []
    fn = None   # the function whose body we are in (definitions start in column 0)
    for i, raw in enumerate(lines):
        line = strip(raw)
        if raw[:1] not in ('', ' ', '\t', '}', '#', '/') and '(' in line:
            m = DEFINITION.match(line)
            if m and m.group(1) not in KEYWORDS:
                fn = m.group(1)
        if raw.startswith('}'):
            fn = None
            continue
        if fn is None or is_hook(path.name, fn):
            continue   # outside functions (declarations), or inside a hook function
        for m in CALL.finditer(line):
            name = m.group(1)
            if not is_hook(path.name, name) or (path.name, fn, name) in ALLOWED:
                continue
            if GATE in line:
                continue
            # the enclosing block's opening line: the nearest line above at a smaller indent
            gated, own = False, indent(raw)
            for j in range(i - 1, -1, -1):
                above = lines[j]
                if not above.strip():
                    continue
                if indent(above) < own:
                    if GATE in strip(above):
                        gated = True
                        break
                    own = indent(above)
                    if own == 0:
                        break
            if not gated:
                out.append((i + 1, fn, name))
    return out


class TestHooksGate(unittest.TestCase):
    def test_every_hook_call_is_gated(self):
        bad = [f'{p.relative_to(ROOT).as_posix()}:{n}: {fn} calls {name} without {GATE}'
               for p in sources() for n, fn, name in ungated_calls(p)]
        self.assertFalse(bad, 'hook code reached without the test hooks gate (runtime/test_hooks.h):\n  ' +
                         '\n  '.join(bad))

    def test_hot_paths_have_their_gated_sites(self):
        """The sites the zero-cost argument names (docs/testing.md) are still there, each behind the gate: a moved or
        renamed one fails here rather than dropping out of the check above unnoticed."""
        sites = [
            ('boot.c', 'test_hooks_frame'),               # per presented frame
            ('nvn_api_obj.c', 'test_hooks_note_present'),  # per present
            ('vk_backend.c', 'vk_dump_poll'),             # per present: the frame dump's captures on demand
            ('vk_exec_draw.c', 'test_hooks_ui_hidden'),   # per replayed draw
            ('vk_exec_draw.c', 'test_draw_hidden'),       # per replayed draw: XCX_DRAW_HIDE
            ('nvn_api_cmd.c', 'draw_caller'),             # per recorded draw: XCX_DRAW_CALLERS
            ('input.c', 'fake_apply'),                    # per input poll
            ('ui/menu.cpp', 'plan_frame'),                # per menu frame
            ('ui/option_rows.cpp', 'geom_page'),          # per menu page drawn
            ('dev_warp.c', 'dev_grant_frame'),            # per game frame update
            ('dev_warp.c', 'fight_lab_frame'),            # per game frame update: the plan line "lab"
            ('dev_warp.c', 'test_avatar_frame'),          # per game frame update: the plan line "face"
            ('load_menu.c', 'game_menu_update'),          # per frame the game's main menu is up
            ('fs_host.c', 'save_meta_committed'),         # per save the game writes
        ]
        for rel, name in sites:
            text = (RUNTIME / rel).read_text(encoding='utf-8')
            calls = [ln for ln in text.splitlines() if re.search(rf'\b{name}\s*\(', strip(ln))
                     and not re.match(r'^[A-Za-z]', ln)]
            self.assertTrue(calls, f'runtime/{rel}: no call to {name}')
            # each one gated, on its line or by its block (the check above walks the blocks)
            ungated = [n for n, _, called in ungated_calls(RUNTIME / rel) if called == name]
            self.assertFalse(ungated, f'runtime/{rel}: {name} called without {GATE} at lines {ungated}')

    def test_the_checker_sees_an_ungated_call(self):
        """A file with one gated and one ungated call: only the second is reported."""
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'probe.c'
            p.write_text('static void draw(void) {\n'
                         '    if (TEST_HOOKS_ON()) test_hooks_note_present(0);\n'
                         '    if (TEST_HOOKS_ON() && x) {\n'
                         '        test_hooks_set_hide_ui(1);\n'
                         '    }\n'
                         '    test_hooks_ui_hidden(0);\n'
                         '}\n', encoding='utf-8')
            self.assertEqual(ungated_calls(p), [(6, 'draw', 'test_hooks_ui_hidden')])


if __name__ == '__main__':
    sys.exit(unittest.main())
