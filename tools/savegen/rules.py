"""What a finished mission leaves in a save (save generator).

Checked against 72 real saves of 8 players:
- a player walks a route: from the mission's next_quest_a, each step is left by its a exit (next_quest_a) or its b exit
  (next_quest_b) until an end row. A finished step holds 2 when left by a, 3 when left by b; its taken flag stays on and
  its waitComp flag, when it has one, is on. Steps off the route stay at 0.
- the mission holds 2 when the route ends at END_DONE and 3 when it ends at END_OTHER; its own taken flag is off.
- a mission at 2 has ClearCheckflg and ArrivalCheckflg on (the 365 missions that have them).
- each of a step's up to three objectives has a 1-bit flag, OBJECTIVE_BASE + 3 * task row + slot, on once it is met.
  A finished step has all of them on, with two exceptions. A task marked ANY needs only one of them; and an objective
  marked EXIT_B belongs to the step's second exit, the others to the first, so only those of the exit taken are met.
- a fight objective that was met leaves its 8-bit kill counter at the full count.
Where several objectives of an ANY task lead to the exit taken, a player met one or more of them and nothing else in
the save says which; the rules take the first one.
"""
from gameconst import MISSION_INDEX, STEP_INDEX, NEXT_B, TASK_ID, TAKEN_BASE

END_DONE, END_OTHER = 10000, 10001
CLEAR, ARRIVAL, WAIT = 'ClearCheckflg', 'ArrivalCheckflg', 'waitComp'
# FLD_QuestTask (objective type, target) and FLD_QuestSuppress (count, counter index) by hash
OBJECTIVES = (('66ADF7FC', 'B837D970'), ('8995D5EF', 'B5EA87AB'), ('05FF6E8A', 'AC433B29'))
EXIT_B = ('2E2E1068', '486898B3', '431B920F')       # per objective: 1 = meeting it leaves the step by its b exit
ANY = '8CD113AF'                                    # 1 = one objective is enough
OBJECTIVE_BASE = 13774
FIGHT, FIGHT_COUNT, FIGHT_COUNTER = 2, '54EAC164', 'B58438C2'


def merge(out, new):
    """Add values to `out`. Two steps can share a kill counter: the higher count stays."""
    for k, v in new.items():
        out[k] = max(out.get(k, 0), v) if k[0] == 8 else v


class MissionRules:
    def __init__(self, game):
        self.g = game
        self.cols = game.t.by_id('FLD_questlist', [CLEAR, ARRIVAL, WAIT])
        self.task = self._optional('FLD_QuestTask')
        self.fight = self._optional('FLD_QuestSuppress')

    def _optional(self, name):
        try:
            return self.g.t.by_id(name)
        except KeyError:
            return {}

    def flag(self, row, col):
        return self.cols.get(row, {}).get(col) or 0

    def decisions(self, route):
        """The steps of a route with both exits, in order: each needs a letter."""
        return [r for r, _ in route if self.g.q[r]['next_quest_a'] and self.g.q[r].get(NEXT_B)]

    def route(self, mid, choices=''):
        """([(step row, 2 or 3)], the mission's state) for the letters chosen at the steps with both exits, in the
        order they come up ('a' where the string runs out)."""
        kids = {r['_id']: r for r in self.g.steps.get(mid, [])}
        out, seen, nxt, n = [], set(), self.g.q[mid]['next_quest_a'], 0
        while nxt in kids and nxt not in seen:
            seen.add(nxt)
            a, b = kids[nxt]['next_quest_a'], kids[nxt].get(NEXT_B) or 0
            pick = 'a' if a else 'b' if b else 'a'
            if a and b:
                pick = choices[n] if n < len(choices) else 'a'
                n += 1
            out.append((nxt, 2 if pick == 'a' else 3))
            nxt = a if pick == 'a' else b
        return out, 3 if nxt == END_OTHER else 2

    def objectives(self, step):
        """(task row or None, [slots it uses])"""
        t = self.task.get(self.g.q[step].get(TASK_ID))
        return t, [k for k, (ty, _) in enumerate(OBJECTIVES) if t and t.get(ty)]

    def met(self, step, value=2):
        """The objective slots met in a step that holds `value` (2 left by its a exit, 3 by its b exit)."""
        t, slots = self.objectives(step)
        if len(slots) > 1:
            slots = [k for k in slots if (t.get(EXIT_B[k]) == 1) == (value == 3)]
            if t.get(ANY) == 1:
                slots = slots[:1]
        return slots

    def step_objectives(self, step, value=2):
        """{flag key: value} of a finished step's objectives: 1-bit met flags and 8-bit kill counters. The ones not met
        are there with 0."""
        t, slots = self.objectives(step)
        met, out = self.met(step, value), {}
        for k in slots:
            out[(1, OBJECTIVE_BASE + 3 * t['_id'] + k)] = int(k in met)
            s = self.fight.get(t.get(OBJECTIVES[k][1])) if t.get(OBJECTIVES[k][0]) == FIGHT else None
            if s and s.get(FIGHT_COUNTER) and s.get(FIGHT_COUNT):
                key = (8, s[FIGHT_COUNTER])
                out[key] = max(out.get(key, 0), s[FIGHT_COUNT] if k in met else 0)
        return out

    def finished(self, mid, choices=''):
        """{flag key: value}: everything a finished mission leaves."""
        route, end = self.route(mid, choices)
        out = {}
        if self.g.q[mid][MISSION_INDEX]:
            out[(2, self.g.q[mid][MISSION_INDEX])] = end
        for r in self.g.steps.get(mid, []):
            out[(1, TAKEN_BASE + r['_id'])] = 0
            if r[STEP_INDEX]:
                out[(2, r[STEP_INDEX])] = 0
            out.update({k: 0 for k in self.step_objectives(r['_id'])})
        for row, v in route:
            merge(out, self.finished_step(row, v))
        if end == 2:
            for c in (CLEAR, ARRIVAL):
                if self.flag(mid, c):
                    out[(1, self.flag(mid, c))] = 1
        return out

    def finished_step(self, row, value=2):
        out = {(1, TAKEN_BASE + row): 1}
        if self.g.q[row][STEP_INDEX]:
            out[(2, self.g.q[row][STEP_INDEX])] = value
        if self.flag(row, WAIT):
            out[(1, self.flag(row, WAIT))] = 1
        out.update(self.step_objectives(row, value))
        return out


def apply(st, rules):
    """Complete the record of every mission the state has finished (st.done; st.routes: mission -> choice letters)."""
    n, want = 0, {}
    for mid in sorted(st.done):
        if mid in st.g.q and not st.g.q[mid]['prt_quest_id']:
            merge(want, rules.finished(mid, st.routes.get(mid, '')))
    for k, v in want.items():
        if (v or st.flags.get(k)) and st.flags.get(k) != v:
            st.flags[k] = v
            n += 1
    if n:
        st.notes.append('mission rules (tools/savegen/rules.py): %d values completed for %d finished missions' % (
            n, len(st.done)))
