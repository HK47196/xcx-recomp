"""Points inside a chapter (tools/savegen/points.py) on made-up tables and scripts.

Chapter 5 of the made-up story, by its steps (story value at the start and at the end):

    33 go to event point 1, which waits from 5003 on   5003 5005  scene xs05010000 ends it; the fight starts after it
    34 fight 2 of enemy 42                            5005 5006  scene xs05020000 sets the flag it waits for (71), and
                                                                 xs05020050 follows
    35 talk                                           5006 5006  the game ends it
    36 go                                             5006 5008  scene xs05030050, then xs05030100, which ends it
    37 go to event point 3, which waits for 5008      5008 5012  its scene is xs05040000; xs05040100 follows and ends it
    38 go nowhere                                     5012

Scene xs05000000 takes the chapter at 5002. Chapter 7 has two scripted fights in a row, and after a lost one an event
point that waits for a flag:

    48 go to event point 11, which waits for 7001     7001 7002  scene xs07010000 ends it; both fights start after it
    49 fight 2 of enemy 42                            7002 7002  the game ends it; event point 12 after a loss
    50 fight 2 of enemy 42                            7002 7003  scene xs07020000 (72); event point 13 after a loss
    51 fight 2 of enemy 42, in the open field         7003 7003  scene xs07040000 (73), played after each of the two
    52 fight 2 of enemy 42, in the open field         7003 7004  the same (74)
    53 go                                             7004 7006  scene xs07050000 ends it

Chapter 5 opens after mission 800.
"""
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / 'tools' / 'savegen'))
import savegen_fixture as F  # noqa: E402
import savegen_missions_test as MT  # noqa: E402
import sb_fixture  # noqa: E402
import gameconst as K  # noqa: E402
import points  # noqa: E402
import rules  # noqa: E402
import savegen  # noqa: E402

FIVE, SIX = K.CHAPTER_ROWS[5], K.CHAPTER_ROWS[6]
TASK_GO, TASK_FIGHT, TASK_TALK, TASK_EVENT, TASK_NOWHERE = 1, 6, 5, 7, 8


def spec():
    sp = MT.spec()
    columns, quest = sp['FLD_questlist']
    columns.append('waitComp')
    rows = {33: TASK_EVENT, 34: TASK_FIGHT, 35: TASK_TALK, 36: TASK_GO, 37: TASK_GO, 38: TASK_NOWHERE}
    for row, task in rows.items():
        quest[row] = {'prt_quest_id': FIVE, K.STEP_INDEX: MT.STATE + row, K.TASK_ID: task,
                      'next_quest_a': row + 1 if row + 1 in rows else 10000, 'waitComp': 71 if row == 34 else 0}
    quest[SIX + 1][K.TASK_ID] = TASK_FIGHT
    task = lambda *values: dict(zip(MT.M.OBJ_COLS[0], values))
    sp['FLD_QuestTask'][1].update({TASK_EVENT: task(1, 1, 5, 4, 0), TASK_NOWHERE: task(1, 0, 0, 0, 0),
                                      9: task(1, 5, 5, 4, 0), 10: task(1, 6, 5, 4, 0)})
    scenario = sp['FLD_ConditionList_Scenario'][1]
    for i, story in ((950, 5003), (951, 5008), (952, 5006), (953, 9004), (954, 2007),
                     (955, 7001), (956, 7002), (957, 7002)):
        scenario[i] = {'S_FLG_MIN': story, 'S_FLG_MAX': story}
        F.cond(sp, i, (1, i))
    scenario[950]['S_FLG_MAX'] = 5005
    flags = sp['FLD_ConditionList_Flag'][1]
    for i, flag, value in ((970, 61, 0), (971, 62, 1), (972, 61, 1)):
        flags[i] = dict(zip(K.FLAG_COLS, (1, flag, value)))
    F.cond(sp, 956, (1, 956), (4, 970), (4, 971))
    F.cond(sp, 957, (1, 957), (4, 972))
    scenario[104]['S_FLG_MIN'] = 2000                            # mission 700 is offered from chapter 2's end
    quest[21]['next_quest_a'] = 22                                      # chapter 3 has two steps
    quest[22] = {'prt_quest_id': 20, K.STEP_INDEX: MT.STATE + 22, 'next_quest_a': 10000}
    for row, task_row in ((63, 9), (16, 10)):                            # chapters 9 and 2: an event point each
        quest[row][K.TASK_ID] = task_row
    seven = K.CHAPTER_ROWS[7]
    for row in range(seven + 1, seven + 7):
        quest[row] = {'prt_quest_id': seven, K.STEP_INDEX: MT.STATE + row,
                      K.TASK_ID: TASK_GO if row in (seven + 1, seven + 6) else TASK_FIGHT,
                      'next_quest_a': row + 1 if row < seven + 6 else 10000,
                      'waitComp': {50: 72, 51: 73, 52: 74}.get(row, 0)}
    F.cond(sp, 100 + K.CHAPTER_HEX[5], (1, 105), (2, 950))              # chapter 5 opens once mission 800 is done
    F.quest_cond(sp, 950, (800, 2, 2))
    scenario[200] = {'S_FLG_MIN': 5008, 'S_FLG_MAX': 9020}       # pc 3 is there from inside chapter 5 on
    sp['FLD_EventPopList'] = (list(points.EVENT_COLS), {
        1: {'script_name': 'chapt5.sb', 'script_start_id': 4, 'gameCondId': 950},
        2: {'script_name': 'other.sb', 'script_start_id': 9, 'gameCondId': 952},
        3: {'script_name': 'chapt5.sb', 'script_start_id': 9, 'gameCondId': 951},
        4: {'script_name': 'chapt5.sb', 'script_start_id': 99, 'gameCondId': 950},
        5: {'script_name': 'chapt9.sb', 'script_start_id': 1, 'gameCondId': 953},
        6: {'script_name': 'chapt2.sb', 'script_start_id': 2, 'gameCondId': 954},
        11: {'script_name': 'chapt7.sb', 'script_start_id': 1, 'gameCondId': 955},
        12: {'script_name': 'chapt7.sb', 'script_start_id': 2, 'gameCondId': 956},
        13: {'script_name': 'chapt7.sb', 'script_start_id': 3, 'gameCondId': 957}})
    return sp


def scene(*sets, ends=(), takes=(), flags=(), then=()):
    said = [(v, 'SCENARIO') for v in sets] + [(r, 'QUEST_COMP1') for r in ends]
    return sb_fixture.program({'main': [*(('evt_status.set', 0, *x) for x in said),
                                        *(('fld.setFlag1', 1, f) for f in flags),
                                        *(('evt_quest.play', r) for r in takes),
                                        *(('evt_quit.script', x) for x in then)]})


def fight(first):
    return [('btl_func.RequestEnpop', first + i) for i in range(2)]


FILES = {'script/jp/%s.sb' % n: data for n, data in {
    'chapt5': sb_fixture.program({
        'first': [('fld.startEvent',), ('fld.playEvent', 'xs05010000'),
                  ('fld.startBtlLock', 7), *fight(5001), ('call', 'watch')],
        'watch': [('call', 'won')],
        'won': [('fld.playEvent', 'xs05020000')],
        'second': [('fld.playEvent', 'xs05040000')],
        # as chapter 13's: helpers play the scene and spawn the enemies they are given; each part twice, for a party
        # that goes on from the story's value
        'acts': [('call', 'show', 'xs05060000'), ('call', 'battle', 9), ('call', 'show', 'xs05060001'),
                 ('call', 'battle', 9), ('call', 'show', 'xs05060000'), ('call', 'battle', 9)],
        'show': [('fld.playEvent', sb_fixture.ARG)],
        'battle': [('btl_func.RequestEnpop', sb_fixture.ARG)]}, {4: 'first', 9: 'second'}),
    'chapt2': sb_fixture.program({'end': [('fld.playEvent', 'xs02050000')]}, {2: 'end'}),
    'chapt9': sb_fixture.program({'talk': [('fld.playEvent', 'xs09010000')]}, {1: 'talk'}),
    'chapt7': sb_fixture.program({
        'won': [('fld.playEvent', 'xs07020000')],
        'again': [*fight(7003), ('call', 'won')],
        'arrive': [('fld.playEvent', 'xs07010000'), *fight(7001), ('call', 'again')],
        'lost': [*fight(7001), ('call', 'again')]}, {1: 'arrive', 2: 'lost', 3: 'again'}),
    'xs02050000': scene(2008, ends=[16]),
    'xs07010000': scene(7002, ends=[48]),
    'xs07020000': scene(7003, flags=[72]),
    'xs07040000': scene(7004, flags=[73, 74]),
    'xs07050000': scene(7006, ends=[53]),
    'xs05000000': scene(5002, takes=[FIVE]),
    'xs05010000': scene(5005, ends=[33]),
    'xs09010000': scene(9005, ends=[63]),
    'xs05020000': scene(flags=[71], then=['xs05020050']),
    'xs05020050': scene(5006),
    'xs05070000': scene(ends=[999]),                        # a step of something else
    'xs05030050': scene(then=['xs05020050', 'xs05030100']),     # either can follow
    'xs05030100': scene(5008, ends=[36]),
    'xs05040000': scene(5010, then=['xs05040100']),
    'xs05040100': scene(5012, ends=[37], takes=[SIX], then=['xs05040000', 'xs06010000']),    # takes another chapter
    'xs05071000': scene(5030),
    'xs05080000': sb_fixture.program({'main': [('fld.setFlag1', 0, 71)]}),      # clears the flag
    'xs05060000': sb_fixture.program({'main': [('evt_status.set', 0, v, 'OTHER') for v in (5009, 35)]}),
}.items()}


class PointCase(MT.MissionCase):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        cls.folder = F.fake_game(cls.dir / 'points', spec(), {'bdat/us/common_ms.bdat': MT.text(MT.NAMES), **FILES})
        cls.game = savegen.Game(savegen.Tables(cls.folder))
        cls.ms = MT.M.Missions(cls.game, cls.folder)

    def state(self, *args):
        """(the state's lines, stderr) of a state command that works."""
        out = self.dir / 'state.txt'
        code, _, err = self.command('state', *args, '--out', str(out))
        self.assertEqual(code, 0, err)
        return out.read_text().splitlines(), err


class PointsTest(PointCase):
    def test_a_script_with_functions_and_a_switch(self):
        text = points.sbv2dis.listing(FILES['script/jp/chapt5.sb'])
        funcs, entries = points.functions(text)
        self.assertEqual(entries, {4: 'first', 9: 'second'})
        self.assertEqual(funcs['first'], [
            ('fld.startEvent', []), ('fld.playEvent', ['xs05010000']), ('fld.startBtlLock', [7]),
            *(('btl_func.RequestEnpop', [i]) for i in (5001, 5002)), ('watch', [])])
        self.assertEqual(funcs['battle'], [('btl_func.RequestEnpop', ['?'])])

    def test_what_a_function_goes_through(self):
        c = points.Chapter(self.ms, 5)
        self.assertEqual(c.sequence('first'), ['xs05010000', (5001, 5002), 'xs05020000'])
        self.assertEqual(c.sequence('acts'), ['xs05060000', (), 'xs05060001', ()])

    def test_the_points_of_a_chapter(self):
        found = [(p['name'][4:], p['row'], p['story']) for p in points.Chapter(self.ms, 5).points]
        self.assertEqual(found, [
            ('step01', 33, 5003), ('step02', 34, 5005), ('step03', 35, 5006), ('step04', 36, 5006),
            ('step05', 37, 5008), ('before-fight-34', 33, 5003), ('before-boss', 33, 5003),
            ('before-xs05010000', 33, 5003),        # walking into the event point plays it
            ('before-xs05020000', 34, 5005),        # winning the fight that starts there does
            ('before-xs05040000', 37, 5008),        # the other script's point for 9 waits for 5006
            ('before-xs05030050', 36, 5006)])       # arriving does; xs05030100 and xs05040100 follow another

    def test_the_place_is_the_steps_marker(self):
        at = {p['name']: p['place'] for p in points.Chapter(self.ms, 5).points}
        self.assertEqual((at['ch5-step04']['map'], at['ch5-step04']['pos']), ('Primordia', [10, 20, 30]))
        self.assertIsNone(at['ch5-step03'])

    def test_a_chapter_without_scripts(self):
        """Its one step is a fight in the open field, which no script starts."""
        found = [(p['name'], p['row'], p['story']) for p in points.Chapter(self.ms, 6).points]
        self.assertEqual(found, [('ch6-step01', 43, 6001)])

    def test_a_fight_inside_a_scripted_part(self):
        """It starts at the scene in front of the part, or, as after a lost fight, at the event point with its flags."""
        lost, again = {61: 0, 62: 1}, {61: 1}
        found = [(p['name'][4:], p['row'], p['story'], p['flags']) for p in points.Chapter(self.ms, 7).points]
        self.assertEqual(found, [
            ('step01', 48, 7001, {}), ('step02', 49, 7002, lost), ('step03', 50, 7002, again), ('step04', 51, 7003, {}),
            ('step05', 52, 7003, {}), ('step06', 53, 7004, {}), ('before-fight-49', 48, 7001, {}),
            ('before-fight-50', 50, 7002, again), ('before-boss', 50, 7002, again), ('before-xs07010000', 48, 7001, {}),
            ('before-xs07020000', 50, 7002, again), ('before-xs07040000', 51, 7003, {}),
            ('before-xs07050000', 53, 7004, {})])

    def test_no_event_point_for_a_scripted_fight(self):
        """Nothing would start it: no point at its step."""
        c = points.Chapter(self.ms, 7)
        c.events = [e for e in c.events if e['id'] != 13]
        self.assertNotIn(50, c._step_points())
        self.assertNotIn('ch7-before-fight-50', [p['name'] for p in c._fight_points()])

    def changed(self, key, events=(), scenes=()):
        """A chapter with other event points ((story, plays) or (story, plays, flags)) and more scenes."""
        c = points.Chapter(self.ms, key)
        for name, sets, ends in scenes:
            c.scenes[name] = {'sets': set(sets), 'ends': set(ends), 'takes': False, 'next': set()}
        c.events = [{'id': 90 + i, 'lo': lo, 'hi': lo, 'plays': c._dated(lo, plays), 'flags': dict(*flags)}
                    for i, (lo, plays, *flags) in enumerate(events)]
        c.fights, c.start = c._fights(), c._walk()
        c.at = c._step_points()
        c.points = c._fight_points()
        c._scene_points()
        return c, {p['name'][4:]: (p['row'], p['story']) for p in c.points}

    def test_a_chapter_starts_where_its_scene_takes_it(self):
        """An event point that waits there comes first, else the one that plays the scene the step ends at."""
        for events, story in (([], 5002), ([(5003, ['xs05010000'])], 5003), ([(5003, ['xs05040000'])], 5002),
                              ([(5002, ['xs05070000']), (5003, ['xs05010000'])], 5002),
                              ([(5003, ['xs05010000']), (5004, ['xs05010000'])], 5003)):
            self.assertEqual(self.changed(5, events)[0].start[33], story)

    def test_which_step_a_fight_belongs_to(self):
        """The one that ends next, whatever plays in between, unless that is a step off the chapter's chain."""
        c, found = self.changed(5, [(5005, [(1,), 'xs05071000', (2,), 'xs05020000']),
                                    (5006, [(3,), 'xs05070000', (4,)]),
                                    (5007, [(5,), 'xs05070000', (6,), 'xs05020000'])])
        self.assertEqual(c.fights, {34: [(5005, (1,)), (5007, (6,)), (5030, (2,))]})
        self.assertEqual(found['before-xs05071000'], (34, 5005))

    def test_a_scene_that_ends_two_steps(self):
        """Its point has the first of them active, also when both start at the same value."""
        _, found = self.changed(7, [(7003, ['xs07040000'])])
        self.assertEqual(found['before-xs07040000'], (51, 7003))

    def test_a_scene_past_the_steps_fight(self):
        """The state would have the step's fight lost: no point."""
        for story, there in ((5005, True), (5007, False)):
            _, found = self.changed(5, [(5005, [(1,), 'xs05020000']), (story, ['xs05020060'])],
                                    [('xs05020060', [5009], [34])])
            self.assertEqual('before-xs05020060' in found, there)

    def test_a_fight_later_than_its_step(self):
        """The step's own point needs an event point that waits, not one that starts the fight."""
        c, found = self.changed(5, [(5005, ['xs05071000', (1,), 'xs05020000'])])
        self.assertIn(34, c.at)
        self.assertNotIn('before-fight-34', found)      # xs05071000 ends no step, so nothing leads there by itself

    def test_the_event_point_a_step_asks_for(self):
        c, _ = self.changed(5, [(5003, ['xs05010000']), (5003, ['xs05010000'], {61: 1})])
        self.assertEqual(c.at[33]['flags'], {})
        c.asks[33] = [{'kind': 'event', 'target': 91}]
        self.assertEqual(c._step_points()[33]['flags'], {61: 1})

    def test_a_scene_at_a_step_without_a_point(self):
        self.assertEqual(self.changed(5, [(5012, ['xs05071000'])])[0].at.get(38), None)

    def test_other_versions_of_a_scene(self):
        """The script plays one of several that do the same: only the first has a point. Another chapter's has none."""
        _, found = self.changed(5, [(5003, ['xs06010000', 'xs05010000', 'xs05010010'])], [('xs05010010', [5005], [33])])
        self.assertIn('before-xs05010000', found)
        self.assertNotIn('before-xs05010010', found)
        self.assertNotIn('before-xs06010000', found)

    def test_what_the_scenes_do(self):
        c = points.Chapter(self.ms, 5)
        scenes = c.scenes
        self.assertIn('xs05071000', scenes)                                     # numbers go past 1000
        self.assertEqual((scenes['xs05020000']['ends'], scenes['xs05070000']['ends']), ({34}, {999}))
        self.assertEqual(scenes['xs05080000']['ends'], set())
        self.assertEqual([n for n, s in scenes.items() if s['takes']], ['xs05000000'])
        self.assertEqual(c.run('xs05020000'), ['xs05020000', 'xs05020050'])
        self.assertEqual(c.run('xs05040100'), ['xs05040100', 'xs05040000'])     # each once, this chapter's only
        self.assertEqual((c.ended('xs05020000'), c.ended('xs05070000')), ([34], []))
        self.assertEqual((c.story_after('xs05020000', 5005), c.story_after('xs05020000', 5007)), (5006, 5007))

    def test_which_event_point_starts_a_fight(self):
        """One that has it at that very story value; without flags first, then the one with the fewest."""
        c = points.Chapter(self.ms, 5)
        self.assertEqual((c._waiting(5005), c._waiting(5004), c._waiting(5004, (5001, 5002))), ({}, {}, None))
        c.events = [{'id': i, 'lo': 5006, 'hi': 5006, 'flags': flags, 'plays': [(5006, (1,))]}
                    for i, flags in enumerate(({61: 1, 62: 1}, {61: 1}, {61: 0, 62: 0}, {61: 0}))]
        for flags in ({61: 0}, {61: 0, 62: 0}, {61: 1}, {61: 1, 62: 1}):
            self.assertEqual(c._waiting(5006, (1,)), flags)
            self.assertEqual(c._waiting(5006, (1,), [c.events[0]['id']]), c.events[0]['flags'])     # the step's own
            c.events = [e for e in c.events if e['flags'] != flags]

    def test_an_event_point_moves_the_story_on(self):
        found = [(p['name'], p['story']) for p in points.Chapter(self.ms, 9).points]
        self.assertEqual(found, [('ch9-step01', 9004), ('ch9-before-xs09010000', 9004)])

    def test_the_acts_of_chapter_13(self):
        for key, story in ((13.1, 13001), (13.2, 14001), (13.3, 15001)):
            c = points.Chapter(self.ms, key)
            self.assertEqual([(p['name'], p['story']) for p in c.points], [('ch%s-step01' % key, story)])

    def test_the_command_lists_them(self):
        code, out, _ = self.command('points', '5')
        self.assertEqual((code, len(out.splitlines())), (0, 11))
        self.assertRegex(out.splitlines()[3], r'^ch5-step04 +story 5006 +step row 36 +Primordia$')
        everything = self.command('points')[1]
        self.assertIn(out, everything)
        self.assertIn('ch13.3-step01', everything)
        for bad in ('14', 'x', '0'):
            code, out, err = self.command('points', bad)
            self.assertEqual((code, out), (2, ''))
            self.assertIn("no chapter '%s'" % bad, err)

    def test_a_damaged_script_is_one_line(self):
        op = lambda name, arg: bytes([points.sbv2dis.OPS.index(name), arg])
        scene_, field = FILES['script/jp/xs05020050.sb'], FILES['script/jp/chapt5.sb']
        self.assertEqual(field.count(op('CALL', 0)), 1)         # _main_'s call of the first function
        for i, (name, data) in enumerate((
                ('xs05020050', scene_[:len(scene_) // 2]),
                ('xs05020050', scene_.replace(op('POOL_INT', 0), op('POOL_INT', 200))),     # no such number
                ('chapt5', field.replace(op('CALL', 0), op('CALL', 200))))):                # no such function
            with self.subTest(i):
                folder = F.fake_game(self.dir / ('damaged%d' % i), spec(), {**FILES, 'script/jp/%s.sb' % name: data})
                with self.assertRaises(SystemExit) as e, MT.contextlib.redirect_stderr(MT.io.StringIO()) as err:
                    savegen.main(['--game', folder, 'points', '5'])
                self.assertEqual(e.exception.code, 2)
                self.assertIn('%s.sb in the game files is damaged' % name, err.getvalue())


class PointStateTest(PointCase):
    def test_the_chapter_is_in_progress_at_the_step(self):
        lines, err = self.state('--at', 'ch5-step04')
        self.assertIn('at ch5-step04, story 5006', err)
        self.assertEqual(lines[1], 'scenario=5006')
        for want in ('flag:2:%d=1' % (MT.STATE + FIVE), 'flag:1:%d=1' % (K.TAKEN_BASE + FIVE), 'accept=%d' % FIVE,
                     'flag:2:135=2', 'flag:2:136=1', 'flag:2:137=0',                    # the steps before, at, after
                     'flag:1:%d=1' % (K.TAKEN_BASE + 34), 'flag:1:%d=1' % (K.TAKEN_BASE + 36),
                     MT.objective(TASK_FIGHT, 0) + '=1', 'flag:8:12=2',                 # the fight was won
                     'flag:2:900=2',                                                    # what opens the chapter
                     'flag:2:126=2', 'flag:2:%d=0' % (MT.STATE + SIX)):                 # chapter 4 done, 6 not taken
            self.assertIn(want, lines)
        self.assertFalse([x for x in lines if x.startswith('flag:1:%d=' % (K.TAKEN_BASE + 37))])
        self.assertFalse([x for x in lines if x == 'accept=%d' % SIX])

    def test_a_points_story_is_kept(self):
        """2007 is no use as a chapter's end, but a point at it has chapter 2 in progress."""
        lines, _ = self.state('--at', 'ch2-step01')
        self.assertEqual(lines[1], 'scenario=2007')

    def test_a_points_flags_are_written(self):
        for at, want in (('ch7-step03', ['flag:1:61=1']), ('ch7-step02', ['flag:1:61=0', 'flag:1:62=1']),
                         ('ch7-step01', [])):
            lines, _ = self.state('--at', at)
            self.assertEqual([x for x in lines if x.startswith(('flag:1:61=', 'flag:1:62='))], want)

    def test_members_follow_the_points_story(self):
        """pc 3 is in the squad from 5008 on: not at the chapter's first step, nor by the chapter before."""
        roster = lambda at: savegen.point_state(self.game, self.options(at), []).roster
        self.assertNotIn(3, roster('ch5-step01'))
        self.assertIn(3, roster('ch5-step05'))

    def options(self, at):
        return savegen.build_parser().parse_args(['--game', self.folder, 'state', '--at', at, '--members', 'natural'])

    def test_the_level_and_the_report(self):
        rep = self.dir / 'rep.json'
        self.state('--at', 'ch5-step05', '--report', str(rep))
        rep = MT.json.loads(rep.read_text())
        self.assertEqual((rep['after'], rep['level']), (None, 20))       # chapter 5's recommended level
        p = rep['point']
        self.assertEqual((p['name'], p['row'], p['place']['zone']), ('ch5-step05', 37, 2))
        self.assertTrue([n for n in rep['notes'] if 'in progress at step row 37' in n])

    def test_a_recipe_names_a_point(self):
        r = self.dir / 'r.json'
        r.write_text('{"at": "ch5-step02"}')
        self.assertIn('at ch5-step02', self.state('--recipe', str(r))[1])
        self.assertIn('after chapter 6', self.state('--recipe', str(r), '--after', '6')[1])     # the command line wins
        self.assertIn('mission 700', self.state('--recipe', str(r), '--mission', '700')[1])
        for text in ('{"after": "3"}', '{"mission": "700", "step": "2", "after": "3"}'):
            r.write_text(text)
            self.assertIn('at ch5-step04', self.state('--recipe', str(r), '--at', 'ch5-step04')[1])
        r.write_text('{"after": "3", "at": "ch5-step04"}')
        self.assertIn('--at goes without', self.command('state', '--recipe', str(r))[2])

    def test_what_does_not_fit_is_refused(self):
        for args, why in ((('--at', 'ch5-step9'), 'did you mean: ch5-step0'), (('--at', 'foo'), "no point 'foo'"),
                          (('--at', 'ch14-step01'), "no point 'ch14-step01'"), (('--at', ' '), '--at is empty'),
                          (('--at', 'ch5.0-before-boss'), "no point 'ch5.0-"), (('--at', 'ch999-x'), "no point 'ch999"),
                          (('--at', 'ch\u0665-step01'), 'no point '),
                          (('--at', 'ch5-step06'), 'no point named'),                   # ends by itself
                          (('--at', 'ch5-step01', '--after', '4'), 'without --after'),
                          (('--at', 'ch5-step01', '--mission', '700'), 'without --after'),
                          (('--at', 'ch5-step01', '--step', '2'), '--step goes with --mission'),
                          (('--at', 'ch5-step01', '--missions', str(FIVE)), 'shares its state with chapter 5'),
                          ((), '--at <point>')):
            with self.subTest(args):
                out = self.dir / 'refused.txt'
                code, _, err = self.command('state', *args, '--out', str(out))
                self.assertEqual(code, 2)
                self.assertIn(why, err)
                self.assertFalse(out.exists())

    def test_the_tables_alone_are_not_enough(self):
        b = self.dir / 'common.bdat'
        b.write_bytes(F.bdat_bytes(spec()))
        for args in (['state', '--at', 'ch5-step01'], ['points']):
            with self.assertRaises(SystemExit), MT.contextlib.redirect_stderr(MT.io.StringIO()) as err:
                savegen.main(['--bdat', str(b), *args])
            self.assertIn('needs --game', err.getvalue())

    def test_a_chapter_something_needs_done(self):
        """A mission asked for whose offer wants the point's own chapter finished."""
        sp = spec()
        F.quest_cond(sp, 700, (FIVE, 2, 2))
        sp['FLD_questlist'][1][700]['GameCondition'] = 700
        folder, kept = F.fake_game(self.dir / 'needs', sp, FILES), self.folder
        self.addCleanup(setattr, type(self), 'folder', kept)
        type(self).folder = folder
        code, _, err = self.command('state', '--at', 'ch5-step04', '--missions', '700')
        self.assertEqual(code, 2)
        self.assertIn("chapter 5 can't be in progress here", err)


class RewindTest(PointCase):
    def setUp(self):
        self.out = self.dir / 'p.txt'
        self.first = self.dir / 'p.txt.rewind.txt'
        self.addCleanup(lambda: [p.unlink(missing_ok=True) for p in (self.out, self.first) if not p.is_dir()])

    def test_the_chapter_and_later_ones_are_not_taken(self):
        code, _, err = self.command('state', '--at', 'ch5-step04', '--out', str(self.out))
        self.assertEqual(code, 0, err)
        self.assertIn('p.txt.rewind.txt', err)
        lines = self.first.read_text().splitlines()
        self.assertEqual(lines[:2], [savegen.REWIND_HEADER, 'scenario=5006'])
        for want in ('unaccept=%d' % FIVE, 'unaccept=%d' % K.CHAPTER_ROWS[13.3], 'flag:2:132=0', 'flag:2:134=0',
                     'flag:1:%d=0' % (K.TAKEN_BASE + FIVE), 'flag:1:%d=0' % (K.TAKEN_BASE + 34),
                     MT.objective(TASK_FIGHT, 0) + '=0', 'flag:8:12=0', 'flag:2:%d=0' % (MT.STATE + SIX),
                     'data:%x:u8=0' % K.CLOCK_HOLD, 'data:%x:u8=1' % K.PLAY_STYLE):
            self.assertIn(want, lines)
        self.assertNotIn('unaccept=%d' % K.CHAPTER_ROWS[4], lines)
        self.assertFalse([x for x in lines if x.startswith(('accept=', 'flag:2:126'))])

    def test_a_state_without_one_removes_the_old_file(self):
        self.command('state', '--at', 'ch5-step04', '--out', str(self.out))
        code, _, err = self.command('state', '--after', '5', '--out', str(self.out))
        self.assertEqual(code, 0)
        self.assertIn('this state has no rewind', err)
        self.assertFalse(self.first.exists())

    def test_a_file_of_the_users_is_left_alone(self):
        for text in ('my notes\n', savegen.HEADER + '\nscenario=5\n',       # the second is a state of this tool
                     savegen.REWIND_HEADER + '\nscenario=5\n# my note\n'):
            self.first.write_text(text)
            code, _, err = self.command('state', '--at', 'ch5-step04', '--out', str(self.out))
            self.assertEqual(code, 2)
            self.assertIn('is not a rewind file', err)
            self.assertFalse(self.out.exists())
            code, _, err = self.command('state', '--after', '5', '--out', str(self.out))      # it needs no such file
            self.assertEqual(code, 0, err)
            self.assertEqual(self.first.read_text(), text)
            self.out.unlink()

    def test_an_empty_file_is_written_over(self):
        self.first.write_text('')
        self.assertEqual(self.command('state', '--after', '5', '--out', str(self.out))[0], 0)
        self.assertTrue(self.first.exists())
        self.assertEqual(self.command('state', '--at', 'ch5-step04', '--out', str(self.out))[0], 0)
        self.assertTrue(self.first.read_text().startswith(savegen.REWIND_HEADER))

    def test_one_with_the_decals_is_its_own(self):
        for _ in range(2):
            code, _, err = self.command('state', '--at', 'ch13.1-step01', '--out', str(self.out))
            self.assertEqual(code, 0, err)
        self.assertIn(':u32=1', self.first.read_text())

    def test_a_folder_at_its_path(self):
        self.first.mkdir()
        self.addCleanup(self.first.rmdir)
        code, _, err = self.command('state', '--at', 'ch5-step04', '--skells', 'license', '--out', str(self.out))
        self.assertEqual(code, 2)
        self.assertIn('is a folder', err)
        self.assertFalse(Path(str(self.out) + '.grant.txt').exists())
        self.assertEqual(self.command('state', '--after', '5', '--out', str(self.out))[0], 0)    # needs no such file

    def test_its_path_is_not_used_twice(self):
        for args in (('--at', 'ch5-step04', '--report'), ('--after', '5', '--skells', 'license', '--grant-out')):
            code, _, err = self.command('state', '--out', str(self.out), *args, str(self.first))
            self.assertEqual(code, 2)
            self.assertIn('the same file', err)

    def test_none_without_an_output_file(self):
        code, out, err = self.command('state', '--at', 'ch5-step04')
        self.assertEqual(code, 0, err)
        self.assertNotIn('unaccept', out)
        self.assertIn('needs the rewind file', err)


class SelfStartedTest(PointCase):
    """Chapter 3 follows chapter 2 by itself: a state after chapter 2 has it taken, at its first step."""
    TAKEN = ['flag:2:120=1', 'flag:2:121=1', 'accept=20', 'flag:1:%d=1' % (K.TAKEN_BASE + 20),
             'flag:1:%d=1' % (K.TAKEN_BASE + 21)]

    def test_after_chapter_2(self):
        for args in (['--after', '2'], ['--after', '2', '--next', 'off'], ['--after', '2', '--mission', '700']):
            with self.subTest(args):
                lines, _ = self.state(*args)
                for want in self.TAKEN:
                    self.assertIn(want, lines)
                self.assertNotIn('flag:2:126=1', lines)

    def test_a_point_in_chapter_3_is_at_its_own_step(self):
        lines, _ = self.state('--at', 'ch3-step02')
        self.assertIn('flag:2:121=2', lines)
        self.assertIn('flag:2:122=1', lines)

    def test_not_after_the_others(self):
        for after, value in (('1', 0), ('3', 2)):
            lines, _ = self.state('--after', after)
            self.assertIn('flag:2:120=%d' % value, lines)


if __name__ == '__main__':
    unittest.main()
