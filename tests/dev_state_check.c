// runtime/dev_state.c on a fake game: when XCX_DEV_STATE's file is applied to a load, written as log lines to stdout
// for tests/dev_state_test.py. No game: the main module, the game data object and the flag store are buffers here (the
// file writes them through plain pointers), and the thread is not started: the test calls its look and the game's load
// step itself, in the orders they can meet in.
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../runtime/host.h"
#undef RT_ADDRESS_LIMIT
#define RT_ADDRESS_LIMIT (1ull << 63)   // this process's own pointers are above the guest's limit
#include "../runtime/dev_state.c"

static uint8_t mem_main[0x2000000], gd[GAME_DATA_SIZE], store_mem[STORE_SIZE];
static uint64_t chain[2];   // [[[main + STORE_PTR] + 8]]
static const char *text;    // the state file

int plat_mem_read(uint64_t a, void *out, size_t n) { return a ? memcpy(out, (void *)(uintptr_t)a, n), 1 : 0; }
int plat_mem_readable(uint64_t a, uint64_t n) { return (void)n, a != 0; }
int plat_mem_state(uint64_t a, uint64_t limit, uint64_t *end) { return (void)a, *end = limit, PLAT_PROT_RW; }
int mem_frozen(uint64_t a) { return (void)a, 0; }
uint64_t plat_now_ns(void) { return 0; }
void plat_sleep_ms(uint32_t ms) { (void)ms; }
int plat_thread_spawn(PlatThreadFn fn, void *arg, const char *name, size_t stack) {
    return (void)fn, (void)arg, (void)name, (void)stack, 1;
}
static int locked;
void plat_mutex_lock(PlatMutex *m) {
    (void)m;
    if (locked++) printf("LOCKED TWICE\n");
}
void plat_mutex_unlock(PlatMutex *m) { (void)m, locked--; }
static int off;   // no XCX_DEV_STATE
size_t plat_getenv(const char *name, char *out, size_t cap) {
    if (off || strcmp(name, "XCX_DEV_STATE")) return 0;
    return (size_t)snprintf(out, cap, "x.txt");
}
uint8_t *plat_file_read(const char *path, uint64_t *size) {
    (void)path;
    return *size = strlen(text), (uint8_t *)strdup(text);
}
const char rt_game_name[] = "2.0.0";
static RtLoaded main_module = {.name = "main"};
const RtLoaded *ldr_module(int i) { return i == 0 ? &main_module : NULL; }
void rt_log(const char *fmt, ...) {
    if (!strncmp(fmt, "dev_state: applied", 18) && !locked) printf("UNLOCKED\n");   // a pass without look_lock
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}
void rt_fatal(const char *fmt, ...) { printf("FATAL %s\n", fmt), exit(1); }

static void save(void) {   // what a save holds, whatever the file changed since: scenario 1, no mission, 7 accepted
    memset(store_mem + 0x5800, 0, 4), store_mem[0x5802] = 1;
    memset(store_mem + 0x2000, 0, 4);
    memset(gd + ACCEPTED, 0, 20);
    gd[ACCEPTED] = 7;
    memcpy(gd + ACCEPTED_COUNT, &(uint32_t){1}, 4);
}
static void load(uint32_t seed) {   // the game writes a whole save, with 200 words that differ from the last one's
    save();
    for (uint32_t k = 0; k < 200; k++) memcpy(store_mem + 0x100 + k * 4, &(uint32_t){seed + k}, 4);
}
static void look1(void) {   // the thread's look
    plat_mutex_lock(&look_lock);
    look(ldr_module(0)->base, 0);
    plat_mutex_unlock(&look_lock);
}
static void step(void) {   // the game's load step: the hook, then its copy of the accepted list, the one a save keeps
    uint32_t n;
    uint16_t ids[8];
    rt_dev_state_load(NULL);
    memcpy(&n, gd + ACCEPTED_COUNT, 4), memcpy(ids, gd + ACCEPTED, sizeof ids);
    printf("copied");
    for (uint32_t k = 0; k < n && k < 8; k++) printf(" %u", ids[k]);
    printf("\n");
}
static void file_is(const char *t) { nsettings = 0, text = t, dev_state_start(); }

int main(void) {
    main_module.base = (uint64_t)(uintptr_t)mem_main;
    uint64_t p = (uint64_t)(uintptr_t)chain, g = (uint64_t)(uintptr_t)gd, s = (uint64_t)(uintptr_t)store_mem;
    memcpy(mem_main + STORE_PTR, &p, 8), memcpy(mem_main + GAME_DATA, &g, 8);
    static uint64_t to_store;
    to_store = s, chain[1] = (uint64_t)(uintptr_t)&to_store;

    printf("== off\n");
    off = 1, dev_state_start(), save(), step();
    off = 0, file_is("scenario=5\nflag:2:7=1\naccept=300\naccept=301\n");

    printf("== the step before any look\n");
    load(1000), step(), look1(), look1(), look1();
    printf("== the step between the load and the quiet looks\n");
    load(2000), look1(), step(), look1(), look1(), look1();
    printf("== the step once the thread has applied the file\n");
    load(3000), look1(), look1(), look1(), step();
    printf("== the same save again\n");   // only the file's own values differ: too few words for the thread to see a load
    save(), look1(), look1(), look1(), step();
    printf("== no step at all\n");
    load(4000), look1(), look1(), look1();
    printf("== the game fills the accepted list after the thread's pass\n");
    load(5000), look1(), look1(), look1(), save(), step();
    printf("== no store\n");
    chain[1] = 0, load(6000), look1(), step();
    chain[1] = (uint64_t)(uintptr_t)&to_store;
    printf("== no mission in the file\n");
    file_is("scenario=5\n"), load(7000), step();
    printf("== one mission, already accepted\n");
    file_is("accept=7\n"), load(8000), step();
    printf("== three missions\n");
    file_is("accept=300\naccept=301\naccept=302\n"), load(9000), look1(), look1(), look1(), step();
    printf("== a list written again, twice\n");
    file_is("accepted=clear\naccept=301\naccept=300\n"), load(10000), look1(), look1(), look1(), step();
    printf("== a mission taken out\n");
    file_is("unaccept=7\naccept=300\n"), load(11000), look1(), look1(), look1(), step();
    return locked;
}
