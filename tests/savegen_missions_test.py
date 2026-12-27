"""A mission in progress (tools/savegen/missions.py, sbv2dis.py) on made-up tables, names and scripts.

The mission of most tests is 700, offered from story 3000 once mission 800 is done. Its steps:

    701 go -> 702 fight 5 of enemy 41, or collect 3 of item 26:9 -> 703 talk to npc 61, the branch
        a: 704 condition 900 (mission 810 done) -> 705 talk to npc 62 -> end
        b: 706 fight 2 of enemy 42 -> 705
"""
import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / 'tools' / 'savegen'))
import savegen_fixture as F  # noqa: E402
import sb_fixture  # noqa: E402
from bdat_fixture import Table, write_file  # noqa: E402
import gameconst as K  # noqa: E402
import missions as M  # noqa: E402
import rules  # noqa: E402
import savegen  # noqa: E402
import sbv2dis  # noqa: E402

sys.path.append(str(HERE.parent))
from installer import ini as setup_ini  # noqa: E402

NAMES = {700: 'The Lost Kettle', 710: 'Lost Kettles', 720: 'A Bridge Too Many',
         800: "Old Tom's Request", 810: 'T\u00e9 \u8336'}
SCRIPT = 'script/jp/qevab1203.sb'
OPEN_STORY, OPEN = next(iter(K.OPEN_AT_END.items()))
STATE = 100         # savegen_fixture: a row's state index is 100 + row


def spec():
    sp = F.spec()
    columns, quest = sp['FLD_questlist']
    columns += [M.NAME_COL, M.OFFER_COL, M.CLIENT_COL, K.NEXT_B, K.TASK_ID, K.LABEL, rules.ARRIVAL, rules.WAIT]
    for mid in NAMES:
        quest[mid].update({'category': 2, M.NAME_COL: mid})

    def step(row, mission, a, b=0, task=0, **more):
        quest[row] = {'prt_quest_id': mission, K.STEP_INDEX: STATE + row, 'next_quest_a': a, K.NEXT_B: b,
                      K.TASK_ID: task, K.LABEL: 'ab12_%d' % row, **more}
    quest[700].update({'next_quest_a': 701, K.REC_LEVEL: 33, M.OFFER_COL: 700, M.CLIENT_COL: 60, rules.ARRIVAL: 3001})
    step(701, 700, 702, task=1, **{rules.WAIT: 3002})
    step(702, 700, 703, task=2)
    step(703, 700, 704, 706, task=3)
    step(704, 700, 705, task=4)
    step(705, 700, 10000, task=5)
    step(706, 700, 705, task=6)
    quest[710].update({'next_quest_a': 711})
    quest[OPEN].update({'next_quest_a': 2401, 'GameCondition': 720, M.NAME_COL: 0})
    step(2401, OPEN, 2402, task=1)
    step(2402, OPEN, 10000, task=1)
    F.cond(sp, 720, (1, 720))
    sp['FLD_ConditionList_Scenario'][1][1]['S_FLG_MAX'] = OPEN_STORY            # chapter 1 ends there
    sp['FLD_ConditionList_Scenario'][1][721] = {'S_FLG_MIN': 4500}
    sp['FLD_ConditionList_Scenario'][1][720] = {'S_FLG_MIN': OPEN_STORY, 'S_FLG_MAX': OPEN_STORY}
    step(711, 710, 10000, task=1)
    F.cond(sp, 700, (1, 104), (2, 700))                 # from 3000, mission 800 done
    F.quest_cond(sp, 700, (800, 2, 2))
    F.cond(sp, 900, (2, 900))
    F.quest_cond(sp, 900, (810, 2, 2))
    F.cond(sp, 710, (1, 721), (2, 710))                 # 710 has no offer of its own: the giver's conditions
    F.quest_cond(sp, 710, (710, 0, 0))
    F.cond(sp, 711, (1, 102), (2, 710))
    ob = M.OBJ_COLS

    def task(*objectives):
        r = {}
        for cols, values in zip(ob, objectives):
            r.update(zip(cols, values))
        return r
    any_of = task((2, 41, 0, 0, 0), (3, 30, 0, 0, 0))
    any_of[rules.ANY] = 1
    sp['FLD_QuestTask'] = ([c for o in ob for c in o] + [rules.ANY, *rules.EXIT_B], {
        1: task((1, 0, 5, 0, 0)), 2: any_of, 3: task((1, 0, 6, 1, 61)), 4: task((17, 900, 0, 0, 0)),
        5: task((1, 0, 0, 1, 62)), 6: task((2, 42, 0, 0, 0))})
    sp['FLD_QuestSuppress'] = ([M.ENEMY, rules.FIGHT_COUNT, rules.FIGHT_COUNTER], {
        41: {M.ENEMY: 41, rules.FIGHT_COUNT: 5, rules.FIGHT_COUNTER: 11},
        42: {M.ENEMY: 42, rules.FIGHT_COUNT: 2, rules.FIGHT_COUNTER: 12}})
    sp['FLD_QuestCollect'] = ([M.ITEM_TYPE, M.ITEM, M.ITEM_COUNT], {
        30: {M.ITEM_TYPE: 26, M.ITEM: 9, M.ITEM_COUNT: 3}, 31: {M.ITEM_TYPE: 31, M.ITEM: 77},
        32: {M.ITEM_TYPE: 26, M.ITEM: 8, M.ITEM_COUNT: 4}, 33: {M.ITEM_TYPE: 26, M.ITEM: 8, M.ITEM_COUNT: 2}})
    sp['FLD_TargetList'] = (['posX1', 'posY1', 'posZ1', 'rad1', 'zone1'], {
        5: {'posX1': 10, 'posY1': 20, 'posZ1': 30, 'rad1': 4, 'zone1': 2},
        6: {'posX1': 11, 'posY1': 21, 'posZ1': 31, 'rad1': 5, 'zone1': 99}})
    return sp


def text(names):
    top = max(names)
    rows = [(names.get(i, '').encode(),) for i in range(1, top + 1)]
    return write_file([Table(int(M.QUEST_TEXT, 16), [(int(M.TEXT_COL, 16), 7)], rows, base=1)])


def objective(task, slot):
    return 'flag:1:%d' % (rules.OBJECTIVE_BASE + 3 * task + slot)


class MissionCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.dir = Path(tmp.name)
        pages = [[('QUEST', 703, 1), ('TRANS', 31, 0), ('ITM_PRECIOUS', 5, 1)],         # the page that needs items
                 [('QUEST', 703, 1), ('TRANS', 32, 0)], [('QUEST', 703, 1), ('TRANS', 33, 0)],  # the same item, 4 and 2
                 [('QUEST', 703, 1), ('ITM_PRECIOUS', 6, 0)],                           # plays without the item
                 [('QUEST', 702, 1), ('ITM_PRECIOUS', 8, 1)]]                           # another step's page
        cls.folder = F.fake_game(cls.dir / 'game', spec(), {
            'bdat/us/common_ms.bdat': text(NAMES), 'bdat/ge/common_ms.bdat': text({700: 'Der Kessel'}),
            SCRIPT: sb_fixture.script(pages)})
        cls.game = savegen.Game(savegen.Tables(cls.folder))
        cls.ms = M.Missions(cls.game, cls.folder)

    def command(self, *args):
        """(exit code, stdout, stderr) of savegen.main on the made-up game."""
        out, err, code = io.StringIO(), io.StringIO(), 0
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            try:
                savegen.main(['--game', self.folder, *args])
            except SystemExit as e:
                code = e.code
        return code, out.getvalue(), err.getvalue()

    def state(self, *args):
        """({setting: value}, accepted missions, grant lines, report) of a `state --mission` command."""
        with tempfile.TemporaryDirectory() as d:
            o, r = Path(d) / 'o.txt', Path(d) / 'r.json'
            code, _, err = self.command('state', '--mission', *args, '--out', str(o), '--report', str(r))
            self.assertEqual(code, 0, err)
            lines = o.read_text().split('\n')
            values = dict(x.split('=') for x in lines if '=' in x and not x.startswith('accept='))
            grants = Path(str(o) + '.grant.txt')
            return (values, [int(x[7:]) for x in lines if x.startswith('accept=')],
                    [x for x in grants.read_text().split('\n') if x.startswith('item')] if grants.exists() else [],
                    json.loads(r.read_text()))

    def refused(self, *args):
        code, out, err = self.command('state', *args)
        self.assertEqual((code, out), (2, ''), err)
        return err


class NameTest(MissionCase):
    def test_an_id_a_step_and_a_name(self):
        for query in ('700', '703', 'the lost kettle', 'Lost Kettle', '  700 '):
            self.assertEqual(self.ms.resolve(query), 700, query)
        self.assertEqual(self.ms.resolve('old tom\u2019s request'), 800)
        self.assertEqual(self.ms.resolve('brige too many'), 720)

    def test_two_close_names_are_not_guessed_between(self):
        c = self.ms.candidates('lost kettel')
        self.assertGreaterEqual(c[0][0], 0.8)
        self.assertIn('is not clear', self.refused('--mission', 'lost kettel'))

    def test_what_is_not_clear_lists_the_closest(self):
        err = self.refused('--mission', 'kettle')
        self.assertIn('is not clear', err)
        self.assertIn('700', err)
        self.assertIn('710', err)
        self.assertIn('no mission 9999', self.refused('--mission', '9999'))
        self.assertIn('nothing close', self.refused('--mission', 'zzzz'))

    def test_the_language(self):
        self.assertEqual(M.Missions(self.game, self.folder, 'de').name(700), 'Der Kessel')
        self.assertIn('did you mean', self.refused('--mission', 'x', '--lang', 'e'))
        self.assertIn("no mission names in language folder 'fr'", self.refused('--mission', 'x', '--lang', 'fr'))

    def test_the_language_of_xcx_ini(self):
        for ini, folder in (('[game]\nlang = de\n', 'ge'), ('lang=ja', 'jp'), ('\ufeffLANG = ja\n', 'jp'), ('', 'us'),
                            ('XCX_LANG = "zh-Hant"\n', 'tw'), ('lang = fr-CA\n', 'fr'), ('lang = xx\n', 'us'),
                            ('# lang = de\nmenu_lang = fr\n', 'us'), ('lang = de\nlang =\n', 'ge')):
            with tempfile.TemporaryDirectory() as d:
                (Path(d) / 'xcx.ini').write_text(ini, encoding='utf-8')
                self.assertEqual(M.text_dir(d), folder, ini)
        self.assertEqual(M.text_dir(self.dir), 'us')
        self.assertEqual([M.text_dir(self.dir, x) for x in ('ZH-Hant', 'en-US', 'es-419')], ['tw', 'us', 'sp'])

    def test_the_language_setup_writes(self):
        with tempfile.TemporaryDirectory() as d:
            setup_ini.write(d, 'ja', HERE.parent / 'xcx.ini.example')
            self.assertEqual(M.text_dir(d), 'jp')


class OfferTest(MissionCase):
    def test_the_offer_column_and_the_givers_conditions(self):
        self.assertEqual(self.ms.offer(700), [700])
        self.assertEqual(self.ms.offer(710), [710])         # the giver's condition with the highest story
        self.assertEqual(self.ms.story_range([700])[0], 3000)

    def test_the_story_and_what_the_offer_asks_for(self):
        values, accepted, _, rep = self.state('700')
        self.assertEqual((rep['after'], values['scenario']), ('3', str(F.end_of(3))))
        self.assertEqual(values['flag:2:900'], '2')         # mission 800, done
        self.assertEqual(accepted[-1], 700)
        self.assertIn(800, accepted)

    def test_after_moves_the_story(self):
        values, _, _, rep = self.state('700', '--after', '5')
        self.assertEqual((rep['after'], values['scenario']), ('5', str(F.end_of(5))))


class ProgressTest(MissionCase):
    def test_the_first_step(self):
        values, _, grants, rep = self.state('700')
        self.assertEqual([values['flag:2:%d' % (STATE + r)] for r in (700, 701, 702, 703)], ['1', '1', '0', '0'])
        self.assertEqual([values['flag:1:%d' % (K.TAKEN_BASE + r)] for r in (700, 701)], ['1', '1'])
        self.assertNotIn('flag:1:%d' % (K.TAKEN_BASE + 702), values)
        self.assertEqual(values['flag:1:3001'], '1')        # the arrival flag
        self.assertNotIn('flag:1:3002', values)             # step 701's waitComp: not left yet
        self.assertEqual(grants, [])
        self.assertEqual(rep['mission']['step_row'], 701)
        self.assertEqual(rep['mission']['place'],
                         {'zone': 2, 'map': 'Primordia', 'pos': [10, 20, 30], 'radius': 4})

    def test_passed_steps_are_left_as_finished_ones(self):
        values, _, grants, rep = self.state('700', '--step', '3')
        self.assertEqual([values['flag:2:%d' % (STATE + r)] for r in (700, 701, 702, 703)], ['1', '2', '2', '1'])
        self.assertEqual([values['flag:1:%d' % (K.TAKEN_BASE + r)] for r in (700, 701, 702, 703)], ['1'] * 4)
        self.assertEqual(values['flag:1:3002'], '1')
        self.assertEqual(values[objective(2, 0)], '1')
        self.assertNotIn(objective(2, 1), values)           # one of the two is enough, and the rules take the first
        self.assertNotIn(objective(3, 0), values)           # the active step's own
        self.assertEqual(values['flag:8:11'], '5')
        self.assertEqual(rep['mission']['place']['map'], 'zone 99')

    def test_a_talk_gets_the_items_its_page_looks_for(self):
        _, _, grants, rep = self.state('700', '--step', '3')
        self.assertEqual(grants, ['item 31 77 1', 'item 29 5 1', 'item 26 8 4'])
        self.assertEqual([(x['type'], x['id'], x['count']) for x in rep['expect']['items']],
                         [(31, 77, 1), (29, 5, 1), (26, 8, 4)])
        self.assertEqual(self.state('700', '--step', '3', '--objectives', 'none')[2], [])

    def test_the_choice_at_a_branch(self):
        a, _, _, rep_a = self.state('700', '--step', 'last')
        b, _, _, rep_b = self.state('700', '--step', 'last', '--choices', 'b')
        rows = (703, 704, 706, 705)
        self.assertEqual([a['flag:2:%d' % (STATE + r)] for r in rows], ['2', '2', '0', '1'])
        self.assertEqual([b['flag:2:%d' % (STATE + r)] for r in rows], ['3', '0', '2', '1'])
        self.assertEqual((a['flag:2:910'], 'flag:2:910' in b), ('2', False))     # mission 810, only on route a
        self.assertEqual(rep_b['mission']['route'], [701, 702, 703, 706, 705])
        self.assertTrue(any('branch at step row 703 passed with choice a' in n for n in rep_a['notes']))
        self.assertFalse(any('branch at' in n for n in rep_b['notes']))

    def test_the_active_steps_objectives(self):
        self.assertNotIn('flag:8:11', self.state('700', '--step', '2')[0])
        values, _, grants, _ = self.state('700', '--step', '2', '--objectives', 'full')
        self.assertEqual((values['flag:8:11'], grants), ('5', ['item 26 9 3', 'item 29 8 1']))
        values, _, grants, _ = self.state('700', '--step', '2', '--objectives', '4')
        self.assertEqual((values['flag:8:11'], grants), ('4', ['item 29 8 1']))
        self.assertEqual(self.state('700', '--step', '2', '--objectives', ',full')[2][0], 'item 26 9 3')
        values = self.state('700', '--step', 'r704', '--objectives', 'full')[0]
        self.assertEqual(values['flag:2:910'], '2')         # the condition's mission
        self.assertEqual(self.state('700', '--step', 'r704', '--objectives', 'full')[1][-2:], [810, 700])

    def test_steps_by_name(self):
        for step, row in (('first', 701), ('last', 705), ('first talk', 703), ('last talk', 705), ('r704', 704),
                          ('4', 704)):
            self.assertEqual(self.state('700', '--step', step)[3]['mission']['step_row'], row, step)

    def test_a_recipe(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'r.json'
            p.write_text(json.dumps({'mission': 'lost kettle', 'step': 'last', 'choices': ['b'], 'level': '9'}))
            code, out, err = self.command('state', '--recipe', str(p))
        self.assertEqual(code, 0, err)
        self.assertIn('flag:2:803=3', out)


    def test_only_the_exit_taken_asks_for_its_missions(self):
        sp = spec()
        task = sp['FLD_QuestTask'][1][3]
        task.update(zip(M.OBJ_COLS[1], (17, 900, 0, 0, 0)))     # step 703: the talk leaves by b, the condition by a
        task[rules.EXIT_B[0]] = 1
        with tempfile.TemporaryDirectory() as d:
            folder = F.fake_game(d, sp)
            game = savegen.Game(savegen.Tables(folder))
            for choices, asked in (('a', True), ('b', False)):
                st = savegen.build_state(game, '3')
                M.start(st, M.Missions(game, folder), 700, '4', choices)
                self.assertEqual('mission 700 step row 703' in st.done.values(), asked, choices)

    def test_a_mission_the_state_had_done_is_in_progress_again(self):
        st = savegen.build_state(self.game, '3')
        st.require_mission(700, 'asked')
        self.assertIn(700, st.done)
        M.start(st, self.ms, 700, '2')
        self.assertNotIn(700, st.done)
        self.assertEqual([st.flags[(2, STATE + r)] for r in (700, 701, 702, 703, 704)], [1, 2, 1, 0, 0])
        self.assertEqual(st.accept.count(700), 1)

    def test_the_level_is_the_missions(self):
        self.assertEqual(self.state('700')[3]['level'], 33)
        self.assertEqual(self.state('710')[3]['level'], 20)     # none of its own: the next chapter's

    def test_a_chapter_past_the_offer_is_reported(self):
        rep = self.state(str(OPEN), '--after', '3')[3]
        self.assertIn('mission %d offer' % OPEN, str(rep['bypassed']))

    def test_the_mission_a_chapter_leaves_open_keeps_its_step(self):
        values, _, _, rep = self.state(str(OPEN), '--step', '2')
        self.assertEqual(rep['story'], OPEN_STORY)
        self.assertEqual([values['flag:2:%d' % (STATE + r)] for r in (2401, 2402)], ['2', '1'])


class ConflictTest(unittest.TestCase):
    """Other options and tables that meet the mission in progress, on tables of their own."""

    def make(self, sp, *args):
        """(exit code, State or None, stderr) of the options."""
        with tempfile.TemporaryDirectory() as d:
            folder, err = F.fake_game(d, sp, {'bdat/us/common_ms.bdat': text(NAMES)}), io.StringIO()
            a = savegen.build_parser().parse_args(['--game', folder, 'state', *args])
            with contextlib.redirect_stderr(err):
                try:
                    return 0, savegen.make_state(savegen.Game(savegen.Tables(folder)), a), err.getvalue()
                except SystemExit as e:
                    return e.code, None, err.getvalue()

    def one_step(self, sp, mid, **more):
        """A mission of one step, row 2450 + n."""
        columns, quest = sp['FLD_questlist']
        row = next(r for r in range(2450, 2500) if 'prt_quest_id' not in quest[r])
        quest[mid].update({'category': 2, 'next_quest_a': row, **more})
        quest[row] = {'prt_quest_id': mid, K.STEP_INDEX: STATE + row, 'next_quest_a': 10000, K.TASK_ID: 1}
        return row

    def test_a_mission_another_option_needs_done(self):
        sp = spec()
        self.one_step(sp, K.LICENSE_MISSION)
        self.one_step(sp, K.WINGS_MISSION)
        self.assertEqual(self.make(sp, '--mission', str(K.LICENSE_MISSION))[0], 0)
        for args in ((K.LICENSE_MISSION, '--skells', 'license'), (K.LICENSE_MISSION, '--flight'),
                     (K.WINGS_MISSION, '--flight')):
            code, _, err = self.make(sp, '--mission', *map(str, args))
            self.assertEqual(code, 2, args)
            self.assertRegex(err, "can't be in progress")

    def test_a_shared_state(self):
        sp = spec()
        sp['FLD_questlist'][1][710][K.MISSION_INDEX] = STATE + 800
        self.assertIn('shares its state with mission 800', self.make(sp, '--mission', '710', '--missions', '800')[2])
        sp['FLD_questlist'][1][710][K.MISSION_INDEX] = STATE + K.CHAPTER_ROWS[12]
        self.assertIn('shares its state with mission %d' % K.CHAPTER_ROWS[12], self.make(sp, '--mission', '710')[2])

    def test_an_offer_that_is_not_met_is_reported(self):
        for lo, hi, met in ((2, 2, True), (3, 3, False), (1, 1, False), (0, 0, True)):
            sp = spec()
            F.quest_cond(sp, 700, (800, lo, hi))
            bypassed = str(self.make(sp, '--mission', '700')[1].bypassed)
            self.assertEqual('mission 800 at state %d..%d' % (lo, hi) in bypassed, not met, (lo, hi))

    def test_an_offer_past_a_mission_done_or_at_an_own_step(self):
        sp = spec()
        F.quest_cond(sp, 700, (800, 0, 0), (701, 2, 2))         # 800 not taken yet; 701 is the mission's own step
        st = self.make(sp, '--mission', '700', '--missions', '800')[1]
        self.assertIn('mission 800 at state 0..0 (here 2)', str(st.bypassed))
        self.assertNotIn('701', str(st.bypassed))

    def test_no_offer(self):
        st = self.make(spec(), '--mission', '710', '--after', '4')[1]
        self.assertFalse(any('no offer condition' in n for n in st.notes))
        sp = spec()
        self.one_step(sp, 720)
        st = self.make(sp, '--mission', '720', '--after', '4')[1]
        self.assertTrue(any('720 has no offer condition' in n for n in st.notes))

    def test_the_recruit_mission_of_a_member_asked_for(self):
        sp = spec()
        pc, mid = next((pc, m) for pc, m in K.RECRUIT_MISSIONS.items() if pc in F.MEMBER_PCS)
        self.one_step(sp, mid)
        self.assertEqual(self.make(sp, '--mission', str(mid), '--members', '')[0], 0)
        code, _, err = self.make(sp, '--mission', str(mid), '--members', str(pc))
        self.assertIn('has to be done in this state', err)

    def test_fights_that_share_a_counter_keep_the_higher_count(self):
        sp = spec()
        task = sp['FLD_QuestTask'][1][2]
        task.update(zip(M.OBJ_COLS[1], (2, 41, 0, 0, 0)))
        for counts, kills in (('4,1', 4), ('1,4', 4), ('0,0', 0)):
            st = self.make(sp, '--mission', '700', '--step', '2', '--objectives', counts)[1]
            self.assertEqual(st.flags[(8, 11)], kills, counts)


class RefusalTest(MissionCase):
    def test_what_does_not_fit_is_refused(self):
        for args, message in (
                (('--mission', '700', '--step', '9'), 'step 9'),
                (('--mission', '700', '--step', 'r706'), 'not on the route'),
                (('--mission', '700', '--step', 'x'), "step 'x'"),
                (('--mission', '710', '--step', 'last talk'), 'no talk step'),
                (('--mission', '720'), 'no steps'), (('--mission', '700', '--choices', 'c'), 'letters a and b'),
                (('--mission', '700', '--choices', 'ab'), '2 choices, but this route has 1'),
                (('--mission', '700', '--step', '2', '--objectives', '6'), 'kills 6'),
                (('--mission', '700', '--step', '2', '--objectives', 'some'), 'kills some'),
                (('--mission', '700', '--step', '3', '--objectives', '1'), 'no fight'),
                (('--mission', '700', '--objectives', '1,2'), 'has 1'),
                (('--mission', '700', '--missions', '700'), 'has to be done in this state (asked)'),
                (('--mission', '700', '--after', '2'), 'offered from story 3000: --after 3 or later'),
                (('--after', '4', '--mission', ' '), 'is empty'),
                (('--after', '4', '--lang', 'de'), '--lang goes with --mission'),
                (('--mission', str(K.CHAPTER_ROWS[4])), 'story chapter'),
                (('--mission', str(K.CHAPTER_ROWS[1])), 'story chapter'),
                (('--mission', str(K.CHAPTER_ROWS[4]), '--after', '5'), 'story chapter'),
                (('--after', '4', '--step', '2'), '--step goes with --mission'), ((), '--mission')):
            self.assertIn(message, self.refused(*args), args)

    def test_no_file_is_written(self):
        out = self.dir / 'refused.txt'
        self.refused('--mission', '700', '--step', '9', '--out', str(out), '--report', str(out) + '.json')
        self.assertEqual(list(self.dir.glob('refused*')), [])

    def test_a_table_file_alone_is_not_enough(self):
        bdat = self.dir / 'common.bdat'
        bdat.write_bytes(F.bdat_bytes(spec()))
        for command in (('state', '--mission', '700'), ('mission', 'find', 'kettle')):
            err = io.StringIO()
            with contextlib.redirect_stderr(err), self.assertRaises(SystemExit) as e:
                savegen.main(['--bdat', str(bdat), *command])
            self.assertEqual(e.exception.code, 2)
            self.assertIn('needs --game', err.getvalue())


class MissionCommandTest(MissionCase):
    def test_find(self):
        code, out, _ = self.command('mission', 'find', 'lost', 'kettle')
        self.assertEqual((code, out.split('\n')[0].split()), (0, ['700', 'normal', 'The', 'Lost', 'Kettle']))

    def test_nothing_close(self):
        for args in (('find', 'zzzz'), ('find', '???'), ('find', 'kettle', '--choices', 'a')):
            code, out, err = self.command('mission', *args)
            self.assertEqual((code, out), (2, ''), err)

    def test_show(self):
        _, a, _ = self.command('mission', 'show', '700')
        for part in ('offered from story 3000, conditions [700]', 'client npc 60',
                     'fight enemy 41 x5, collect item 26:9 x3',
                     'talk to npc 61 [choice: a row 704, b row 706]', 'condition 900'):
            self.assertIn(part, a)
        _, b, _ = self.command('mission', 'show', '700', '--choices', 'b')
        self.assertIn('row 706', b.split('b row 706]')[1])
        self.assertNotIn('condition 900', b)

    def test_names_a_code_page_cannot_hold(self):
        out = io.TextIOWrapper(io.BytesIO(), encoding='cp1252')
        with contextlib.redirect_stdout(out):
            savegen.main(['--game', self.folder, 'mission', 'show', '810'])
            out.flush()
        self.assertIn(NAMES[810], out.buffer.getvalue().decode('utf-8'))


class DamagedFileTest(MissionCase):
    def run_on(self, files, cut=0):
        with tempfile.TemporaryDirectory() as d:
            folder = F.fake_game(d, spec(), files)
            if cut:
                image = Path(folder) / 'romfs/romfs.bin'
                image.write_bytes(image.read_bytes()[:-cut])
            err = io.StringIO()
            with contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
                with self.assertRaises(SystemExit) as e:
                    savegen.main(['--game', folder, 'state', '--mission', '700', '--step', '3'])
            self.assertEqual(e.exception.code, 2)
            return err.getvalue()

    def test_a_damaged_script_or_text_is_one_line(self):
        names, good = text(NAMES), sb_fixture.script([[('QUEST', 703, 1)]])
        path = 'bdat/us/common_ms.bdat'
        for script in (b'', b'SB  \2', good[:70], good[:-100], b'BDAT' + bytes(90)):
            err = self.run_on({path: names, SCRIPT: script})
            self.assertIn('%s in the game files is damaged' % SCRIPT, err)
            self.assertEqual(err.count('\n'), 1)
        for table in (names[:10], names[:len(names) // 2]):
            self.assertIn('%s in the game files is damaged' % path, self.run_on({SCRIPT: good, path: table}))

    def test_an_archive_cut_short(self):
        self.assertIn('is cut short', self.run_on({SCRIPT: bytes(4000)}, cut=2000))


class ScriptTest(unittest.TestCase):
    BLOCKS = [[('QUEST', 5000, 1), ('TRANS', 300, True)], [], [('ITM_PRECIOUS', 7, False), ('QUEST', 3, 2)]]

    def test_conditions_of_plain_and_scrambled_scripts(self):
        for scrambled in (False, True):
            self.assertEqual(M.script_conditions(sb_fixture.script(self.BLOCKS, scrambled)), self.BLOCKS)

    def test_the_listing(self):
        lines = sbv2dis.listing(sb_fixture.script(self.BLOCKS[:1])).split('\n')
        self.assertEqual(lines[1], 'func main (args 0, locals 0) @0')
        self.assertEqual(lines[3].split(), ['0001', 'PLUGIN', '0', 'evt_cond.begin'])
        self.assertIn("'QUEST'", lines[6])

    def test_counts_past_the_end_are_refused(self):
        good = bytearray(sb_fixture.script(self.BLOCKS))
        for k in (1, 2, 4, 5, 6):
            at = int.from_bytes(good[8 + 4 * k:12 + 4 * k], 'little')
            for field, value in ((4, 0xFFFFFFFF), (8, 3)):
                bad = bytearray(good)
                bad[at + field:at + field + 4] = value.to_bytes(4, 'little')
                with self.assertRaises(ValueError):
                    sbv2dis.listing(bytes(bad))

    def test_another_file_is_refused(self):
        with self.assertRaises(ValueError):
            sbv2dis.listing(b'BDAT' + bytes(80))


if __name__ == '__main__':
    unittest.main()
