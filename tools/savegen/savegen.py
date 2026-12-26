"""Save generator: works out the game state at the end of a chapter from the game's own data tables and writes it as an
XCX_DEV_STATE file (runtime/dev_state.c). A boot that loads a save with that file and saves in the game's menu turns it
into a save of that state (docs/save-generator.md).

    python tools/savegen/savegen.py --game <game folder> state --after 8 --members natural,15 --out ch08.txt
    python tools/savegen/savegen.py --bdat <common.bdat> state --after 5 --report ch05.json

What it writes, the way the game itself leaves it:
- the story value at the end of the wanted chapter (the highest value the game's conditions use for that chapter);
- every story chapter up to it done, with the steps on each chapter's main chain (later chapters not taken);
- every mission the game requires before each of those chapters, and before those missions in turn, done with
  their main-chain steps;
- the recruit flag of each wanted member, and their recruit mission (with its prerequisites) done;
- what the story leaves outside the flag store: the game clock running (the prologue holds it), and past chapter 3
  the online tip seen and Offline as the play style, so a load opens no tip or Online/Offline prompt (boundary_values).
The missions the next chapter asks for are done too (--next ready). Anything else a condition asks for (surveyed share,
party level or members, affinity) is not written: the report lists it as bypassed. Those parts are only read when the
game offers a chapter or a mission, which a save past that point no longer needs.

Facts about the game data this relies on (2.0.0):
- The flag store's story value is 16-bit value 1 (chapter * 1000 + step). A mission's state is the 2-bit value at
  the index in its FLD_questlist row (column 0x14732B85 for a mission, 0x917BCBE4 for a step row, a row whose
  prt_quest_id is the mission): 0 not taken, 1 taken, 2 done. A mission's steps are chained by next_quest_a.
- A chapter's start condition is on its map hex (FLD_EvtHexInfo.gameCondId), not on its mission row.
- FLD_GameCondition: up to ten (condType, cond) pairs, all must hold; type 1 FLD_ConditionList_Scenario
  (S_FLG_MIN/MAX), 2 FLD_ConditionList_Quest (four (mission, min state, max state) slots), 4 FLD_ConditionList_Flag.
- MNU_MemberChange: per member (pc_id) the condition that lists them in Active Members; for most it is one 1-bit
  flag.
"""
import argparse
import json
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gamefiles import Tables  # noqa: E402
from didyoumean import close, fail, is_number, number, unknown  # noqa: E402
import conditions  # noqa: E402
import fields  # noqa: E402
import grants  # noqa: E402
import rules  # noqa: E402
from gameconst import (  # noqa: E402
    MISSION_INDEX, STEP_INDEX, REC_LEVEL, FLAG_COLS, COND_TYPES, CHAPTER_ROWS, PROLOGUE_ROW, CHAPTER_HEX,
    STORY_THOUSANDS, STORY_RECRUITS, END_STORY_OVERRIDE, OPEN_AT_END, RECRUIT_MISSIONS, MEMBER_NAMES, FLIGHT_FLAG,
    TAKEN_BASE, chapter_key, STORY_OPEN, LICENSE_MISSION, LICENSE_PARTS, WINGS_MISSION, MODULE_MISSION, CHAR_NAME_BASE,
    CHAR_SIZE, CHAR_LEVEL, CHAR_EXP, TIP_SEEN, PLAY_STYLE, CLOCK_HOLD, DECALS, CONSOLE_DECALS, CONSOLE_DECALS_STORY)

TIP_TABLE, TIP_SEEN_COL = 'BCB34762', '0DEC588C'   # the tutorial tips; a tip's seen byte index (column, per tip id)
ONLINE_TIP = 186        # the tip on online and offline play: shown at the first load past the online unlock (chapter 3)
DEV_STATE_MAX = 16384   # runtime/dev_state.c MAX_SETTINGS
DEV_GRANT_MAX = 4096    # runtime/dev_grant.c MAX_GRANTS
LEVEL_MAX = 99
HEADER = '# written by tools/savegen/savegen.py'


class Game:
    def __init__(self, tables):
        self.t = tables
        self.q = {r['_id']: r for r in tables.rows('FLD_questlist', ['prt_quest_id', 'next_quest_a', 'GameCondition',
                                                                     'category'])}
        c = conditions.of(tables)
        self.cond, self.sub, self.parts, self.quest_slots = c.cond, c.sub, c.parts, c.quest_slots
        self.hex = {r['_id']: r for r in tables.rows('FLD_EvtHexInfo', ['gameCondId'])}
        self.members = {r['pc_id']: r for r in tables.rows('MNU_MemberChange', ['pc_id', 'in_cond', 'test_cond',
                                                                                  'icon_cond'])}
        self.steps = {}
        for r in self.q.values():
            if r['prt_quest_id']:
                self.steps.setdefault(r['prt_quest_id'], []).append(r)
        self.offers = self._offer_conditions()
        self.chapter_end = self._chapter_ends()

    def _offer_conditions(self):
        """mission -> conditions that hold while it is offered or under way: map hexes and mission rows whose
        condition names the mission at state 0 or 1 (or its own GameCondition)."""
        out = {}
        for h in self.hex.values():
            for ty, sub in self.parts(h['gameCondId']):
                if ty == 2 and isinstance(sub, dict):
                    for q, lo, hi in self.quest_slots(sub):
                        if lo <= 1:
                            out.setdefault(q, set()).add(h['gameCondId'])
        for r in self.q.values():
            if r['GameCondition'] and not r['prt_quest_id']:
                out.setdefault(r['_id'], set()).add(r['GameCondition'])
        return out

    def _chapter_ends(self):
        top = {}
        for r in self.sub[1].values():
            for v in (r['S_FLG_MIN'], r['S_FLG_MAX']):
                if v >= 1000:
                    top[v // 1000] = max(top.get(v // 1000, 0), v)
        return {k: top[STORY_THOUSANDS.get(k, int(k))] for k in CHAPTER_ROWS}

    def chain(self, mission):
        """The step rows on a mission's main chain (next_quest_a from the mission), in order."""
        kids = {r['_id']: r for r in self.steps.get(mission, [])}
        return conditions.chain(self.q, kids, mission)[0]


def write_out(path, text):
    """Write an output file with the same bytes on every system: UTF-8, line ends LF."""
    Path(path).write_text(text, encoding='utf-8', newline='\n')


class State:
    def __init__(self, game):
        self.g = game
        self.story = None
        self.flags = {}            # (bits, index) -> value
        self.done = {}             # mission id -> why
        self.routes = {}           # finished mission -> the choices it was played with (rules.MissionRules.route)
        self.accept = []           # missions for the accepted list (the mission log), in the order a player takes them
        self.bypassed = []         # (what for, condition part)
        self.notes = []
        self.data = {}             # game data offset -> (width type, value)
        self.data_or = {}          # game data offset -> bits to set in that byte, the others kept (data:<o>:u8|=)
        self.grants = []           # XCX_DEV_GRANT lines
        self.roster = set()        # pc ids recruited in this state

    def set_mission(self, mid, value, why):
        r = self.g.q[mid]
        idx = r[MISSION_INDEX]
        if not idx:
            self.notes.append('mission %d has no state index' % mid)
            return
        self.flags[(2, idx)] = value
        for s in self.g.chain(mid):
            if s[STEP_INDEX]:
                self.flags[(2, s[STEP_INDEX])] = value
        if value == 2:
            self.done[mid] = why

    def require_condition(self, gid, why):
        """Satisfy what a condition asks of missions (done) and the story; record the rest as bypassed."""
        for ty, sub in self.g.parts(gid):
            if ty == 2 and isinstance(sub, dict):
                for q, lo, hi in self.g.quest_slots(sub):
                    if lo >= 2 and q not in self.done:
                        self.require_mission(q, why)
            elif ty == 1 and isinstance(sub, dict):
                if self.story is not None and not (sub['S_FLG_MIN'] <= self.story <= (sub['S_FLG_MAX'] or STORY_OPEN)):
                    self.bypassed.append((why, 'story %d..%d (save at %d)' % (sub['S_FLG_MIN'], sub['S_FLG_MAX'],
                                                                              self.story)))
            else:
                self.bypassed.append((why, COND_TYPES.get(ty, 'condition type %d' % ty)))

    def require_mission(self, mid, why):
        if mid not in self.g.q:
            self.bypassed.append((why, 'mission %d (not in the tables)' % mid))
            return
        mid = self.g.q[mid]['prt_quest_id'] or mid   # a step row: the mission it belongs to (done with all its chain)
        if mid in self.done:
            return
        self.set_mission(mid, 2, why)
        for gid in sorted(self.g.offers.get(mid, ())):
            self.require_condition(gid, 'mission %d' % mid)
        if mid == LICENSE_MISSION:
            for part in LICENSE_PARTS:
                self.require_mission(part, 'mission %d' % mid)
        self.take(mid)

    def take(self, mid):
        if mid not in self.accept:
            self.accept.append(mid)

    def recruit(self, pc, why):
        m, flag = self.g.members[pc], None
        for ty, sub in self.g.parts(m['in_cond']):
            if ty == 4 and isinstance(sub, dict) and sub[FLAG_COLS[0]] == 1:
                flag = sub[FLAG_COLS[1]]
            elif ty == 2 and isinstance(sub, dict):
                for q, lo, hi in self.g.quest_slots(sub):
                    if lo >= 2:
                        self.require_mission(q, 'member %d' % pc)
            elif ty == 1:
                self.notes.append('member %d follows the story value (nothing written)' % pc)
        if flag:
            self.flags[(1, flag)] = 1
        self.roster.add(pc)
        # Active Members shows a member only while icon_cond holds (a story range for most): say when it won't
        for ty, sub in self.g.parts(m['icon_cond']):
            if ty == 1 and isinstance(sub, dict) and self.story is not None:
                lo, hi = sub['S_FLG_MIN'], sub['S_FLG_MAX'] or STORY_OPEN
                if not lo <= self.story <= hi:
                    self.notes.append('member %d (%s) is not shown in Active Members at story %d (shown %d..%d)' % (
                        pc, MEMBER_NAMES.get(pc, '?'), self.story, lo, hi))
        if pc in RECRUIT_MISSIONS:
            self.require_mission(RECRUIT_MISSIONS[pc], 'member %d recruit mission' % pc)
        for ty, sub in self.g.parts(m['test_cond']):
            if ty == 2 and isinstance(sub, dict):
                for q, lo, hi in self.g.quest_slots(sub):
                    self.require_mission(q, 'member %d recruit mission' % pc)

    def lines(self):
        """The state as XCX_DEV_STATE lines."""
        out = [HEADER, 'scenario=%d' % self.story]
        # The mission log lists the accepted list (game data, the order missions were taken), not the states. The game
        # copies the list once while the save loads (main+0x41c860), leaving out a mission that is neither taken nor
        # done, and each save then writes the copy back. So the flags that test needs come first, the list next and the
        # long rest last.
        first = self._accepted_flags()
        out += ['flag:%d:%d=%d' % (*k, self.flags[k]) for k in sorted(first)]
        out += ['accept=%d' % m for m in self.accept]
        out += ['flag:%d:%d=%d' % (*k, v) for k, v in sorted(self.flags.items()) if k not in first]
        out += ['data:%x:%s=%d' % (off, ty, v) for off, (ty, v) in sorted(self.data.items())]
        out += ['data:%x:u8|=%d' % (off, v) for off, v in sorted(self.data_or.items())]
        return out

    def _accepted_flags(self):
        """The flags that keep the accepted missions in the list when the game loads it: a mission's state where that is
        2 or 3, else its taken flag."""
        keep = set()
        for mid in self.accept:
            state = (2, self.g.q.get(mid, {}).get(MISSION_INDEX, 0))
            if self.flags.get(state, 0) >= 2:
                keep.add(state)
            elif self.flags.get((1, TAKEN_BASE + mid)):
                keep.add((1, TAKEN_BASE + mid))
        return keep


def set_levels(st, level, rec):
    """Cross and the recruited members at a level ('rec' = the recommended level, a number, or 'keep')."""
    if level == 'keep':
        return
    lv = rec if level == 'rec' else number('level (rec, keep or a number)', level, 1, LEVEL_MAX)
    if not lv:
        return
    for k in [0] + sorted(st.roster):
        n = CHAR_NAME_BASE + k * CHAR_SIZE
        st.data[n + CHAR_LEVEL] = ('u16', lv)
        st.data[n + CHAR_EXP] = ('u32', 0)
    st.notes.append('level %d for Cross and members %s' % (
        lv, ','.join(MEMBER_NAMES.get(k, str(k)) for k in sorted(st.roster)) or 'none'))


def add_skells(st, skells):
    """Skells need the License done (the grant lines themselves come from grants.apply); the last one is Cross's."""
    if not skells:
        return
    st.require_mission(LICENSE_MISSION, 'skell')   # The Skell License
    if st.story is not None and st.story < 6015:
        st.notes.append('a Skell before chapter 6 is ahead of the story (the License opens after chapter 6)')


def ask_mission(st, spec, later):
    """A mission the user asks for: "1415", or "1415:ab", finished with those choices (rules.py). `later` is
    {state index: chapter} of the chapters the state has not done."""
    mid, colon, choices = str(spec).strip().partition(':')
    mid = number('mission', mid, 1, 65535)
    if mid not in st.g.q:
        fail('no mission %d (FLD_questlist rows %d to %d)' % (mid, min(st.g.q), max(st.g.q)))
    mid = st.g.q[mid]['prt_quest_id'] or mid             # a step row: its mission is meant
    index = st.g.q[mid][MISSION_INDEX]
    if not index:
        fail("mission %d has no state in the game's flags, so it can't be done in a state" % mid)
    if index in later:
        fail('mission %d shares its state with chapter %s, which this state has not done: use --after' % (
            mid, later[index]))
    if set(choices) - set('ab') or (colon and not choices):
        fail('mission %s: choices are letters a and b' % spec)
    if st.routes.setdefault(mid, choices) != choices:
        fail('mission %d is asked for twice with different choices' % mid)
    if choices:
        r = rules.MissionRules(st.g)
        n = len(r.decisions(r.route(mid, choices)[0]))
        if len(choices) > n:
            fail('mission %s: %d choices, but this route has %d' % (spec, len(choices), n))
    st.require_mission(mid, 'asked')


def build_state(game, after, members=(), missions=(), flight=False):
    st = State(game)
    keys = sorted(CHAPTER_ROWS)
    try:
        after = chapter_key(after)
    except ValueError:
        fail("no chapter '%s' (1-12, 13.1-13.3, or 0 for none)" % after)
    if after and after not in CHAPTER_ROWS:
        fail('no chapter %s (1-12, 13.1-13.3, or 0 for none)' % after)
    st.story = game.chapter_end[after] if after else 1001
    if st.story in END_STORY_OVERRIDE:
        st.notes.append('story %d instead of the chapter end %d: a save made at that value never finishes loading' % (
            END_STORY_OVERRIDE[st.story], st.story))
        st.story = END_STORY_OVERRIDE[st.story]
    nxt = [k for k in keys if k > after]
    st.rec_level = game.q[CHAPTER_ROWS[nxt[0]]].get(REC_LEVEL, 0) if nxt else 50
    st.set_mission(PROLOGUE_ROW, 2, 'prologue')
    st.take(PROLOGUE_ROW)
    for k in keys:
        mid = CHAPTER_ROWS[k]
        if k <= after:
            st.set_mission(mid, 2, 'chapter %s' % k)
            if k in CHAPTER_HEX:
                st.require_condition(game.hex[CHAPTER_HEX[k]]['gameCondId'], 'chapter %s' % k)
            st.take(mid)
        else:
            st.set_mission(mid, 0, 'later chapter')
    st.chapters_done = [k for k in keys if k <= after]
    natural = [pc for pc, ch in STORY_RECRUITS.items() if ch <= after]
    want = []
    for m in members:
        m = str(m).strip()
        if m == 'natural':
            want += natural
        elif m == 'all':
            want += sorted(game.members)
        elif m:
            names = {v.lower(): k for k, v in MEMBER_NAMES.items()}
            if not is_number(m) and m.lower() not in names:
                unknown('member', m, MEMBER_NAMES.values(), 'or natural, all, or a pc id')
            want.append(number('member', m, min(game.members), max(game.members)) if is_number(m) else names[m.lower()])
    for pc in dict.fromkeys(want):
        st.recruit(pc, 'member %d' % pc)
    # members the story itself keeps in the roster for a range of story values (Lao: chapter 4 to 10)
    for pc, m in game.members.items():
        for ty, sub in game.parts(m['in_cond']):
            if ty == 1 and isinstance(sub, dict) and pc not in (11, 12):
                if sub['S_FLG_MIN'] <= st.story <= (sub['S_FLG_MAX'] or STORY_OPEN):
                    st.roster.add(pc)
    later = {game.q[CHAPTER_ROWS[k]][MISSION_INDEX]: k for k in keys if k > after}
    for m in missions:
        ask_mission(st, m, later)
    if flight:
        # the flag alone makes Skells fly; the missions that lead to it are done too, so the log matches
        st.flags[(1, FLIGHT_FLAG)] = 1
        for mid in (LICENSE_MISSION, WINGS_MISSION, MODULE_MISSION):
            st.require_mission(mid, 'flight')
        if st.story is not None and st.story < 9012:
            st.notes.append("flight before chapter 9 is ahead of the story (A Girl's Wings opens after chapter 9)")
    return st


RECIPE_KEYS = {'after': str, 'members': list, 'missions': list, 'level': str, 'skell': list, 'skells': list,
               'flight': bool, 'items': list, 'key_items': list, 'probes': list, 'gear': list, 'fuel': str,
               'all_tips': bool, 'next': str}
RECIPE_KEYS.update({k: 'field' for k in fields.KEYS})
RECIPE_OTHER = {'name', 'about'}
DEFAULTS = {'members': 'natural', 'level': 'rec', 'next': 'ready', 'flight': False, 'all_tips': False}   # else nothing
NEXT = ('ready', 'off')


def recipe_value(k, ty, v):
    """A recipe value as its option's string (or bool); a value of another kind is refused."""
    plain = lambda x: isinstance(x, (str, int, float)) and not isinstance(x, bool)
    if ty is bool:
        if not isinstance(v, bool):
            fail('recipe: %s is true or false, without quotes' % k)
        return v
    parts = v if isinstance(v, list) else list(v.values()) if isinstance(v, dict) and ty == 'field' else [v]
    if not all(map(plain, parts)) or (ty is str and isinstance(v, list)):
        fail("recipe: %s can't be %s" % (k, json.dumps(v)[:60]))
    return fields.as_cli(k, v)


def apply_recipe(a, r):
    """Fill options from a recipe; an option given on the command line wins. Lists become comma lists."""
    if not isinstance(r, dict):
        fail('the recipe is not a JSON object')
    bad = set(r) - set(RECIPE_KEYS) - RECIPE_OTHER
    if bad:
        known = sorted(set(RECIPE_KEYS) | RECIPE_OTHER)
        fail('recipe: unknown keys %s' % '; '.join(
            "'%s'%s" % (k, ' (did you mean: %s?)' % ', '.join(close(k, known)) if close(k, known) else '')
            for k in sorted(bad)))
    for k, ty in RECIPE_KEYS.items():
        if k in r:
            v, to = recipe_value(k, ty, r[k]), 'skells' if k == 'skell' else k
            if k == 'skell' and 'skells' in r:
                fail('recipe: skell and skells are the same key')
            if getattr(a, to, None) is None:
                setattr(a, to, v)


def boundary_values(game, st):
    """What a playthrough leaves at the chapter boundaries outside the flag store.
    - The clock runs: the prologue's script holds it (timeStop) and a later prologue script lets it go, so a state
      written onto a prologue save would keep it stopped at 00:00, and every save made from it too.
    - Past chapter 3's online unlock the game shows its tip on online and offline play at the first load, then asks
      Online or Offline at every load until the player picks one with "don't show": the tip seen and Offline, as the
      tip and the prompt leave it (a test pad can't page through the tip or answer the prompt).
    - The wall decals the BLADE home console hands out at its first use from story 11011 on.
      Real saves have them from 12023 on and never up to 10010; in between, a state is one of a player yet to use it."""
    st.data[CLOCK_HOLD] = ('u8', 0)
    if st.story >= CONSOLE_DECALS_STORY:
        st.data.update({DECALS + 4 * i: ('u32', 1) for i in CONSOLE_DECALS})
    if 3 in st.chapters_done:
        tip = {r['_id']: r for r in game.t.rows(TIP_TABLE)}[ONLINE_TIP]
        off = TIP_SEEN + tip[TIP_SEEN_COL]
        st.data_or[off] = st.data_or.get(off, 0) | 1
        st.data[PLAY_STYLE] = ('u8', 1)


def all_tips_seen(game, st):
    """Every tutorial tip marked seen, so no tip window opens over a test (a test pad can't page through one). For test
    states only: a player's save keeps the game's own tips."""
    n = 0
    for row in game.t.rows(TIP_TABLE):
        off = TIP_SEEN + row[TIP_SEEN_COL]
        st.data_or[off] = st.data_or.get(off, 0) | 1
        n += 1
    st.notes.append('all %d tutorial tips marked seen (--all-tips: a test state, not for a player save)' % n)


def still_open(st, mid):
    """A mission the finished chapters started and did not finish: taken, at its first step."""
    st.done.pop(mid, None)
    st.flags[(2, st.g.q[mid][MISSION_INDEX])] = 1
    st.flags[(1, TAKEN_BASE + mid)] = 1
    for n, row in enumerate(st.g.steps.get(mid, [])):
        if row[STEP_INDEX]:
            st.flags[(2, row[STEP_INDEX])] = 0 if n else 1
            st.flags[(1, TAKEN_BASE + row['_id'])] = 0 if n else 1
    st.take(mid)
    st.notes.append('mission %d: under way at the end of the chapter' % mid)


def open_next(game, st):
    """`next: ready`: the missions the chapter after the last one done asks for are done too."""
    coming = min((k for k in CHAPTER_ROWS if k not in st.chapters_done), default=None)
    if coming in CHAPTER_HEX:
        st.require_condition(game.hex[CHAPTER_HEX[coming]]['gameCondId'], 'chapter %s opens' % coming)


def make_state(game, a):
    """The state a `state` command's options (and recipe) ask for."""
    if a.after in (None, ''):
        fail('give --after <chapter>')
    for k, v in DEFAULTS.items():
        if getattr(a, k) is None:
            setattr(a, k, v)
    if a.next not in NEXT:
        unknown('next', a.next, NEXT)
    split = lambda v: [x.strip() for x in str(v or '').split(',') if x.strip()]
    st = build_state(game, a.after, a.members.split(','), split(a.missions), a.flight)
    if a.next == 'ready':
        open_next(game, st)
    if WINGS_MISSION in st.done:        # in real saves Skells fly exactly when it is finished, and the two other
        st.flags[(1, FLIGHT_FLAG)] = 1  # missions are finished in all of those
        for mid in (LICENSE_MISSION, MODULE_MISSION):
            st.require_mission(mid, 'flight')
    set_levels(st, a.level, st.rec_level)
    if st.story in OPEN_AT_END:
        still_open(st, OPEN_AT_END[st.story])
    skells = split(a.skells)
    if LICENSE_MISSION in st.done and not skells:
        skells = ['license']        # the Skell that comes with the license: every real save that has it holds one
    add_skells(st, skells)
    grants.apply(st, game.t, {v.lower(): k for k, v in MEMBER_NAMES.items()}, split(a.items), split(a.key_items),
                 split(a.probes), split(a.gear), skells, a.fuel or None)
    fields.apply(st, {k: getattr(a, k) for k in fields.KEYS}, MEMBER_NAMES, game.t)
    boundary_values(game, st)
    if a.all_tips:
        all_tips_seen(game, st)
    rules.apply(st, rules.MissionRules(game))      # what the finished missions leave
    return st


def build_parser():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument('--game', help='game folder (reads romfs/romfs.bin)')
    src.add_argument('--bdat', help='an extracted common.bdat instead')
    sub = ap.add_subparsers(dest='cmd', required=True)
    s = sub.add_parser('state', help='write a dev state file for a game state')
    s.add_argument('--after', help='chapter finished: 1-12, 13.1-13.3 (0: none)')
    s.add_argument('--members', help="comma list: natural, all, pc ids or names (default natural)")
    s.add_argument('--missions', help='comma list of FLD_questlist mission ids to have done; 1415:b = with '
                   'those choices')
    yes_no = argparse.BooleanOptionalAction
    s.add_argument('--flight', action=yes_no, help='Skells can fly (and the missions leading to it done)')
    s.add_argument('--all-tips', dest='all_tips', action=yes_no,
                   help='every tutorial tip marked seen, so none opens over a test (test states only)')
    s.add_argument('--next', choices=NEXT,
                   help='ready (default): the missions the next chapter asks for are done too; '
                        'off: only what the chapters done asked for')
    s.add_argument('--level', help="rec (the next chapter's recommended level, default), a number, "
                   "or keep (the base save's)")
    s.add_argument('--skells', '--skell', help='comma list: license, formula or DEF_DlList presets; the last is '
                   "Cross's")
    s.add_argument('--items', help='comma list of <kind or type>:<id>[x<count>]; kinds: ' + ', '.join(grants.KINDS))
    s.add_argument('--key-items', dest='key_items', help='comma list of Important Items ids [x<count>]')
    s.add_argument('--probes', help='comma list of data probe ids [x<count>]')
    s.add_argument('--gear', help='comma list of <who>:<kind>:<id> (who: cross, a member, bag; kinds: %s)' % (
        ', '.join(grants.GEAR_KINDS)))
    s.add_argument('--fuel', help='full, or an amount for every Skell in the hangar')
    s.add_argument('--grant-out', help='XCX_DEV_GRANT file: items, gear, Skells, fuel (default: <out>.grant.txt when '
                   'needed)')
    s.add_argument('--out', help='dev state file (default: print)')
    s.add_argument('--report', help='JSON report: what was satisfied and what was bypassed')
    s.add_argument('--recipe', help='a recipe JSON file (tools/savegen/recipes; docs/save-generator.md): its keys fill '
                   'the options not given on the command line')
    for k in fields.KEYS:   # game data fields (fields.py): amounts, ids, or name=value lists
        s.add_argument('--' + k, help=fields.KEYS[k])
    sub.add_parser('chapters', help='list chapters with their end story values')
    sub.add_parser('skells', help='list the Skell presets: preset, frame, frame level, fuel maximum')
    return ap


def load_recipe(path):
    """A recipe file's JSON; a missing file or bad JSON is a plain error (exit 2), a missing one names the closest
    recipes of tools/savegen/recipes."""
    p = Path(path)
    if not p.is_file():
        here = [f.stem for f in (Path(__file__).resolve().parent / 'recipes').glob('*.json')]
        near = close(p.stem, here)
        fail("no recipe file '%s'%s" % (path, ' (did you mean: %s?)' % ', '.join(
            'tools/savegen/recipes/%s.json' % n for n in near) if near
                                       else ' (recipes are in tools/savegen/recipes)'))
    try:
        return json.loads(p.read_text(encoding='utf-8-sig'), object_pairs_hook=_once)
    except (ValueError, RecursionError) as e:
        fail("recipe '%s' is not valid JSON: %s" % (path, e))
    except OSError as e:
        fail("cannot read recipe '%s': %s" % (path, e))


def _once(pairs):
    """A JSON object's dict; a key given twice is an error."""
    out = dict(pairs)
    if len(out) < len(pairs):
        names = [k for k, _ in pairs]
        raise ValueError('%s given twice' % ', '.join(sorted({k for k in names if names.count(k) > 1})))
    return out


def output_paths(a):
    """The state, grant and report file asked for (None: not written). Checked before any work: the folders are there,
    no path is used twice, the files read included, and a grant file already there is this tool's own."""
    grant = a.grant_out or (a.out + '.grant.txt' if a.out and a.out.lower() != os.devnull else None)
    seen = {}
    romfs = Path(a.game) / 'romfs' if a.game else None
    for name, path in (('--bdat', a.bdat), ("the game's file", romfs and romfs / 'romfs.bin'),
                       ("the game's file", romfs and romfs / 'index.json'), ('--recipe', a.recipe),
                       ('--out', a.out), ('--grant-out', grant), ('--report', a.report)):
        if not path or str(path).lower() == os.devnull:
            continue
        key = os.path.normcase(os.path.realpath(path))
        if key in seen:
            fail('%s and %s are the same file: %s' % (seen[key], name, path))
        seen[key] = name
        if name in ('--out', '--grant-out', '--report'):
            if not Path(path).resolve().parent.is_dir():
                fail('%s %s: the folder does not exist' % (name, path))
            if Path(path).is_dir():
                fail('%s %s is a folder' % (name, path))
    if grant and Path(grant).is_file() and not own_grants(grant):
        fail('%s exists and is not a grant file of this tool, so it is left alone' % grant)
    return a.out, grant, a.report


def own_grants(path):
    """Whether a file is a grant file this tool wrote (its first line, then nothing but grants), or empty. A state file
    has the same first line."""
    try:
        text = Path(path).read_text(encoding='utf-8', errors='replace')
    except OSError as e:
        fail('cannot read %s: %s' % (path, e))
    first, *rest = text.splitlines() or [HEADER]
    return first == HEADER and all(line.split(' ')[0] in grants.WORDS for line in rest)


def main(argv=None):
    a = build_parser().parse_args(argv)
    if a.cmd == 'state':
        out, grant_out, report = output_paths(a)
        if a.recipe:
            apply_recipe(a, load_recipe(a.recipe))
    game = Game(Tables(a.game, a.bdat))
    if a.cmd == 'skells':
        for row in grants.Grants(game.t, {}).skell_table():
            print('preset %-4d frame %-4d level %-3d fuel %d' % row)
        return
    if a.cmd == 'chapters':
        for k in sorted(CHAPTER_ROWS):
            print('chapter %-5s mission row %-5d end value %d' % (k, CHAPTER_ROWS[k], game.chapter_end[k]))
        return
    st = make_state(game, a)
    lines = st.lines()
    if len(lines) - 1 > DEV_STATE_MAX:
        fail('%d dev state settings, more than runtime/dev_state.c takes (%d)' % (len(lines) - 1, DEV_STATE_MAX))
    if len(st.grants) > DEV_GRANT_MAX:
        fail('%d grants, more than runtime/dev_grant.c takes (%d)' % (len(st.grants), DEV_GRANT_MAX))
    written = []
    try:
        write_files(a, st, lines, out, grant_out, report, written)
    except OSError as e:
        fail('cannot write: %s%s' % (e, ' (already written: %s)' % ', '.join(written) if written else ''))
    print('savegen: after chapter %s, story %d, %d missions done, %d values, %d bypassed, %d notes%s' % (
        a.after, st.story, len(st.done), len(st.flags), len({'%s: %s' % b for b in st.bypassed}), len(st.notes),
        '' if report else ' (--report lists them)'), file=sys.stderr)
    if written:
        print('savegen: wrote %s' % ', '.join(written), file=sys.stderr)


def write_files(a, st, lines, out, grant_out, report, written):
    """Write what was asked for, or print the state; each path goes into `written` once its file is there."""
    if st.grants and grant_out:
        write_out(grant_out, '\n'.join([HEADER, *st.grants]) + '\n')
        written.append(grant_out)
    if out:
        write_out(out, '\n'.join(lines) + '\n')
        written.append(out)
    else:
        print('\n'.join(lines))
        if st.grants and not grant_out:     # as comments: a printed state can be saved as one file
            print('\n'.join('# ' + g for g in ['grants (--grant-out writes them):', *st.grants]))
    if grant_out and not st.grants and Path(grant_out).is_file():
        Path(grant_out).unlink()      # an earlier run's: it must not be loaded with this state
        print('savegen: removed %s, this state has no grants' % grant_out, file=sys.stderr)
    bypassed = sorted({'%s: %s' % b for b in st.bypassed})
    if report:
        write_out(report, json.dumps({
            'after': a.after, 'story': st.story, 'level': st.data.get(CHAR_NAME_BASE + CHAR_LEVEL, (0, None))[1],
            'fields': {k: getattr(a, k) for k in fields.KEYS if getattr(a, k) not in (None, '')},
            'data': {'%x' % off: [ty, v] for off, (ty, v) in sorted(st.data.items())}, 'grants': st.grants,
            'expect': st.expect, 'missions_done': {str(k): v for k, v in sorted(st.done.items())},
            'flags': len(st.flags), 'bypassed': bypassed, 'notes': st.notes}, indent=1))
        written.append(report)


if __name__ == '__main__':
    main()
