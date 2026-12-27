// The test plan's log-line condition (plan_log.h): the regexes a waiting `until` / `press` line watches for, and the
// lines of the log they are matched against.
//
// The log side only queues: test_plan_log_feed (any thread, from rt_log_raw) copies complete lines into a bounded
// queue under a short lock and does nothing else: no regex, no allocation, no call that could log. The plan's thread
// does the matching, in plan_log_hit, which drains the queue and runs the regexes. libstdc++'s regex recurses per
// character, so a long line matched on a game thread with a small stack could overflow it; on the plan's thread it
// cannot, and a logging thread never waits for regex work.
#include "plan_log.h"

#include <atomic>
#include <string.h>
#include <regex>
#include <string>
#include <thread>
#include <vector>

extern "C" void rt_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   // host.h, not included here

namespace {

enum {
    REGEX_MAX = 100,
    LINE_MAX_BYTES = 4096,   // a longer line is matched by its first 4096 bytes
    QUEUE_LINES = 256,       // complete lines waiting for the plan's thread: when full, the oldest is dropped
    FEED_SPINS = 4000        // how long a log write tries for the lock before it drops its bytes instead of waiting
};

struct Watch {
    std::string text;   // the regex as the plan wrote it, what plan_log_hit is asked by
    std::regex re;
    bool hit;
};

struct Line {
    unsigned short n;
    char text[LINE_MAX_BYTES];
};

// The plan's thread alone reads and writes g_watch (arm, hit, disarm), so it needs no lock. The feed shares only
// what is below it, all under g_lock, a spin lock that every holder keeps for a memcpy at most.
std::vector<Watch> g_watch;
std::atomic<int> g_armed;          // g_watch is not empty: the one thing a log write reads when nothing is armed

std::atomic_flag g_lock = ATOMIC_FLAG_INIT;
Line g_queue[QUEUE_LINES];         // complete lines, oldest first from g_head, g_count of them (g_lock)
unsigned g_head, g_count;
char g_line[LINE_MAX_BYTES];       // the line being written, up to its newline (g_lock)
size_t g_line_n;
bool g_resync;                     // bytes were lost: what is left of the line they were part of is not a line (g_lock)
std::atomic<unsigned> g_dropped;   // lines (or writes) the queue did not keep since the wait began
std::atomic<int> g_lost;           // a write found the lock busy and dropped its bytes; the feed resyncs at the next one

// The feed does not wait for the lock for long: if the thread that holds it cannot let go (the crash handler running on
// the thread that was inside the feed, or a thread the crash report stopped), a write drops its bytes and goes on.
bool lock_try(int spins) {
    for (int i = 0; i < spins; i++) {
        if (!g_lock.test_and_set(std::memory_order_acquire)) return true;
        if (i > 16) std::this_thread::yield();
    }
    return false;
}
void lock_plan() {   // the plan's thread, where waiting is harmless
    while (!lock_try(1 << 20)) {}
}
void unlock() { g_lock.clear(std::memory_order_release); }

// Under g_lock: the line gathered so far is complete.
void queue_line() {
    if (g_count == QUEUE_LINES) {   // full: the oldest line goes
        g_head = (g_head + 1) % QUEUE_LINES;
        g_count--;
        g_dropped.fetch_add(1, std::memory_order_relaxed);
    }
    Line &q = g_queue[(g_head + g_count) % QUEUE_LINES];
    q.n = (unsigned short)g_line_n;
    memcpy(q.text, g_line, g_line_n);
    g_count++;
}

bool compile(const std::string &text, std::regex *out) {
    if (text.empty() || text.size() > REGEX_MAX) return false;
    try {
        *out = std::regex(text, std::regex::ECMAScript | std::regex::nosubs);
        return true;
    } catch (const std::regex_error &) {
        return false;
    }
}

// The terms of a condition that are log terms, each as its regex. The condition is read as plan_cond_now reads it: a
// trailing /<n> is cut at the last '/' (a regex cannot hold one: \x2f), the rest is split at '|' (\x7c) and '&' (\x26).
std::vector<std::string> log_terms(const char *cond) {
    std::string c = cond;
    size_t slash = c.rfind('/');
    if (slash != std::string::npos) c.erase(slash);
    std::vector<std::string> out;
    for (size_t at = 0; at <= c.size();) {
        size_t bar = c.find_first_of("|&", at);
        if (bar == std::string::npos) bar = c.size();
        std::string term = c.substr(at, bar - at);
        if (!term.compare(0, 4, "log:")) out.push_back(term.substr(4));
        at = bar + 1;
    }
    return out;
}

// The plan's thread: match the queued lines, oldest first, against the watches that have not matched yet. One line is
// copied out at a time, so the lock is never held across regex work.
void drain() {
    std::string line;
    for (;;) {
        lock_plan();
        if (!g_count) {
            unlock();
            return;
        }
        const Line &q = g_queue[g_head];
        line.assign(q.text, q.n);
        g_head = (g_head + 1) % QUEUE_LINES;
        g_count--;
        unlock();
        for (Watch &w : g_watch) {
            if (w.hit) continue;
            try {
                w.hit = std::regex_search(line, w.re);
            } catch (const std::regex_error &) {   // the matcher gave up (too complex): this line does not count
            }
        }
    }
}

void clear_queue() {
    lock_plan();
    g_head = g_count = 0;
    g_line_n = 0;
    g_resync = false;
    unlock();
    g_lost.store(0, std::memory_order_relaxed);
    g_dropped.store(0, std::memory_order_relaxed);
}

}  // namespace

extern "C" int plan_log_term_check(const char *term) {
    if (strncmp(term, "log:", 4)) return 0;
    std::regex re;
    return compile(term + 4, &re);
}

extern "C" int plan_log_terms(const char *cond) { return (int)log_terms(cond).size(); }

extern "C" void plan_log_arm(const char *cond) {
    std::vector<Watch> w;
    for (const std::string &t : log_terms(cond)) {
        Watch one{t, std::regex(), false};
        if (w.size() < PLAN_LOG_TERMS && compile(t, &one.re)) w.push_back(std::move(one));
    }
    g_armed.store(0, std::memory_order_release);   // the feed stops queueing while the old wait's lines are cleared
    clear_queue();   // lines (and half a line) from before the wait are not lines written after it began
    g_watch = std::move(w);
    g_armed.store(!g_watch.empty(), std::memory_order_release);
}

extern "C" int plan_log_hit(const char *regex) {
    if (!g_armed.load(std::memory_order_acquire)) return 0;
    drain();
    for (const Watch &w : g_watch)
        if (w.text == regex) return w.hit;
    return 0;
}

extern "C" void plan_log_disarm(void) {
    bool was = g_armed.exchange(0, std::memory_order_acq_rel) != 0;
    g_watch.clear();
    unsigned dropped = g_dropped.load(std::memory_order_relaxed);
    clear_queue();
    // Said here, on the plan's thread, once the feed is off: the line cannot be fed back into a wait
    if (was && dropped) rt_log("plan: log lines dropped %u", dropped);
}

extern "C" void test_plan_log_feed(const char *p, size_t n) {
    if (!g_armed.load(std::memory_order_acquire)) return;
    if (!lock_try(FEED_SPINS)) {
        g_dropped.fetch_add(1, std::memory_order_relaxed);
        g_lost.store(1, std::memory_order_relaxed);
        return;
    }
    if (g_lost.exchange(0, std::memory_order_relaxed)) g_resync = true, g_line_n = 0;
    while (n) {
        const char *nl = (const char *)memchr(p, '\n', n);
        size_t take = nl ? (size_t)(nl - p) : n;
        if (!g_resync && g_line_n < LINE_MAX_BYTES) {   // a longer line is matched by its start
            size_t room = LINE_MAX_BYTES - g_line_n;
            size_t k = take < room ? take : room;
            memcpy(g_line + g_line_n, p, k);
            g_line_n += k;
        }
        if (!nl) break;
        if (g_resync) g_resync = false;
        else queue_line();
        g_line_n = 0;
        p = nl + 1;
        n -= take + 1;
    }
    unlock();
}

extern "C" void plan_log_check_hold(int on) {
    if (on) lock_plan();
    else unlock();
}
