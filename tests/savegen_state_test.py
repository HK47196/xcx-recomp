"""The save generator (tools/savegen) on invented tables: no game, no game data. tests/savegen_fixture.py writes a
small made-up story as a BDAT file; these cases run Game, build_state, set_levels, boundary_values, the mission rules,
the grants and the command line on it.

    python tests/savegen_state_test.py -v

Runs on any Python 3.11 or newer (the made-up game folder is stored unpacked, so zstd is not needed).
"""
import contextlib
import hashlib
import io
import json
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))
import savegen_fixture as F  # noqa: E402  (puts tools/savegen first on sys.path)
import gameconst as K  # noqa: E402
import savegen  # noqa: E402
import classes  # noqa: E402
import didyoumean  # noqa: E402
import fields  # noqa: E402
import gamefiles  # noqa: E402
import grants  # noqa: E402
import rules  # noqa: E402
from gamefiles import xxh64, murmur3  # noqa: E402

assert Path(savegen.__file__).resolve().parent == ROOT / 'tools' / 'savegen', savegen.__file__


def game(sp=None):
    return savegen.Game(F.tables(sp or F.spec()))


class FixtureTest(unittest.TestCase):
    """The fixture parses."""

    def test_ids_hashed_keys_and_dense_rows(self):
        t = F.tables(F.spec())
        key = '%08X' % murmur3('FLD_questlist')
        self.assertIn(key, t.raw)
        cols, rows = t.raw[key]
        self.assertEqual(('%08X' % murmur3('prt_quest_id'), 3), cols[0])
        self.assertEqual((rows[0]['_id'], rows[-1]['_id'], len(rows)), (1, 2520, 2520))
        self.assertEqual(rows[8][K.MISSION_INDEX], 109)          # row 9
        self.assertEqual([r['_id'] for r in t.raw['BCB34762'][1]], [186])   # a hash given as the table's name

    def test_row_gaps_are_zero_rows(self):
        sp = {'T': (['A'], {3: {'A': 5}, 6: {'A': 7}})}
        rows = F.tables(sp).raw['%08X' % murmur3('T')][1]
        self.assertEqual([(r['_id'], r['%08X' % murmur3('A')]) for r in rows],
                         [(3, 5), (4, 0), (5, 0), (6, 7)])

    def test_aliases_come_last(self):
        t = F.tables(F.spec())
        row = t.rows('FLD_questlist', ['prt_quest_id', 'next_quest_a'])[8]
        self.assertEqual(list(row)[-2:], ['prt_quest_id', 'next_quest_a'])
        self.assertEqual(row['next_quest_a'], 10)
        self.assertEqual(row['%08X' % murmur3('next_quest_a')], 10)

    def test_string_column(self):
        sp = {'T': (['Name', 'N'], {5: {'Name': 'abc', 'N': 3}, 7: {'N': 4}})}
        rows = F.tables(sp).rows('T', ['Name', 'N'])
        self.assertEqual([(r['_id'], r['Name'], r['N']) for r in rows], [(5, 'abc', 3), (6, '', 0), (7, '', 4)])

    def test_unknown_column_is_an_error(self):
        sp = F.spec()
        with self.assertRaises(KeyError):
            F.put(sp, 'FLD_EvtHexInfo', 3, nope=1)


class HashTest(unittest.TestCase):
    """Hash vectors."""

    def test_xxh64_empty(self):
        self.assertEqual(xxh64(b''), 0xEF46DB3751D8E999)

    def test_murmur3_empty(self):
        self.assertEqual(murmur3(b''), 0)
        self.assertEqual(murmur3(''), 0)
        self.assertEqual(murmur3('abc'), murmur3(b'abc'))


class ChapterEndTest(unittest.TestCase):
    """Game.chapter_end."""

    def test_chapter_13_acts_use_their_own_thousands(self):
        g = game()
        self.assertEqual((g.chapter_end[13.1], g.chapter_end[13.2], g.chapter_end[13.3]), (13033, 14034, 15035))

    def test_every_chapter_ends_at_the_top_of_its_thousand(self):
        g = game()
        self.assertEqual(sorted(g.chapter_end), F.CHAPTER_KEYS)
        for k in F.CHAPTER_KEYS:
            self.assertEqual(g.chapter_end[k], F.end_of(k), k)

    def test_a_condition_value_above_the_end_moves_it(self):
        sp = F.spec()
        F.put(sp, 'FLD_ConditionList_Scenario', 300, S_FLG_MIN=5000, S_FLG_MAX=5100)
        self.assertEqual(game(sp).chapter_end[5], 5100)


class BuildStateTest(unittest.TestCase):
    """build_state on the fixture."""

    def test_before_the_first_chapter(self):
        g = game()
        st = savegen.build_state(g, 0)
        self.assertEqual(st.story, 1001)
        self.assertEqual(st.done, {1: 'prologue'})
        self.assertEqual((st.chapters_done, st.accept), ([], [1]))
        self.assertEqual(st.rec_level, 12)       # chapter 1's recommended level
        self.assertEqual(st.flags[(2, 101)], 2)   # the prologue
        self.assertEqual(st.flags[(2, 109)], 0)   # chapter 1 not taken
        self.assertEqual(st.flags[(2, 111)], 0)   # nor its second step

    def test_after_chapter_5_lines(self):
        st = savegen.build_state(game(), 5)
        self.assertEqual(st.rec_level, 22)
        self.assertEqual(st.done, {1: 'prologue', 9: 'chapter 1', 15: 'chapter 2', 20: 'chapter 3', 26: 'chapter 4',
                                   32: 'chapter 5'})
        later = [142, 143, 147, 148, 154, 155, 162, 163, 168, 169, 173, 174, 181, 182, 2565, 2566, 2577, 2578, 2603,
                 2604]
        self.assertEqual(st.lines(),
                         ['# written by tools/savegen/savegen.py', 'scenario=5025'] +
                         ['flag:2:%d=2' % i for i in (101, 109, 115, 120, 126, 132)] +     # the missions of the log
                         ['accept=%d' % m for m in (1, 9, 15, 20, 26, 32)] +
                         ['flag:2:%d=2' % i for i in (102, 110, 111, 116, 121, 127, 133)] +     # their steps
                         ['flag:2:%d=0' % i for i in later])

    def test_a_chapter_past_the_last_is_refused(self):
        with self.assertRaises(SystemExit):
            savegen.build_state(game(), 14)


class PrerequisiteTest(unittest.TestCase):
    """What a condition asks for."""

    def chain_spec(self):
        """Chapter 4's hex needs mission 500 done; 500's offer needs 501 done."""
        sp = F.spec()
        F.quest_cond(sp, 1, (500, 2, 2))
        F.quest_cond(sp, 2, (501, 2, 2))
        F.cond(sp, 103, (2, 1), (1, 104))
        F.cond(sp, 500, (2, 2))
        F.put(sp, 'FLD_questlist', 500, GameCondition=500)
        return sp

    def test_a_hex_condition_needs_a_mission_whose_offer_needs_another(self):
        st = savegen.build_state(game(self.chain_spec()), 4)
        self.assertEqual(st.done, {1: 'prologue', 9: 'chapter 1', 15: 'chapter 2', 20: 'chapter 3',
                                   500: 'chapter 4', 501: 'mission 500', 26: 'chapter 4'})
        self.assertEqual(st.accept, [1, 9, 15, 20, 501, 500, 26])    # the requirement first, then what needed it
        self.assertEqual((st.flags[(2, 600)], st.flags[(2, 601)]), (2, 2))
        self.assertEqual(st.bypassed, [])

    def test_offers_that_need_each_other_end(self):
        sp = F.spec()
        F.quest_cond(sp, 3, (601, 2, 2))
        F.quest_cond(sp, 4, (600, 2, 2))
        F.cond(sp, 610, (2, 3))
        F.cond(sp, 611, (2, 4))
        F.put(sp, 'FLD_questlist', 600, GameCondition=610, next_quest_a=602)
        F.put(sp, 'FLD_questlist', 601, GameCondition=611)
        F.put_cells(sp, 'FLD_questlist', 602, {'prt_quest_id': 600, K.STEP_INDEX: 702})
        st = savegen.build_state(game(sp), 0, missions=[602])    # a step row: its mission is meant
        self.assertEqual(st.done, {1: 'prologue', 600: 'asked', 601: 'mission 600'})
        self.assertEqual(st.accept, [1, 601, 600])
        self.assertEqual(st.flags[(2, 702)], 2)                  # the step is done with its mission

    def test_parts_the_generator_cannot_write_are_reported(self):
        sp = F.spec()
        F.put(sp, 'FLD_ConditionList_Scenario', 202, S_FLG_MIN=7001, S_FLG_MAX=7005)
        F.cond(sp, 620, (9, 5))
        F.cond(sp, 621, (1, 202))
        F.put(sp, 'FLD_questlist', 620, GameCondition=620)
        F.put(sp, 'FLD_questlist', 621, GameCondition=621)
        st = savegen.build_state(game(sp), 0, missions=[620, 621])
        self.assertEqual(st.bypassed, [('mission 620', 'surveyed share'),
                                       ('mission 621', 'story 7001..7005 (save at 1001)')])
        self.assertEqual(set(st.done), {1, 620, 621})


class RecruitTest(unittest.TestCase):
    """Members."""

    def test_natural_recruits_follow_the_story(self):
        g = game()
        self.assertEqual(savegen.build_state(g, 0, ['natural']).roster, {11})
        st = savegen.build_state(g, 3, ['natural'])
        self.assertEqual(st.roster, {11, 12, 5, 7, 14})
        self.assertEqual({i for (b, i), v in st.flags.items() if b == 1}, {2000 + pc for pc in (11, 12, 5, 7, 14)})
        self.assertEqual(savegen.build_state(g, 13.1, ['natural']).roster, {11, 12, 5, 7, 14, 2, 19})

    def test_only_a_one_bit_flag_is_written(self):
        sp = F.spec()
        F.put_cells(sp, 'FLD_ConditionList_Flag', 5, {K.FLAG_COLS[0]: 2})
        st = savegen.build_state(game(sp), 0, [5])
        self.assertEqual(st.roster, {5})
        self.assertNotIn((1, 2005), st.flags)

    def test_recruit_missions(self):
        sp = F.spec()
        F.quest_cond(sp, 3, (700, 2, 2))
        F.cond(sp, 330, (2, 3))
        F.put(sp, 'MNU_MemberChange', 12, test_cond=330)    # pc 12 names a mission in its test condition
        F.quest_cond(sp, 5, (701, 2, 2))
        F.cond(sp, 305, (4, 5), (2, 5))                      # pc 5's listing asks for a mission as well
        st = savegen.build_state(game(sp), 0, [1, 12])
        self.assertEqual(st.done[K.RECRUIT_MISSIONS[1]], 'member 1 recruit mission')   # RECRUIT_MISSIONS
        self.assertEqual(st.done[700], 'member 12 recruit mission')                    # test_cond
        self.assertEqual(st.flags[(1, 2001)], 1)
        self.assertEqual(savegen.build_state(game(sp), 0, [5]).done[701], 'member 5')   # in_cond

    def test_members_by_name_and_all(self):
        g = game()
        self.assertEqual(savegen.build_state(g, 0, ['elma', 'Lin']).roster, {11, 12})
        self.assertEqual(savegen.build_state(g, 0, ['all']).roster, set(range(1, 23)))
        self.assertEqual(savegen.build_state(g, 0, ['natural', '11', 'elma']).roster, {11})   # no duplicates

    def test_notes(self):
        g = game()
        st = savegen.build_state(g, 0, ['all'])
        self.assertIn('member 3 follows the story value (nothing written)', st.notes)
        self.assertIn('member 2 (%s) is not shown in Active Members at story 1001 (shown %d..%d)' % (
            K.MEMBER_NAMES[2], F.SHOWN_FROM, K.STORY_OPEN), st.notes)
        self.assertEqual(sum('not shown' in n for n in st.notes), 1)


class LevelTest(unittest.TestCase):
    """set_levels."""

    def entry(self, k):
        return K.CHAR_NAME_BASE + k * K.CHAR_SIZE

    def test_rec_levels_cross_and_the_story_members(self):
        st = savegen.build_state(game(), 5)     # story 5025: inside Lao's range
        savegen.set_levels(st, 'rec', st.rec_level)
        self.assertEqual(sorted(st.data), sorted(self.entry(k) + o for k in (0, 3) for o in (0x7A, 0x7C)))
        for k in (0, 3):
            self.assertEqual((st.data[self.entry(k) + 0x7A], st.data[self.entry(k) + 0x7C]), (('u16', 22), ('u32', 0)))
        self.assertEqual(st.data[0xF8 + 0x7A], ('u16', 22))
        self.assertTrue(st.notes[-1].startswith('level 22 for Cross and members %s' % K.MEMBER_NAMES[3]))

    def test_recruits_and_a_number(self):
        st = savegen.build_state(game(), 9, [11])      # story 9029: past Lao's range
        savegen.set_levels(st, '30', 99)
        self.assertEqual(sorted(st.data), sorted(self.entry(k) + o for k in (0, 11) for o in (0x7A, 0x7C)))
        self.assertEqual(st.data[self.entry(11) + 0x7A], ('u16', 30))

    def test_keep_and_zero_write_nothing(self):
        st = savegen.build_state(game(), 5)
        self.assertEqual(st.roster, {3})             # Lao is there whatever the level
        savegen.set_levels(st, 'keep', 22)
        savegen.set_levels(st, 'rec', 0)
        self.assertEqual((st.data, st.notes), ({}, []))


class BoundaryTest(unittest.TestCase):
    """boundary_values."""

    def test_the_clock_always(self):
        g = game()
        st = savegen.build_state(g, 2)
        savegen.boundary_values(g, st)
        self.assertEqual((st.data, st.data_or), ({K.CLOCK_HOLD: ('u8', 0)}, {}))

    def test_tip_and_play_style_after_chapter_3(self):
        g = game()
        st = savegen.build_state(g, 3)
        st.data_or[K.TIP_SEEN + 7] = 2           # bits already there stay
        savegen.boundary_values(g, st)
        self.assertEqual(st.data, {K.CLOCK_HOLD: ('u8', 0), K.PLAY_STYLE: ('u8', 1)})
        self.assertEqual(st.data_or, {K.TIP_SEEN + 7: 3})

    def test_the_consoles_decals(self):
        g = game()
        st = savegen.build_state(g, 2)
        for story, owned in (K.CONSOLE_DECALS_STORY - 1, 0), (K.CONSOLE_DECALS_STORY, 14):
            st.story = story
            savegen.boundary_values(g, st)
            self.assertEqual(sum(o - K.DECALS in range(4 * 19, 4 * 33, 4) and v == ('u32', 1) for o, v in st.data.items()), owned)

    def test_all_tips_seen(self):
        g = game()
        st = savegen.build_state(g, 1)
        st.data_or[K.TIP_SEEN + 7] = 2
        savegen.all_tips_seen(g, st)
        self.assertEqual(st.data_or, {K.TIP_SEEN + 7: 3})
        self.assertIn('all 1 tutorial tips marked seen', st.notes[-1])


class LinesTest(unittest.TestCase):
    """State.lines."""

    def test_order_and_format(self):
        st = savegen.State(game())
        st.story = 1234
        st.flags = {(1, 5): 1, (2, 3): 2, (1, 2): 1}
        st.data = {0x20: ('u8', 1), 0x10: ('u16', 7)}
        st.data_or = {0x30: 4}
        st.accept = [9, 3]
        self.assertEqual(st.lines(), [
            '# written by tools/savegen/savegen.py', 'scenario=1234', 'accept=9', 'accept=3',
            'flag:1:2=1', 'flag:1:5=1', 'flag:2:3=2', 'data:10:u16=7', 'data:20:u8=1', 'data:30:u8|=4'])


class TempCase(unittest.TestCase):
    """A fresh folder per test."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)

    def quiet(self, *args):
        """savegen.main(args) with stderr (the one-line summary, argparse's complaints) and stdout swallowed."""
        with contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
            savegen.main(list(args))


class CommandLineTest(TempCase):
    """savegen.main, mostly on --bdat."""

    def setUp(self):
        super().setUp()
        self.bdat = self.dir / 'common.bdat'
        self.bdat.write_bytes(F.bdat_bytes(F.spec()))

    def run_state(self, *args):
        out, rep = self.dir / 'o.txt', self.dir / 'r.json'
        self.quiet('--bdat', str(self.bdat), 'state', *args, '--out', str(out), '--report', str(rep))
        return out.read_text().split('\n'), json.loads(rep.read_text())

    def test_after_3_writes_the_state_and_the_report(self):
        lines, rep = self.run_state('--after', '3')
        self.assertEqual(lines[:2], ['# written by tools/savegen/savegen.py', 'scenario=%d' % F.end_of(3)])
        self.assertIn('flag:2:109=2', lines)             # chapter 1, done
        self.assertIn('flag:2:126=0', lines)             # chapter 4, not taken
        self.assertIn('accept=20', lines)                # chapter 3 in the log
        self.assertEqual(lines[-1], '')
        self.assertEqual(set(rep), {'after', 'point', 'mission', 'story', 'level', 'fields', 'data', 'grants', 'expect',
                                    'missions_done', 'flags', 'bypassed', 'notes'})
        self.assertEqual((rep['after'], rep['story']), ('3', F.end_of(3)))
        self.assertEqual(rep['level'], 18)               # chapter 4's recommended level, written to Cross
        self.assertEqual(rep['missions_done'], {'1': 'prologue', '9': 'chapter 1', '15': 'chapter 2',
                                                '20': 'chapter 3'})
        self.assertEqual(rep['flags'], len([l for l in lines if l.startswith('flag:')]))
        self.assertEqual(rep['data'][format(K.CLOCK_HOLD, 'x')], ['u8', 0])
        self.assertEqual((rep['bypassed'], rep['grants']), ([], []))

    def test_no_chapter_is_refused(self):
        with self.assertRaises(SystemExit) as e:
            self.quiet('--bdat', str(self.bdat), 'state', '--out', str(self.dir / 'o.txt'))
        self.assertIn('--after', str(e.exception))
        self.assertFalse((self.dir / 'o.txt').exists())

    def test_an_unknown_recipe_key_is_refused(self):
        rec = self.dir / 'r.json'
        rec.write_text(json.dumps({'after': 3, 'nope': 1}))
        with self.assertRaises(SystemExit) as e:
            self.quiet('--bdat', str(self.bdat), 'state', '--recipe', str(rec))
        self.assertIn('nope', str(e.exception))

    def test_a_recipe_fills_what_the_command_line_leaves(self):
        rec = self.dir / 'recipe.json'
        rec.write_text(json.dumps({'after': 2, 'members': ['11']}))
        lines, rep = self.run_state('--recipe', str(rec))
        self.assertEqual((rep['after'], rep['story']), ('2', F.end_of(2)))
        self.assertIn('flag:1:2011=1', lines)            # Elma's recruit flag
        self.assertNotIn('flag:1:2012=1', lines)

    def test_a_game_folder_gives_the_same_state(self):
        folder = F.fake_game(self.dir / 'game', F.spec())
        a, b = self.dir / 'a.txt', self.dir / 'b.txt'
        self.quiet('--game', folder, 'state', '--after', '5', '--out', str(a))
        self.quiet('--bdat', str(self.bdat), 'state', '--after', '5', '--out', str(b))
        self.assertEqual(a.read_bytes(), b.read_bytes())
        self.assertNotIn(b'\r', a.read_bytes())           # the same bytes on every system


class DidYouMeanTest(TempCase):
    """Names that do not match give one line on stderr with the closest names, and exit code 2."""

    def test_close_finds_the_nearest_names_in_their_own_spelling(self):
        self.assertEqual(didyoumean.close('lyn', ['Lin', 'Elma', 'Lao']), ['Lin'])
        self.assertEqual(didyoumean.close('zzzz', ['Lin', 'Elma']), [])

    def test_unknown_prints_one_line_and_exits_2(self):
        err = io.StringIO()
        with contextlib.redirect_stderr(err), self.assertRaises(SystemExit) as e:
            didyoumean.unknown('member', 'Lyn', ['Lin', 'Elma'])
        self.assertEqual(e.exception.code, 2)
        self.assertEqual(err.getvalue(), "savegen: no member named 'Lyn' (did you mean: Lin?)\n")

    def test_unknown_lists_the_choices_when_nothing_is_close(self):
        err = io.StringIO()
        with contextlib.redirect_stderr(err), self.assertRaises(SystemExit):
            didyoumean.unknown('zone', 'qqqq', ['primordia', 'noctilum'], 'or a zone number')
        self.assertEqual(err.getvalue(), "savegen: no zone named 'qqqq' (known: noctilum, primordia; or a zone number)\n")

    def test_an_unknown_member_on_the_command_line_exits_2(self):
        bdat = self.dir / 'common.bdat'
        bdat.write_bytes(F.bdat_bytes(F.spec()))
        err = io.StringIO()
        with contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()), self.assertRaises(SystemExit) as e:
            savegen.main(['--bdat', str(bdat), 'state', '--after', '3', '--members', 'Lyn', '--out', str(self.dir / 'o.txt')])
        self.assertEqual(e.exception.code, 2)
        self.assertIn("no member named 'Lyn' (did you mean: Lin", err.getvalue())

    def test_an_unknown_recipe_key_names_the_close_key(self):
        rec = self.dir / 'r.json'
        rec.write_text(json.dumps({'after': 3, 'memebrs': ['Lin']}))
        err = io.StringIO()
        with contextlib.redirect_stderr(err), self.assertRaises(SystemExit) as e:
            savegen.apply_recipe(savegen.build_parser().parse_args(['--bdat', 'x', 'state']), json.loads(rec.read_text()))
        self.assertEqual(e.exception.code, 2)
        self.assertIn("'memebrs' (did you mean: members", err.getvalue())

    def test_a_missing_recipe_file_names_the_close_recipes(self):
        err = io.StringIO()
        with contextlib.redirect_stderr(err), self.assertRaises(SystemExit) as e:
            savegen.load_recipe(str(self.dir / 'after-ch5.json'))
        self.assertEqual(e.exception.code, 2)
        self.assertIn('no recipe file', err.getvalue())


class NextTest(unittest.TestCase):
    """What make_state adds after the chapters: the next chapter's missions, and a mission still open at the end."""

    def state(self, sp, *args):
        return savegen.make_state(game(sp), savegen.build_parser().parse_args(['--bdat', 'x', 'state', *args]))

    def test_the_next_chapters_missions_are_done_unless_off(self):
        sp = F.spec()
        F.quest_cond(sp, 1, (500, 2, 2))
        F.cond(sp, 103, (2, 1), (1, 104))                # chapter 4's hex needs mission 500
        self.assertEqual(self.state(sp, '--after', '3').done[500], 'chapter 4 opens')
        self.assertNotIn(500, self.state(sp, '--after', '3', '--next', 'off').done)

    def test_a_mission_still_open_at_a_chapter_end_is_at_its_first_step(self):
        sp = F.spec()
        end, mid = next(iter(K.OPEN_AT_END.items()))
        F.put(sp, 'FLD_ConditionList_Scenario', 1, S_FLG_MAX=end)        # chapter 1 ends there
        F.put(sp, 'FLD_questlist', mid, next_quest_a=mid + 1)
        F.put_cells(sp, 'FLD_questlist', mid + 1, {'prt_quest_id': mid, K.STEP_INDEX: 900})
        F.put_cells(sp, 'FLD_questlist', mid + 2, {'prt_quest_id': mid, K.STEP_INDEX: 901})
        st = self.state(sp, '--after', '1')
        self.assertEqual((st.flags[(2, 100 + mid)], st.flags[(2, 900)], st.flags[(2, 901)]), (1, 1, 0))
        self.assertIn(mid, st.accept)
        self.assertNotIn(mid, st.done)


class RulesTest(unittest.TestCase):
    """rules.MissionRules: a mission's route and what it leaves."""

    def rules(self):
        """Mission 700: step 701 leaves to 702 (a) or 703 (b); 702 and 703 end it."""
        sp = F.spec()
        cols, rows = sp['FLD_questlist']
        sp['FLD_questlist'] = (cols + [K.NEXT_B], rows)
        F.put(sp, 'FLD_questlist', 700, next_quest_a=701)
        for row, a, b in (701, 702, 703), (702, rules.END_DONE, 0), (703, rules.END_OTHER, 0):
            F.put_cells(sp, 'FLD_questlist', row, {'prt_quest_id': 700, K.STEP_INDEX: 100 + row, 'next_quest_a': a, K.NEXT_B: b})
        return game(sp)

    def test_the_choice_picks_the_exit_and_the_end(self):
        r = rules.MissionRules(self.rules())
        self.assertEqual(r.route(700), ([(701, 2), (702, 2)], 2))
        self.assertEqual(r.route(700, 'b'), ([(701, 3), (703, 2)], 3))

    def test_a_chosen_route_reaches_the_state(self):
        g = self.rules()
        st = savegen.build_state(g, 0, missions=['700:b'])
        rules.apply(st, rules.MissionRules(g))
        self.assertEqual([st.flags.get((2, 100 + n), 0) for n in (700, 701, 702, 703)], [3, 3, 0, 2])
        self.assertEqual([st.flags.get((1, K.TAKEN_BASE + n), 0) for n in (701, 702, 703)], [1, 0, 1])

    def test_choices_that_do_not_fit_the_route_are_refused(self):
        savegen.build_state(self.rules(), 0, missions=['700:b', '701:b'])      # 701 is a step of 700: the same choice
        for missions in ['700:a', '700:b'], ['700:ab'], ['700:b', '700'], ['700', '700:b']:
            with self.subTest(missions), contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                savegen.build_state(self.rules(), 0, missions=missions)


class GrantsTest(unittest.TestCase):
    """grants.apply: the XCX_DEV_GRANT lines, and the refusals."""

    TABLES = {'AMR_PcList': (['CC31335A'], {40: {'CC31335A': 2}}), 'ITM_PreciousList': (['A'], {103: {}}),
              'ITM_MaterialList': (['A'], {516: {}}), 'DEF_DlList': ([grants.DEF_FRAME], {51: {grants.DEF_FRAME: 7}}),
              'CHR_DlList': ([grants.CHR_LEVEL, grants.CHR_FUEL], {7: {grants.CHR_LEVEL: 30, grants.CHR_FUEL: 3000}})}

    def lines(self, **keys):
        st = savegen.State(None)
        grants.apply(st, F.tables(self.TABLES), {'elma': 11}, **keys)
        return st.grants

    def test_items_and_gear(self):
        self.assertEqual(self.lines(items=['material:516x10'], gear=['Elma:armor:40', 'bag:armor:40']),
                         ['item 26 516 10', 'item 2 40 1', 'equip 11 2 40', 'item 2 40 1'])

    def test_fuel_goes_up_to_what_the_runtime_takes(self):
        self.assertEqual(self.lines(fuel=grants.FUEL_MAX), ['fuel 999999936'])

    def test_a_skell_brings_the_license_and_fuel_stops_at_its_maximum(self):
        self.assertEqual(self.lines(skells=['license'], fuel=9999), ['item 29 103 1', 'skell 51', 'fuel 3000'])

    def test_an_equipped_piece_goes_to_its_slot(self):
        """The report's expected slot, by the equipment menu's order: 0xB0 + who * 0x7F8 + 0xC8 + slot * 0x34."""
        slots = {1: 3, 2: 2, 3: 4, 4: 5, 5: 6}                          # armor column -> slot
        for column, slot in slots.items():
            sp = {**self.TABLES, 'AMR_PcList': (['CC31335A'], {40: {'CC31335A': column}})}
            st = savegen.State(None)
            grants.apply(st, F.tables(sp), {}, gear=['11:armor:40'])
            self.assertEqual(st.expect['equip'][0]['offset'], 0xB0 + 11 * 0x7F8 + 0xC8 + slot * 0x34, column)

    def test_what_the_tables_do_not_have_is_refused(self):
        for keys in {'items': ['material:517']}, {'items': ['materiel:516']}, {'gear': ['Lin:armor:40']}, {'skells': ['52']}:
            with self.subTest(keys), contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                self.lines(**keys)


class RefusedTest(TempCase):
    """What can't be written ends in one line on stderr and exit code 2, and no file."""

    def setUp(self):
        super().setUp()
        self.bdat, self.out = self.dir / 'common.bdat', self.dir / 'o.txt'
        self.bdat.write_bytes(F.bdat_bytes(F.spec()))

    def refused(self, *args, recipe=None):
        if recipe is not None:
            (self.dir / 'rec.json').write_text(
                recipe if isinstance(recipe, str) else json.dumps(recipe), encoding='utf-8')
            args += '--recipe', str(self.dir / 'rec.json')
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stderr(err), contextlib.redirect_stdout(out), self.assertRaises(SystemExit) as e:
            savegen.main(['--bdat', str(self.bdat), 'state', '--out', str(self.out), *args])
        self.assertEqual(e.exception.code, 2)
        self.assertRegex(err.getvalue(), r'\Asavegen: [^\n]+\n\Z')
        self.assertLessEqual({p.name for p in self.dir.iterdir()}, {'common.bdat', 'rec.json', 'folder'})
        return err.getvalue()

    def test_values_on_the_command_line(self):
        for args in (['--missions', '99999'], ['--missions', '0'], ['--missions=-5'], ['--missions', 'x'],
                     ['--missions', '700:c'], ['--missions', '700:'], ['--missions', '700:b'], ['--missions', '26'],
                     ['--members', '99'], ['--members', '0'], ['--level', '100'], ['--level', '0'], ['--level=-3'],
                     ['--level', 'max'], ['--affinity', '23=3'], ['--affinity', 'Elma'], ['--affinity', 'Elma=5.1'],
                     ['--affinity', 'Elma=nan'], ['--affinity', 'Elma=1,elma=2'], ['--party', '99'],
                     ['--party', 'Elma,11'], ['--party', 'Elma,Lin,Gwin,Doug'], ['--funds', '1e5'],
                     ['--funds', '100000000'], ['--tickets', '10000'], ['--division', '9'], ['--division', '0'],
                     ['--class', 'cross=0'], ['--class', '99=5'], ['--class', 'Lin=21'], ['--links', 'x'],
                     ['--items', '300:5'], ['--items', '5:40'], ['--items', 'key:104'], ['--items', 'key:103x0'],
                     ['--gear', 'cross:armor:x'], ['--fuel', '999999968'], ['--skell', '\u00b2'], ['--gear', '\u00b2:armor:40'],
                     ['--funds', '9' * 5000], ['--items', 'material:' + '9' * 5000],
                     ['--affinity', 'Lin=2,12=3'], ['--fuel', '\u0663'], ['--fuel', '0' * 600 + '1'], ['--skell', '52']):
            with self.subTest(args):
                self.refused('--after', '3', *args)
        for after in 'foo', '14', '-1', '13', '1_0':
            with self.subTest(after):
                self.refused('--after=' + after)

    def test_recipes(self):
        for r in ({'flight': 'false'}, {'all_tips': 1}, {'next': 'raedy'}, {'party': None}, {'level': True},
                  {'missions': [[1]]}, {'after': [3]}, {'funds': 5.0}, {'affinity': {'Elma': [1]}},
                  {'skell': ['license'], 'skells': ['license']}):
            with self.subTest(r):
                self.refused(recipe={'after': 3, **r})
        for text in '[3]', 'null', '{"after": 8, "after": 3}', '{', '[' * 100000:
            with self.subTest(text[:30]):
                self.refused(recipe=text)

    def test_output_files(self):
        out, folder = str(self.out), str(self.dir / 'folder')
        (self.dir / 'folder').mkdir()
        for args in (['--out', folder], ['--report', folder], ['--grant-out', folder],
                     ['--report', out], ['--grant-out', out], ['--report', out + '.grant.txt'],
                     ['--report', str(self.bdat)], ['--report', str(self.dir / 'none' / 'r.json')]):
            with self.subTest(args):
                self.refused('--after', '3', *args)

    def test_more_grants_than_the_runtime_takes(self):
        with mock.patch.object(savegen, 'DEV_GRANT_MAX', 1):
            self.assertIn('2 grants', self.refused('--after', '7', '--skell', 'license'))

    def test_more_settings_than_the_runtime_takes(self):
        with mock.patch.object(savegen, 'DEV_STATE_MAX', 5):
            self.assertIn('dev state settings', self.refused('--after', '7'))

    def test_files_that_are_not_the_games(self):
        good = self.bdat.read_bytes()
        for data in b'', b'x' * 100, good[:-1]:
            with self.subTest(data[:4]):
                self.bdat.write_bytes(data)
                self.assertIn('2.0.0', self.refused('--after', '3'))
        self.bdat.unlink()
        self.refused('--after', '3')

    def test_a_damaged_table_is_refused(self):
        b = F.bdat_bytes({'T': (['A'], {1: {'A': 1}, 2: {'A': 2}})})
        t = struct.unpack_from('<I', b, 16)[0]
        for rows, length in (1 << 20, 4), (2, 0), (2, 3):
            bad = bytearray(b)
            struct.pack_into('<I', bad, t + 12, rows)
            struct.pack_into('<I', bad, t + 40 - 4, length)
            with self.subTest((rows, length)), contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                gamefiles.Tables(data=bytes(bad)).rows('T')


class WrittenFilesTest(TempCase):
    """What savegen.main writes, and which of the command line and the recipe it takes."""

    def setUp(self):
        super().setUp()
        self.bdat, self.out = self.dir / 'common.bdat', self.dir / 'o.txt'
        self.bdat.write_bytes(F.bdat_bytes(F.spec()))
        self.grant = self.dir / 'o.txt.grant.txt'

    def state(self, *args, recipe=None):
        if recipe is not None:
            (self.dir / 'rec.json').write_text(json.dumps(recipe), encoding='utf-8-sig')      # as Notepad may save it
            args += '--recipe', str(self.dir / 'rec.json')
        self.quiet('--bdat', str(self.bdat), 'state', *args, '--out', str(self.out))
        return self.out.read_text().splitlines()

    def test_a_grant_file_only_while_there_are_grants(self):
        self.state('--after', '7', '--skells', 'license')
        self.assertEqual(self.grant.read_text().splitlines(), [savegen.HEADER, 'item 29 103 1', 'skell 51'])
        self.state('--after', '3')
        self.assertFalse(self.grant.exists())

    def test_a_file_that_is_no_grant_file_of_the_tool_stays(self):
        state = '\n'.join(self.state('--after', '3'))
        self.out.unlink()
        for text in 'item 26 1 1\n', state, state.replace('\n', '\n# mine\n', 1), savegen.HEADER + '\nitem 26 1 1\nmine\n':
            for args in ['--after', '3'], ['--after', '7', '--skells', 'license']:
                with self.subTest((text[:9], args)):
                    self.grant.write_text(text)
                    with self.assertRaises(SystemExit):
                        self.state(*args)
                    self.assertEqual(self.grant.read_text(), text)
                    self.assertFalse(self.out.exists())

    def test_an_empty_grant_file_is_written_over(self):
        self.grant.write_text('')
        self.state('--after', '7', '--skells', 'license')
        self.assertEqual(self.grant.read_text().splitlines()[0], savegen.HEADER)

    def test_a_grant_file_that_cannot_be_read(self):
        self.grant.write_text('')
        with mock.patch.object(Path, 'read_text', side_effect=PermissionError('locked')), self.assertRaises(SystemExit) as e:
            self.state('--after', '3')
        self.assertIn('locked', str(e.exception))
        self.assertFalse(self.out.exists())

    def test_a_failed_write_names_the_files_already_written(self):
        write = savegen.write_out

        def full(path, text):
            if path == str(self.out):
                raise OSError('disk full')
            write(path, text)
        with mock.patch.object(savegen, 'write_out', full), self.assertRaises(SystemExit) as e:
            self.state('--after', '7', '--skells', 'license')
        self.assertIn('disk full (already written: %s)' % self.grant, str(e.exception))

    def test_a_null_output_with_grants_writes_no_file(self):
        before = set(Path().iterdir())
        with mock.patch.object(savegen, 'write_out') as write:
            self.quiet('--bdat', str(self.bdat), 'state', '--after', '7', '--skells', 'license', '--out', os.devnull)
        self.assertEqual([c.args[0] for c in write.call_args_list], [os.devnull])
        self.assertEqual(set(Path().iterdir()), before)

    def test_a_null_output_with_a_report(self):
        rep = self.dir / 'r.json'
        self.quiet('--bdat', str(self.bdat), 'state', '--after', '3', '--out', os.devnull, '--report', str(rep))
        self.assertEqual(json.loads(rep.read_text())['after'], '3')

    def test_a_printed_state_has_the_grants_as_comments(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
            savegen.main(['--bdat', str(self.bdat), 'state', '--after', '7', '--skell', 'license'])
        self.assertIn('# skell 51', out.getvalue().splitlines())
        self.assertRegex(out.getvalue(), r'\A(#.*\n|(scenario|accept|flag:\S+|data:\S+)=\d+\n)+\Z')

    def test_the_command_line_wins_even_with_a_default(self):
        level = 'data:%x:u16=' % (K.CHAR_NAME_BASE + K.CHAR_LEVEL)
        elma, flight = 'flag:1:2011=1', 'flag:1:%d=1' % K.FLIGHT_FLAG
        rec = {'after': 7, 'level': 40, 'members': ['all'], 'flight': True, 'skells': [51, 51]}
        lines = self.state(recipe=rec)
        self.assertTrue({level + '40', 'flag:1:2001=1', elma, flight} <= set(lines))
        self.assertEqual(self.grant.read_text().count('skell'), 2)
        lines = self.state('--level', 'rec', '--members', 'natural', '--no-flight', '--skell', 'license', recipe=rec)
        self.assertIn(level + '26', lines)
        self.assertIn(elma, lines)
        self.assertFalse({'flag:1:2001=1', flight} & set(lines))
        self.assertEqual(self.grant.read_text().count('skell'), 1)

    def test_next_on_the_command_line_wins(self):
        sp = F.spec()
        F.quest_cond(sp, 1, (500, 2, 2))
        F.cond(sp, 103, (2, 1), (1, 104))
        self.bdat.write_bytes(F.bdat_bytes(sp))
        self.assertNotIn('accept=500', self.state(recipe={'after': 3, 'next': 'off'}))
        self.assertIn('accept=500', self.state('--next', 'ready', recipe={'after': 3, 'next': 'off'}))


class StoryTest(unittest.TestCase):
    """The parts of a state that hang on single facts of the story."""

    def test_chapter_2s_own_end_is_not_used(self):
        sp = F.spec()
        F.put(sp, 'FLD_ConditionList_Scenario', 2, S_FLG_MAX=2007)
        self.assertEqual(savegen.build_state(game(sp), 2).story, 3002)

    def test_flight_brings_its_missions(self):
        flight, wings = savegen.build_state(game(), 9, flight=True), \
            make('--after', '9', '--missions', str(K.WINGS_MISSION))
        for st in flight, wings:
            self.assertEqual(st.flags[(1, K.FLIGHT_FLAG)], 1)
            self.assertLessEqual({K.LICENSE_MISSION, K.WINGS_MISSION, K.MODULE_MISSION, *K.LICENSE_PARTS}, set(st.done))
        self.assertNotIn((1, K.FLIGHT_FLAG), make('--after', '9').flags)

    def test_the_license_brings_its_skell(self):
        st = make('--after', '7', '--missions', str(K.LICENSE_MISSION))
        self.assertEqual(st.grants, ['item 29 103 1', 'skell 51'])
        self.assertEqual(make('--after', '7').grants, [])

    def test_all_four_mission_slots_of_a_condition_count(self):
        sp = F.spec()
        cols, rows = sp['FLD_ConditionList_Quest']
        cells = {c: v for n, slot in enumerate(K.QUEST_SLOTS) for c, v in zip(slot, (500 + n, 2, 2))}
        sp['FLD_ConditionList_Quest'] = ([c for slot in K.QUEST_SLOTS for c in slot], {1: cells})
        F.cond(sp, 103, (2, 1))
        self.assertLessEqual({500, 501, 502, 503}, set(savegen.build_state(game(sp), 4).done))

    def test_a_mission_without_a_state_or_of_a_later_chapter_is_refused(self):
        sp = F.spec()
        F.put_cells(sp, 'FLD_questlist', 700, {K.MISSION_INDEX: 0})
        F.put_cells(sp, 'FLD_questlist', 701, {K.MISSION_INDEX: 100 + K.CHAPTER_ROWS[12]})      # chapter 12's state
        for mid in 700, 701:
            with self.subTest(mid), contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                savegen.build_state(game(sp), 8, missions=[mid])
        self.assertIn(701, savegen.build_state(game(sp), 12, missions=[701]).done)

    def test_a_required_mission_the_tables_lack_is_reported(self):
        sp = F.spec()
        F.quest_cond(sp, 1, (9999, 2, 2))
        F.cond(sp, 103, (2, 1))
        self.assertEqual(savegen.build_state(game(sp), 4).bypassed, [('chapter 4', 'mission 9999 (not in the tables)')])


def make(*args, sp=None):
    """make_state for a `state` command line."""
    return savegen.make_state(game(sp), savegen.build_parser().parse_args(['--bdat', 'x', 'state', *args]))


class FieldsTest(unittest.TestCase):
    """fields.apply: each key's offset, width and value, as the 2.0.0 game keeps them (main+0x1DC1408)."""

    def spec(self):
        sp = F.spec()
        cls = [*fields.PROMOTIONS, 'MaxLevel']       # 1 opens 2 and 3, 3 opens 4
        sp['CHR_ClassInfo'] = (cls, {1: {'promotion_A': 2, 'promotion_B': 3, 'MaxLevel': 10}, 2: {'MaxLevel': 10},
                                     3: {'promotion_C': 4, 'MaxLevel': 15}, 4: {'MaxLevel': 20}, 5: {'MaxLevel': 10}})
        learn = [*classes.LEARN_ARTS, *classes.LEARN_SKILLS]
        for n in (1, 2, 3, 4, 28):
            sp['CHR_Class%02dGrowth' % n] = (learn, {r: {} for r in range(1, 21)})
        sp['DEF_PcList'] = (list(classes.START_ARTS.values()), {12: {}})
        sp['npc_relatelist'] = (['flagname'], {1: {'flagname': 900}, 2: {'flagname': 901}})
        return sp

    def data(self, *args):
        """What the options add to the data of the plain state."""
        plain, st = make('--after', '1', sp=self.spec()), make('--after', '1', *args, sp=self.spec())
        return {k: v for k, v in st.data.items() if plain.data.get(k) != v}, st

    def test_amounts_and_division(self):
        self.assertEqual(self.data('--funds', '5', '--miranium', '6', '--tickets', '7', '--division', '8')[0],
                         {0x1B5CC: ('u32', 5), 0x1B5D0: ('u32', 6), 0x1B5D4: ('u32', 7), 0x79ACC: ('u8', 8)})

    def test_affinity_writes_the_points_and_the_level(self):
        lin = 0xF8 + 12 * 0x7F8
        self.assertEqual(self.data('--affinity', 'Lin=2.5')[0], {lin + 0x7B0: ('u16', 7 * 25), lin + 0x7B2: ('u8', 25)})

    def test_a_recruit_has_the_roster_state_of_a_join(self):
        st = make('--after', '1')                     # Elma and Lin
        at = {pc: st.data.get(0xF8 + pc * 0x7F8 + 0x7F4) for pc in range(23)}
        self.assertEqual({pc: v for pc, v in at.items() if v}, {11: ('u8', 6), 12: ('u8', 6)})

    def test_party_slots(self):
        p = 0x1B5DC
        self.assertEqual(self.data('--party', 'Elma,12')[0], {
            p: ('u16', 1), p + 4: ('u32', 5), p + 8: ('u16', 0x0B02), p + 12: ('u32', 10),
            p + 16: ('u16', 0x0C02), p + 20: ('u32', 10), p + 24: ('u32', 0), p + 28: ('u32', 0)})
        self.assertEqual(self.data('--party', 'solo')[0][p + 8], ('u32', 0))

    def test_crosss_class_masters_the_ones_before_it(self):
        d, row = self.data('--class', 'cross=4,cross_rank=6')[0], lambda k: 0x1B38C + (k - 1) * 0x24
        self.assertEqual({k: d.get(row(k)) for k in range(1, 6)},
                         {1: ('u16', 10), 2: ('u16', 1), 3: ('u16', 15), 4: ('u16', 6), 5: None})
        self.assertEqual([d[0xF8 + o] for o in (0x2F0, 0x2F4, 0x2F6)], [('u32', 4), ('u16', 6), ('u16', 0)])

    def test_a_class_nobody_reaches_or_a_rank_past_its_top_is_refused(self):
        for v in 'cross=5', 'cross=17', 'cross=4,cross_rank=21', 'Lin=2,12=3':
            with self.subTest(v), contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                self.data('--class', v)

    def test_a_members_rank_starts_without_exp(self):
        d, lin = self.data('--class', 'Lin=5')[0], 0xF8 + 12 * 0x7F8
        self.assertEqual((d[lin + 0x2F4], d[lin + 0x2F6]), (('u16', 5), ('u16', 0)))

    def test_links(self):
        self.assertEqual({k: v for k, v in self.data('--links', '2')[1].flags.items() if k[0] == 4}, {(4, 901): 1})
        self.assertEqual({k: v for k, v in self.data('--links', 'all')[1].flags.items() if k[0] == 4},
                         {(4, 900): 1, (4, 901): 1})


class ObjectivesTest(unittest.TestCase):
    """rules.MissionRules: objectives, kill counters and check flags of a finished mission."""

    def leaves(self, choices='', objective=(), **task):
        """The non-zero values mission 700 leaves: step 701 has task row 5, with two exits that both end the mission."""
        sp = F.spec()
        cols, rows = sp['FLD_questlist']
        sp['FLD_questlist'] = (cols + [K.NEXT_B, K.TASK_ID, rules.CLEAR, rules.ARRIVAL, rules.WAIT], rows)
        F.put(sp, 'FLD_questlist', 700, next_quest_a=701, **{rules.CLEAR: 41, rules.ARRIVAL: 42})
        F.put_cells(sp, 'FLD_questlist', 701, {
            'prt_quest_id': 700, K.STEP_INDEX: 801, 'next_quest_a': rules.END_DONE, K.NEXT_B: rules.END_OTHER,
            K.TASK_ID: 5, rules.WAIT: 43})
        (ty, target), (ty2, _), _ = rules.OBJECTIVES
        sp['FLD_QuestTask'] = ([c for o in rules.OBJECTIVES for c in o] + [*rules.EXIT_B, rules.ANY],
                               {5: {ty: rules.FIGHT, target: 8, ty2: 1, **dict(objective), **task}})
        sp['FLD_QuestSuppress'] = ([rules.FIGHT_COUNT, rules.FIGHT_COUNTER],
                                   {8: {rules.FIGHT_COUNT: 6, rules.FIGHT_COUNTER: 77}})
        g = game(sp)
        return {k: v for k, v in rules.MissionRules(g).finished(700, choices).items() if v}

    BASE = {(1, K.TAKEN_BASE + 701): 1, (1, 43): 1}
    DONE = {(2, 800): 2, (2, 801): 2, (1, 41): 1, (1, 42): 1, **BASE}
    MET = [(1, rules.OBJECTIVE_BASE + 15 + k) for k in range(3)]

    def test_every_objective_its_counter_and_the_check_flags(self):
        self.assertEqual(self.leaves(), {**self.DONE, self.MET[0]: 1, self.MET[1]: 1, (8, 77): 6})

    def test_any_needs_the_first_only(self):
        self.assertEqual(self.leaves(objective=[(rules.ANY, 1)]), {**self.DONE, self.MET[0]: 1, (8, 77): 6})

    def test_an_objective_of_the_other_exit_is_not_met(self):
        second = [(rules.EXIT_B[1], 1)]
        self.assertEqual(self.leaves(objective=second), {**self.DONE, self.MET[0]: 1, (8, 77): 6})
        self.assertEqual(self.leaves('b', objective=second),
                         {(2, 800): 3, (2, 801): 3, **self.BASE, self.MET[1]: 1})     # no check flags at 3

    def test_two_steps_with_one_counter_keep_the_higher_count(self):
        out = {(8, 77): 6, (2, 1): 3}
        rules.merge(out, {(8, 77): 2, (2, 1): 2})
        self.assertEqual(out, {(8, 77): 6, (2, 1): 2})


class RecipeFilesTest(unittest.TestCase):
    def test_every_recipe_is_accepted_and_named_like_its_file(self):
        found = sorted((ROOT / 'tools' / 'savegen' / 'recipes').glob('*.json'))
        self.assertTrue(found)
        for p in found:
            with self.subTest(p.stem):
                r = savegen.load_recipe(str(p))
                savegen.apply_recipe(savegen.build_parser().parse_args(['--bdat', 'x', 'state']), r)
                self.assertEqual(r['name'], p.stem)


class VersionGuardTest(unittest.TestCase):
    """gamefiles.Archive reads the 2.0.0 game only."""

    def game(self, arh):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        romfs = Path(d.name) / 'romfs'
        romfs.mkdir()
        (romfs / 'romfs.bin').write_bytes(arh)
        (romfs / 'index.json').write_text(json.dumps({'files': [
            {'path': '/sts.arh', 'offset': 0, 'size': len(arh)}, {'path': '/sts.ard', 'offset': len(arh), 'size': 0}]}))
        return d.name

    def test_another_version_is_refused(self):
        with self.assertRaises(SystemExit) as e:
            gamefiles.Archive(self.game(struct.pack('<4sIII', b'arh', 0, 16, 0)))
        self.assertIn('not the 2.0.0 game', str(e.exception))

    def test_the_pinned_index_is_read(self):
        arh = struct.pack('<4sIII', b'arh', 1, 16, 0) + struct.pack('<QII', 7, 5, 9)
        with mock.patch.object(gamefiles, 'STS_ARH_SHA256', {hashlib.sha256(arh).hexdigest()}):
            self.assertEqual(gamefiles.Archive(self.game(arh)).files, {7: (0, 5, 9)})


if __name__ == '__main__':
    unittest.main()
