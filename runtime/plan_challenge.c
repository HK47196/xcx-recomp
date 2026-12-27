// The test plan's challenges line (plan_challenge.h).
#include "plan_challenge.h"

#include <stdio.h>
#include <string.h>

#include "battle_actors.h"
#include "host.h"
#include "input.h"
#include "input_map.h"

enum { OFF, MISS, GOOD, PERFECT };
static const char *const kWords[] = {"off", "miss", "good", "perfect"};
static const char *const kResults[] = {[CHALLENGE_MISS] = "missed", [CHALLENGE_GOOD] = "good", [CHALLENGE_PERFECT] = "perfect"};

// Frames: the answer's B down; how long after a result what it gives is looked for; how long lines wait for the end of one
// challenge without a ring to read, and at all (a whole one takes about 90). Meant for 60 fps, as a plan's frames are.
enum { B_DOWN_FOR = 4, REWARD = 45, WAIT_BLIND = 60, WAIT_MOST = 180 };

typedef struct { int have; uint32_t now; } Value;   // have 0: it could not be read

static struct {
    int live, want;                  // a challenges line was reached; its word
    enum { NONE, RUNS, JUDGED } on;  // the challenge the log is at
    int count, got[3];               // the plan's challenges, and by result
    uint64_t since, judged;          // the frames it came up and got its result
    float last, fall;                // the ring's time a frame ago, and what the last frame that moved it took off
    float pressed;                   // its time when the answer went down, -1 not yet
    const char *no_press;            // why it did not when it was due
    uint64_t b_up;                   // the frame the answer's B is let go, 0 not held
    int b_ours;                      // it is down, or was let go in this frame
    int waits, blind, over;          // frames lines have waited for this one; of them without a ring, in a row; it is judged
    int keeps;                       // lines wait in this frame
    Value hp, tp, morale;            // the leader's and the squad's, a frame ago
} g;

int plan_challenge_word(const char *word) {
    for (int i = OFF; i <= PERFECT; i++)
        if (!strcmp(word, kWords[i])) return i;
    return -1;
}

void plan_challenge_set(int word) {
    g.live = 1, g.want = word;
    rt_log("menu: test challenges %s%s", kWords[word], battle_actors_available() ? "" : ": not on this game version (2.0.0 only)");
}

// As soon as the ring is in the time that gives the answer asked for (a good one: the part after the perfect one, which is
// the longer). A press is judged at the second update after it goes down, by the time left before that update: always later
// than now, never earlier, so a frame of any length has the most room here. One judged after the ring's end would be none.
static int due(const BattleChallenge *c) {
    return g.want >= GOOD && c->closing && c->left <= (g.want == PERFECT ? 12.0f : 6.9f) && c->left >= c->step;
}

// Lines wait for the end of a challenge, but never for good.
static int keeps(const BattleChallenge *c) {
    if (!c->up || (g.over && c->kind && c->result < 0)) g.waits = g.blind = g.over = 0;   // or the next one, right behind
    if (!c->up || g.want == OFF) return 0;
    if (c->result >= 0) g.over = 1;
    g.blind = c->kind ? 0 : g.blind + 1;   // as g.on's challenge stays the same one meanwhile
    g.waits++;
    if (g.blind == WAIT_BLIND + 1) rt_log("menu: test challenge: no ring can be read for %d frames; the lines go on", WAIT_BLIND);
    else if (g.waits == WAIT_MOST + 1) rt_log("menu: test challenge: one is up for over %d frames; the lines go on", WAIT_MOST);
    return g.blind <= WAIT_BLIND && g.waits <= WAIT_MOST;
}

static const char *put(char s[16], Value v) {
    if (v.have) snprintf(s, 16, "%u", v.now);
    else snprintf(s, 16, "?");
    return s;
}

// What the leader's HP and TP and the squad's morale do right after a result. A hit taken is not logged by itself.
static void rewards(uint64_t frame, uint64_t leader) {
    uint32_t n, m, level;
    float secs = 0;
    Value hp = {0, 0}, max = {0, 0}, tp = {0, 0}, morale = {0, 0};
    if (battle_actor_hp(leader, &n, &m)) hp = (Value){1, n}, max = (Value){1, m};
    if (battle_actor_tp(leader, &n)) tp = (Value){1, n};
    if (battle_morale(&level, &secs)) morale = (Value){1, level};
    const int more = (hp.have && g.hp.have && hp.now > g.hp.now) || (tp.have && g.tp.have && tp.now != g.tp.now) ||
                     (morale.have && g.morale.have && morale.now != g.morale.now);
    char a[7][16];
    if (g.on == JUDGED && more)
        rt_log("menu: test challenge %d: %d frames after its result hp %s to %s of %s, tp %s to %s, morale %s to %s (%.0f s)",
               g.count, (int)(frame - g.judged), put(a[0], g.hp), put(a[1], hp), put(a[6], max), put(a[2], g.tp), put(a[3], tp),
               put(a[4], g.morale), put(a[5], morale), (double)secs);
    if (hp.have) g.hp = hp;   // a value that can't be read for a frame is compared with the one before
    if (tp.have) g.tp = tp;
    if (morale.have) g.morale = morale;
}

static void let_go(void) {
    if (g.b_up) input_fake_pad_button(B_B, 0);
    g.b_up = 0;
}

void plan_challenge_frame(uint64_t frame, const char *no_press) {
    BattleChallenge c;
    if (!g.live) return;
    g.b_ours = g.b_up != 0;
    if (g.b_up && frame >= g.b_up) let_go();
    g.keeps = 0;
    if (!battle_challenge(&c)) return;
    g.keeps = keeps(&c);
    if (g.on == RUNS && !c.up) {   // a ring that can't be read for a moment is still the same one
        rt_log("menu: test challenge %d: gone without a result", g.count);
        g.on = NONE;
    }
    const uint64_t leader = g.on != NONE || c.kind ? battle_actor_leader() : 0;
    if (g.on != RUNS && c.kind && c.result < 0) {
        char what[48] = "";
        uint32_t cue;
        if (c.kind == CHALLENGE_SOUL && battle_soul_cue(leader, &cue) && cue) snprintf(what, sizeof what, ", a Soul Challenge by cue %u", cue);
        else if (c.kind == CHALLENGE_SOUL) snprintf(what, sizeof what, ", a Soul Challenge");
        g.on = RUNS, g.count++, g.since = frame, g.pressed = -1, g.no_press = NULL, g.last = 0;
        g.fall = c.step / 2, g.hp = g.tp = g.morale = (Value){0, 0};
        rt_log("menu: test challenge %d: up at frame %llu, kind %d%s", g.count, (unsigned long long)frame, c.kind, what);
    }
    const float before = g.last;   // the time the game judged by, when this frame has the result
    if (c.closing && g.last > c.left) g.fall = g.last - c.left;
    g.last = c.closing ? c.left : 0;
    if (g.on == RUNS && g.pressed < 0 && due(&c)) {
        if (no_press) g.no_press = no_press;
        else if (!input_fake_pad_button(B_B, 1)) g.no_press = "no fake pad, or no button on it gives B";
        else g.pressed = c.left, g.b_up = frame + B_DOWN_FOR, g.b_ours = 1;
    }
    if (g.on == RUNS && c.result >= 0) {
        char press[64];
        if (g.pressed >= 0) snprintf(press, sizeof press, "pressed at %.1f", (double)g.pressed);
        else snprintf(press, sizeof press, "no press%s%s", g.no_press ? ": " : "", g.no_press ? g.no_press : "");
        g.on = JUDGED, g.judged = frame, g.got[c.result]++;
        rt_log("menu: test challenge %d: %s after %d frames, %s, judged at %.1f", g.count, kResults[c.result],
               (int)(frame - g.since), press, (double)(before > 0 ? before : c.left + g.fall));
    }
    if (g.on == JUDGED && frame - g.judged > REWARD) g.on = NONE;
    if (g.on != NONE) rewards(frame, leader);
}

int plan_challenge_keeps(int bit) {
    if (bit == B_B && g.b_ours) return 1;   // pressed again at once it would be one long press to the game
    return g.keeps && bit != B_A && bit != B_LEFT && bit != B_RIGHT && bit != B_UP && bit != B_DOWN;
}

void plan_challenge_end(void) {
    let_go();
    g.keeps = 0;
    if (g.live)
        rt_log("menu: test challenges: %d in all: %d perfect, %d good, %d missed", g.count, g.got[CHALLENGE_PERFECT],
               g.got[CHALLENGE_GOOD], g.got[CHALLENGE_MISS]);
}
