// The test plan's log-line condition: a plan's `until` and `press` lines can wait on `log:<regex>`, a line the game
// writes to its log after the wait began (docs/testing.md, "Plan conditions"). The match runs on the lines as they are
// written (rt_log_raw), not on the log file, so it does not matter where the log goes (the file next to the exe, a
// redirected stderr, a log that stopped at its size cap), and a line from before the wait cannot satisfy it.
//
// The log side only queues and the plan's thread matches: rt_log_raw's call copies each complete line into a bounded
// queue (256 lines of up to 4096 bytes; when full, the oldest line is dropped and counted) and plan_log_hit, on the
// plan's thread at its next check, runs the regexes on the queued lines in order. So a line is seen at the plan's next
// check after it was written, at most one frame late, and no regex ever runs on a logging thread.
//
// Everything here is test-hook code: the one call on a path every run takes, test_plan_log_feed in rt_log_raw, sits
// behind TEST_HOOKS_ON() (runtime/test_hooks.h), and nothing is armed unless a plan line waits on a log term.
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { PLAN_LOG_TERMS = 8 };   // log terms one condition may hold

// The plan's parse (a plan line is refused when this says no): `term` is one term of a condition, 1 when it is
// `log:<regex>` with a regex that compiles (ECMAScript syntax, 1 to 100 characters).
int plan_log_term_check(const char *term);
// How many terms of the condition are log terms (a condition as the plan reads it: terms joined by '|' and '&', an optional
// trailing /<n>).
int plan_log_terms(const char *cond);

// A wait that uses the condition begins: start watching its log terms from now (the lines written until now count
// for nothing), each as not matched yet. Replaces what was armed before.
void plan_log_arm(const char *cond);
// The plan's thread, at each check: 1 once a line written since plan_log_arm matched the regex (the text after `log:`);
// it stays 1 until the wait ends. It matches the queued lines first (plan_log_arm, plan_log_hit and plan_log_disarm
// are called from the plan's thread alone).
int plan_log_hit(const char *regex);
// The wait ended (met or timed out): stop watching. Call it before the plan logs its own result line, so that line
// cannot match. When the queue had to drop lines during the wait it logs one `plan: log lines dropped <n>` line here.
void plan_log_disarm(void);

// rt_log_raw (main.c), on any thread, behind TEST_HOOKS_ON(): the bytes just written to the log. A line counts once
// it is complete (its newline), without the newline, and is matched whole, `[host] ` prefix included. This only queues:
// it never matches, allocates or logs, and it does not wait for the lock for long (a write that cannot get it drops
// its bytes and the rest of the line they were in, counted as dropped), so the crash handler logging on a thread
// that was inside it cannot hang the run.
void test_plan_log_feed(const char *p, size_t n);

// tests/plan_log_check.cpp only: 1 takes the queue's lock and 0 gives it back, to see what a log write does when the
// lock is held and never given back in time.
void plan_log_check_hold(int on);

#ifdef __cplusplus
}
#endif
