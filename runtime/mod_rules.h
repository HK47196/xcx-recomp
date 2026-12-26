// Mod rules (runtime/mod_rules.c): the "logic" part of a mod's mod.json, compiled at load into a small program with
// no loops and run in C on the mod events (mod_events.h). The cheapest way a mod adds logic: a rule costs about as much
// as a function call, so rules may run on the game's own threads. What needs more (a loop over a list, a temporary,
// state richer than numbers) is a script's job.
//
//   "logic": {
//     "values":  { "kind": {}, "chain": {}, "kills": {"keep": "save", "max": 9999} },
//     "tables":  { "levels": [[0, 0], [5, 5], [10, 10]] },
//     "answers": { "chest-bonus": {"from": "chain", "through": "levels"} },
//     "texts":   { "badge": {"en": "Hunter badge: {n} kills", "ja": "..."} },
//     "rules": [
//       {"on": "enemy.defeated", "if": ["chain > 0", "kind == event.kind"], "do": ["add chain 1"],
//        "else": ["set kind event.kind", "set chain 1"]},
//       {"on": "enemy.defeated", "if": ["chain == 10"], "do": ["add kills 1", "toast badge kills"]},
//       {"on": ["party.wiped", "fast.traveled", "zone.moved", "city.entered"], "do": ["set chain 0"]}
//     ]
//   }
//
// Values are u32 from 0, adding and taking away stop at 0 and at "max" (default 4294967295). A value lives until the
// next save load, or with "keep": "save" in the save's mod state (docs/mod-state.md) under its name. Conditions: `A op B`
// (== != < <= > >=), a bare operand (not 0), `not <condition>`, `chance N` (N in 100). Operands: a number, a value,
// event.<field>, flag:<name> (a flag the mod declares). Actions: set/add/sub <value> <operand> (done at once: later
// rules see them), flag <name> <operand>, give <type> <id> <count>, toast <text> [operand] ({n} in the text) (asked for
// at once with their operands as they are then, done at the frame's safe point). Every rule of an event runs, in file
// order: "do" when all its conditions hold, else "else". Actions never run rules in the same evaluation.
//
// Answers are numbers the game asks mods for at a hook of its own ("Questions" below). A mod answers ahead of time: "from"
// is the value to answer with, "through" a table that turns it into another number (the second column of the last row
// whose first is at most the value).
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { MOD_RULES_MAX = 64, MOD_RULE_CONDS = 8, MOD_RULE_ACTS = 8, MOD_RULES_VALUES = 32, MOD_RULES_TEXTS = 16,
       MOD_RULES_FLAGS = 16, MOD_RULES_TABLES = 8, MOD_RULES_TABLE_ROWS = 32, MOD_RULES_MODS = 32 };

// ---- Questions
// What the game asks mods, a fixed list (mod_rules.c, questions[]): mods answer by name, a hook reads by number. The
// answers of every mod that is on are added up, 0 without one, and at most the question's own limit.
enum { MOD_Q_CHEST_BONUS, MOD_QUESTIONS };
// The answer now: one atomic read, any thread. It is worked out ahead, whenever it may change; the game never waits for a
// mod. Rules that are off, or whose values aren't this save's yet, have no part in it.
uint32_t mod_answer(int question);
// Registers each question's capability, "answer-<name>" (docs/mod-state.md): on in a game that asks.
void mod_rules_capabilities(int on);
int mod_question(const char *name);   // its number, -1 when the game asks no such question
// A script's answer (host.answer.set, runtime/mod_game.c), until it gives another. 1 set; 0 its mod is off, or no room; -1 the
// game asks no such question. Dropped with mod_rules_script_drop when the script stops. A mod switched off in the Mods tab is
// left out, and refused (0), while it is off; a script without a data half never is a mod of that list, so it answers on.
enum { MOD_RULES_SCRIPT_ANSWERS = 128 };
int mod_rules_script_answer(const char *owner, const char *name, uint32_t value);
void mod_rules_script_drop(const char *owner);
// 1 when owner was on as a game-file mod since the start and is switched off now; its script runs on until the next start.
int mod_rules_mod_off(const char *owner);
// Counts the changes of the enabled mods this file has read; mod_rules_mod_off answers for the last one.
uint32_t mod_rules_mods_generation(void);

// Every present (runtime/boot.c, before mod_events_update): reads the "logic" of each enabled mod again when the enabled
// mods change. A mod whose logic text is unchanged keeps its values; a mod turned off takes its rules with it; a logic
// with a mistake is left out whole, with the reason in the log and a line under the mod's row in the F1 Mods tab.
void mod_rules_update(void);
// A value of an owner's rules now; 0 when not found (found tells). Any thread (host.value, runtime/mod_game.c).
uint32_t mod_rules_value(const char *owner, const char *name, int *found);

#ifdef __cplusplus
}
#endif
