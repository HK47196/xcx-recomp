// runtime/plan_log.cpp on made-up log lines: what a test plan's `log:<regex>` condition sees. No game, no window.
// Built and run by tests/plan_log_test.py.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "plan_log.h"

static int g_fail;

#define CHECK(c)                                                          \
    do {                                                                  \
        if (!(c)) {                                                       \
            printf("FAIL line %d: %s\n", __LINE__, #c);                   \
            g_fail++;                                                     \
        }                                                                 \
    } while (0)

// plan_log.cpp reports through rt_log (host.h): here it lands in a string the checks read.
static std::string g_said;
extern "C" void rt_log(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    g_said += buf;
    g_said += "\n";
}

static void feed(const char *s) { test_plan_log_feed(s, strlen(s)); }

int main(void) {
    // nothing armed: no line is kept, nothing holds
    feed("[host] foo\n");
    CHECK(!plan_log_hit("foo"));

    // a line from before the wait cannot satisfy it; one written after does, and keeps holding until the wait ends
    feed("[host] foo happened\n");
    plan_log_arm("log:foo");
    CHECK(!plan_log_hit("foo"));
    feed("[host] something else\n");
    CHECK(!plan_log_hit("foo"));
    feed("[host] foo again\n");
    CHECK(plan_log_hit("foo"));
    feed("[host] unrelated\n");
    CHECK(plan_log_hit("foo"));
    CHECK(!plan_log_hit("bar"));   // a regex that was not armed never holds
    plan_log_disarm();
    CHECK(!plan_log_hit("foo"));
    feed("[host] foo\n");
    CHECK(!plan_log_hit("foo"));

    // a new wait starts clean, with the same text again
    plan_log_arm("log:foo");
    CHECK(!plan_log_hit("foo"));
    plan_log_disarm();

    // a line counts once it is complete: pieces of one line (rt_logf) and several lines in one write
    plan_log_arm("log:^\\[host\\] coop:\\sleft$");
    feed("[host] coop:");
    feed(" left");
    CHECK(!plan_log_hit("^\\[host\\] coop:\\sleft$"));
    feed("\n");
    CHECK(plan_log_hit("^\\[host\\] coop:\\sleft$"));   // whole line, prefix included, newline not
    plan_log_arm("log:two");
    feed("[host] one\n[host] two\n[host] thr");
    CHECK(plan_log_hit("two"));
    feed("[host] thr");
    plan_log_arm("log:three");
    feed("ee\n");
    CHECK(!plan_log_hit("three"));   // half of it was written before the wait began: not a line written after it
    feed("[host] three\n");
    CHECK(plan_log_hit("three"));
    plan_log_disarm();

    // several terms: each is its own regex, the trailing /<n> is no part of one, other kinds of term are not log terms
    plan_log_arm("log:alpha|event==0|log:beta\\x7cgamma/45");
    CHECK(plan_log_terms("log:alpha|event==0|log:beta\\x7cgamma/45") == 2);
    feed("[host] gamma\n");
    CHECK(!plan_log_hit("beta\\x7cgamma"));   // \x7c is a literal '|' inside the regex, not an alternation
    feed("[host] beta|gamma\n");
    CHECK(!plan_log_hit("alpha"));
    CHECK(plan_log_hit("beta\\x7cgamma"));
    feed("[host] alpha\n");
    CHECK(plan_log_hit("alpha"));
    plan_log_disarm();
    plan_log_arm("log:a\\x2fb/10");
    feed("[host] a/b\n");
    CHECK(plan_log_hit("a\\x2fb"));
    plan_log_disarm();

    // matching is a search (anywhere in the line) and is case sensitive
    plan_log_arm("log:Leave");
    feed("[host] the host pressed leave\n");
    CHECK(!plan_log_hit("Leave"));
    feed("[host] the host pressed Leave now\n");
    CHECK(plan_log_hit("Leave"));
    plan_log_disarm();

    // a line over the cap is matched by its start, and the next line is not lost
    std::string big = "start" + std::string(10000, 'x') + "\n";
    plan_log_arm("log:^start");
    test_plan_log_feed(big.data(), big.size());
    CHECK(plan_log_hit("^start"));
    plan_log_disarm();
    plan_log_arm("log:after");
    test_plan_log_feed(big.data(), big.size());
    CHECK(!plan_log_hit("after"));
    feed("[host] after\n");
    CHECK(plan_log_hit("after"));
    plan_log_disarm();

    // the feed only queues: a long line costs it no regex work, whatever the regex would do with that line (this one
    // takes exponential time on a line of x without a y, and recurses once per character)
    {
        std::string xs(4096, 'x');
        xs += "\n";
        plan_log_arm("log:(x+x+)+y");
        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < 100; i++) test_plan_log_feed(xs.data(), xs.size());
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(ms < 1000);
        plan_log_disarm();   // never asked: the plan's thread would have had the whole line to match
    }

    // the plan's thread matches the queued lines at its next check, in order, and a line written between two checks
    // is seen at the second: the wait ends at the frame it would have ended at, one frame late at most
    {
        plan_log_arm("log:^\\[host\\] ready$");
        int ended = -1;
        for (int frame = 0; frame < 10 && ended < 0; frame++) {
            if (frame == 4) feed("[host] ready\n");   // written by a game thread during frame 4
            if (plan_log_hit("^\\[host\\] ready$")) ended = frame;
        }
        CHECK(ended == 4);   // checked after the write in the same frame: seen at once
        plan_log_disarm();
        plan_log_arm("log:^\\[host\\] ready$");
        ended = -1;
        for (int frame = 0; frame < 10 && ended < 0; frame++) {
            if (plan_log_hit("^\\[host\\] ready$")) ended = frame;
            if (frame == 4) feed("[host] ready\n");   // written after frame 4's check: seen at frame 5's
        }
        CHECK(ended == 5);
        plan_log_disarm();
    }

    // lines queued but not yet looked at when a new wait begins are lines from before it
    plan_log_arm("log:old");
    feed("[host] old line\n[host] old again\nhalf of an old");
    plan_log_arm("log:old");
    CHECK(!plan_log_hit("old"));
    feed(" line\n");
    CHECK(!plan_log_hit("old"));   // the other half of a line that began before the wait
    feed("[host] old news\n");
    CHECK(plan_log_hit("old"));
    plan_log_disarm();

    // lines are matched in the order they were written, and the queue (256 lines) drops the oldest when the plan's
    // thread has not looked for that long, says so once at the wait's end, and keeps the newest in order
    {
        g_said.clear();
        plan_log_arm("log:^\\[host\\] n43$|log:^\\[host\\] n44$|log:^\\[host\\] n299$");
        for (int i = 0; i < 300; i++) {
            char buf[32];
            int n = snprintf(buf, sizeof buf, "[host] n%d\n", i);
            test_plan_log_feed(buf, (size_t)n);
        }
        CHECK(g_said.empty());   // the feed itself says nothing
        CHECK(!plan_log_hit("^\\[host\\] n43$"));   // the 44 oldest (n0 to n43) were dropped
        CHECK(plan_log_hit("^\\[host\\] n44$"));    // the 256 newest are kept
        CHECK(plan_log_hit("^\\[host\\] n299$"));
        plan_log_disarm();
        CHECK(g_said == "plan: log lines dropped 44\n");

        // a plan that looks every frame loses nothing, however many lines come over the wait, the queue wrapping
        g_said.clear();
        plan_log_arm("log:^\\[host\\] n999$");
        for (int i = 0; i < 1000; i++) {
            char buf[32];
            int n = snprintf(buf, sizeof buf, "[host] n%d\n", i);
            test_plan_log_feed(buf, (size_t)n);
            if (i % 200 == 199) CHECK(plan_log_hit("^\\[host\\] n999$") == (i == 999));
        }
        CHECK(plan_log_hit("^\\[host\\] n999$"));
        plan_log_disarm();
        CHECK(g_said.empty());   // nothing dropped: no line said
    }

    // a log write that cannot get the lock (the crash handler writing on a thread that was inside the feed, or a thread
    // the report stopped) neither hangs nor lets half a line count: it drops its bytes and the rest of that line
    {
        g_said.clear();
        plan_log_arm("log:first|log:second|log:tail|log:third");
        plan_log_check_hold(1);
        auto t0 = std::chrono::steady_clock::now();
        feed("[host] first\n");
        feed("[host] second\n");
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(ms < 2000);   // returned, though the lock was never free
        plan_log_check_hold(0);
        feed("rn tail\n");   // the rest of a line whose start was lost: not a line
        feed("[host] third\n");
        CHECK(!plan_log_hit("first"));
        CHECK(!plan_log_hit("second"));
        CHECK(!plan_log_hit("tail"));
        CHECK(plan_log_hit("third"));
        plan_log_disarm();
        CHECK(g_said == "plan: log lines dropped 2\n");
    }

    // what the plan's parse accepts
    CHECK(plan_log_term_check("log:foo"));
    CHECK(plan_log_term_check("log:^\\[host\\]\\s+card\\s.*left$"));
    CHECK(!plan_log_term_check("log:"));                 // nothing to look for
    CHECK(!plan_log_term_check("log:(unclosed"));        // not a regex
    CHECK(!plan_log_term_check("log:[a-"));
    CHECK(!plan_log_term_check("flag:2:5==1"));          // not a log term
    CHECK(!plan_log_term_check("event==0"));
    CHECK(!plan_log_term_check("foo"));
    CHECK(plan_log_term_check(("log:" + std::string(100, 'a')).c_str()));
    CHECK(!plan_log_term_check(("log:" + std::string(101, 'a')).c_str()));
    CHECK(plan_log_terms("flag:2:5==1|event>=2") == 0);
    CHECK(plan_log_terms("log:a|log:b|log:c/5") == 3);
    CHECK(plan_log_terms("battle==1&log:a|log:b&event==0/5") == 2);

    // terms joined by '&' are watched one by one; a regex writes its own '&' as \\x26
    plan_log_arm("battle==1&log:one|log:two\\x26three&log:four/5");
    feed("[host] two&three\n[host] four\n");
    CHECK(!plan_log_hit("one") && plan_log_hit("two\\x26three") && plan_log_hit("four"));
    plan_log_disarm();

    // a regex that does not compile is left out of the watch, never a crash
    plan_log_arm("log:(bad|log:good");
    feed("[host] good\n");
    CHECK(plan_log_hit("good"));
    plan_log_disarm();

    // lines from several threads while the plan's thread asks: nothing lost, nothing torn
    plan_log_arm("log:^\\[host\\] t([0-3]) line 1999$");
    std::vector<std::thread> th;
    for (int t = 0; t < 4; t++)
        th.emplace_back([t] {
            for (int i = 0; i < 2000; i++) {
                char buf[64];
                int n = snprintf(buf, sizeof buf, "[host] t%d line %d\n", t, i);
                test_plan_log_feed(buf, (size_t)n);
            }
        });
    for (int i = 0; i < 1000; i++) (void)plan_log_hit("^\\[host\\] t([0-3]) line 1999$");
    for (auto &x : th) x.join();
    CHECK(plan_log_hit("^\\[host\\] t([0-3]) line 1999$"));
    plan_log_disarm();

    printf(g_fail ? "plan_log_check: %d failed\n" : "plan_log_check: all passed\n", g_fail);
    return g_fail != 0;
}
