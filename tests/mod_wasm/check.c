// The mod runtime with Lua and WebAssembly mods side by side on made-up game events, for tests/mod_wasm_test.py.
//   check <mods folder> <events> <seed> [author seed]
//   (XCX_CHECK_EARLY=1: the game has not started yet when the mods do)
//   check <mods folder> again <times>          the runtime started and stopped so often: how much memory stays behind
// What each mod does to the game is counted: a line a mod with its calls and a hash of them in order.
#include "mod_runtime.c"
#include <stdarg.h>
#include <time.h>

static struct { char id[65]; unsigned calls; uint64_t hash; } done[MOD_LIMIT];
static void did(const char *owner, const char *what, uint32_t a, uint32_t b) {
    int i = 0;
    while (done[i].id[0] && strcmp(done[i].id, owner)) i++;
    if (!done[i].id[0]) snprintf(done[i].id, sizeof done[i].id, "%s", owner), done[i].hash = 0xcbf29ce484222325ull;
    char line[200];
    const int n = snprintf(line, sizeof line, "%s %u %u", what, a, b);
    for (int k = 0; k < n; k++) done[i].hash = (done[i].hash ^ (uint8_t)line[k]) * 0x100000001b3ull;
    done[i].calls++;
}

// ---- The game side (mod_game.h)
static const char *const kinds[] = {"", "enemy.defeated", "save.loaded", "zone.entered", "fast.traveled", "party.wiped", "zone.moved", "city.entered"};
enum { DEFEAT = 1, LOAD, ZONE, TRAVEL, WIPE, KINDS = 8 };
static uint32_t rng, seqs[KINDS], clock_ms;
static long left;
int mod_game_kind(const char *name) {
    for (int i = 1; i < KINDS; i++) if (!strcmp(kinds[i], name)) return i;
    return 0;
}
void mod_game_want(int kind) { (void)kind; }
uint64_t mod_game_now_ns(void) { return (uint64_t)(clock_ms += 40) * 1000000u; }
void mod_game_set_wake(void (*w)(void)) { (void)w; }
void mod_game_delivered(const ModGameEvent *e) { (void)e; }
int mod_game_take(ModGameEvent *e) {
    if (!left) return 0;
    left--;
    rng ^= rng << 13, rng ^= rng >> 17, rng ^= rng << 5;
    const uint32_t r = rng % 1000;
    memset(e, 0, sizeof *e);
    e->kind = r < 800 ? DEFEAT : r < 960 ? TRAVEL : r < 975 ? ZONE : r < 990 ? WIPE : LOAD;
    snprintf(e->name, sizeof e->name, "%s", kinds[e->kind]);
    e->seq = ++seqs[e->kind], e->fired_ns = (uint64_t)(clock_ms += 10) * 1000000u;
    if (e->kind == DEFEAT) e->n = 3, strcpy(e->field[0], "row"), strcpy(e->field[1], "family"), strcpy(e->field[2], "kind"), e->value[0] = 2000 + r, e->value[1] = 600 + r % 40, e->value[2] = 700 + r % 37;
    if (e->kind == ZONE) e->n = 2, strcpy(e->field[0], "zone"), strcpy(e->field[1], "from"), e->value[0] = 1500 + r % 7, e->value[1] = 1500;
    return 1;
}
int mod_game_flag(const char *o, const char *name, uint32_t v) { return did(o, name, v, 1), 1; }
int mod_game_give(const char *o, uint32_t t, uint32_t id, uint32_t n) { return did(o, "give", t * 10000 + id, n), 1; }
int mod_game_toast(const char *o, const char *text) { return did(o, text, 0, 2), 1; }
int mod_game_flag_get(const char *o, const char *name, uint32_t *v) { return (void)o, *v = 7, !strcmp(name, "badge"); }
int mod_game_value_get(const char *o, const char *name, uint32_t *v) { return (void)o, *v = 3, !strcmp(name, "kills"); }
int mod_game_saved_version(const char *o, char *out, int cap) { return (void)o, (void)out, (void)cap, 0; }
int mod_game_let_in(const char *o) { return strcmp(o, "refused") != 0; }
uint32_t mod_game_let_in_generation(void) { return 1; }
int mod_game_question(const char *name) { return !strcmp(name, "chest-bonus"); }
int mod_game_answer(const char *o, const char *name, uint32_t v) { return (void)o, (void)v, mod_game_question(name) ? 1 : -1; }
void mod_game_answers_drop(const char *o) { (void)o; }

// ---- The game has started: 0 until the mods have (main)
static int ready;
int mod_capabilities_ready(void) { return ready; }

// ---- The mod's page: "power" is a slider that goes from 1 to 2 halfway, "way" a list on its second choice, "loud" is on, and "later" is 5 now and 6
// from the next start on
static uint32_t pages = 1;
uint32_t mod_data_pages_version(void) { return pages; }
int mod_data_page(const char *folder, ModView *v) {
    (void)folder;
    memset(v, 0, sizeof *v), v->field_count = 4;
    strcpy(v->fields[0].id, "power"), v->fields[0].type = MOD_INTEGER, v->fields[0].value = (int)pages;
    strcpy(v->fields[1].id, "way"), v->fields[1].type = MOD_ENUM, v->fields[1].value = 1;
    strcpy(v->fields[2].id, "loud"), v->fields[2].type = MOD_BOOL, v->fields[2].value = 1;
    strcpy(v->fields[3].id, "later"), v->fields[3].type = MOD_INTEGER, v->fields[3].next_start = 1, v->fields[3].start_value = 5, v->fields[3].value = 6;
    return 1;
}

// The same page as Lua sees it.
static int declared(const char *mod) { return (void)mod, 1; }
static int page_value(const char *mod, const char *field, int *type, int *value, char *option, size_t cap) {
    ModView v;
    mod_data_page(mod, &v), (void)option, (void)cap;
    if (strcmp(field, "power")) return 0;
    return *type = MOD_INTEGER, *value = v.fields[0].value, 1;
}
void rt_mods_shutdown(void) {}
static void report(const char *s) { puts(s); }
static int never(void) { return 0; }
static double now(void) { struct timespec t; timespec_get(&t, TIME_UTC); return (double)t.tv_sec * 1e9 + (double)t.tv_nsec; }
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
static long long taken(void) {   // bytes this process has from the PC
    PROCESS_MEMORY_COUNTERS c = {.cb = sizeof c};
    return K32GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c) ? (long long)c.PagefileUsage : 0;
}
#else
#include <unistd.h>
static long long taken(void) {
    long long all = 0, data = 0;
    FILE *f = fopen("/proc/self/statm", "r");
    if (f && fscanf(f, "%lld %*d %*d %*d %*d %lld", &all, &data) != 2) data = 0;
    if (f) fclose(f);
    return data * sysconf(_SC_PAGESIZE);
}
#endif
static void quiet(const char *s) { (void)s; }
static int again(const char *mods, int times) {
    long long before = 0;
    int ran = 0;
    for (int i = -10; i < times; i++) {   // the first ones fill what is kept for good
        if (!i) before = taken();
        ModPlan *plan = mod_packages_read(mods, quiet);
        if (!plan) return 1;
        ModRuntime *rt = mod_runtime_start(plan, quiet, never);
        for (int k = 0; k < rt->count; k++) ran += i >= 0 && rt->states[k].initialized;
        mod_runtime_stop(rt), mod_packages_free(plan);
    }
    return printf("again: %d started, %lld KB left\n", ran, (taken() - before) >> 10), 0;
}

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    if (!strcmp(argv[2], "again")) return mod_wasm_init(), mod_page_hooks(declared, page_value), again(argv[1], atoi(argv[3]));
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);
    const long events = atol(argv[2]);
    rng = (uint32_t)atoi(argv[3]) * 2654435761u | 1;
    if (argc > 4) mod_runtime_author((unsigned)atoi(argv[4]));
    mod_wasm_init(), mod_page_hooks(declared, page_value);
    ModPlan *plan = mod_packages_read(argv[1], report);
    if (!plan) return puts("no runtime"), 0;
    ready = !getenv("XCX_CHECK_EARLY");
    ModRuntime *rt = mod_runtime_start(plan, report, never);
    while (mod_runtime_event(rt, never)) {}
    ready = 1;
    double worst = 0;
    const double t0 = now();
    for (int half = 0; half < 2; half++) {
        left = events / 2;
        for (int idle = 0; idle < 64;) {
            const double t = now();
            idle = mod_runtime_actions(rt, never) ? 0 : idle + 1;
            const double took = now() - t;
            if (took > worst) worst = took;
        }
        pages = 2;   // a setting changes
        mod_runtime_actions(rt, never);
    }
    printf("time: %.0f ns an event, slowest batch %.0f us\n", (now() - t0) / (double)(events ? events : 1), worst / 1000);
    for (int i = 0; i < MOD_LIMIT && done[i].id[0]; i++)
        printf("did: %s %u calls %016llx\n", done[i].id, done[i].calls, (unsigned long long)done[i].hash);
    mod_runtime_stop(rt), mod_packages_free(plan);
    return 0;
}
