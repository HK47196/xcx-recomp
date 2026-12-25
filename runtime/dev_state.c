// Dev state: puts a loaded save into the story, mission and flag state a test needs (XCX_DEV_STATE=<file>), so a
// mission step can be reached from any save without a reporter's save. Off without the variable; a development aid, not
// a player feature, so it has no xcx.ini key and no menu entry.
//
// The game keeps this state in its flag store, the same store its scripts read and write (natives getFlag1..16,
// setFlag1..16, getScenario, setScenario) and its conditions test (FLD_GameCondition). The store's get and set are
// main+0xc96d0 and main+0xc94a0 (width in bits, index[, value, notify]); both reach the store through three pointers
// from main+0x1F94DF8 ([[[main+0x1F94DF8] + 8]]), which lands inside the game data object (main+0x1DC1408) at +0x72E78.
// One array per width, each value packed into 32-bit words from the start of its array:
//   1 bit at +0x0, 2 bits at +0x2000, 4 bits at +0x2800, 8 bits at +0x3800, 16 bits at +0x5800, 32 bits at +0x6800.
// The story's progress (getScenario) is 16-bit value 1. A mission's state is a 2-bit value: the quest natives
// (main+0xd4020 sets, main+0xd5cbc tests) take its index from the mission's FLD_questlist row, column 0x14732b85 on a
// mission's own row and 0x917bcbe4 on a step row (a step row has a parent, prt_quest_id). 0 is not taken, 1 taken, 2
// done, 3 (seen on steps of a branch), as the conditions compare it (FLD_ConditionList_Quest min..max).
// FLD_ConditionList_Flag rows test a value of their width type (1, 2 or 4 bits) at an index.
//
// The file has one setting per line; '#' starts a comment:
//   scenario=<n>                 the story's progress (16-bit value 1)
//   flag:<bits>:<index>=<value>  bits 1, 2, 4, 8, 16 or 32; a mission's state is flag:2:<its index>
//   accept=<mission id>          adds the mission (FLD_questlist row) to the accepted list unless it is there
//   unaccept=<mission id>        takes the mission out of the accepted list (a finished mission left in it is
//                                finished again by the game when its state goes back to taken)
//   accepted=clear               empties the accepted list; accept= lines after it refill it in their order
//                                (the three accepted list lines: the 2.0.0 game only, as the list's address is
//                                that build's)
//   data:zero:<hex offset>:<hex length>   zeroes that range of the game data object (below GAME_DATA_SIZE; the 2.0.0
//                                game only), such as a list the file then writes again
//   data:<hex offset>:u8|u16|u32=<value>   writes a field of the game data object (main+0x1DC1408, flag_store.h
//                                GAME_DATA) itself, at that offset (below GAME_DATA_SIZE, a multiple of the width),
//                                such as a character's level or a count the store does not hold; the value decimal
//                                or 0x hex. data:<hex offset>:u8|=<value> (also u16|=, u32|=) sets those bits and
//                                keeps the others. A plain write of memory: what reads the field later sees it,
//                                nothing is told it changed. The 2.0.0 game only: on another build they are left
//                                out (logged), as the object's address is that build's
// xcx-db's tools/state_for.py writes such a file for a mission step, with each mission's index looked up.
//
// When: each time a save loads, by two callers:
//   - a thread. It looks at the store every POLL_MS and takes LOAD_WORDS or more changed words in one look, or a store
//     that moved, for a load (play changes a few values); it applies the file QUIET_LOOKS looks after the last one.
//   - the game's own load step (rt_dev_state_load, an entry hook on main+0x40ab40, recomp/dev_warp.py; the 2.0.0 game
//     only), on the game's thread. The step copies the accepted list to the quest manager's (main+0x41c860), and the
//     game writes that copy back at every save, so a mission accepted after the copy is lost. The hook holds the step
//     while the thread is still writing, then applies the file itself: that covers a load the thread has not got to,
//     and one too small for it to see (the same save again). After the thread's pass that normally changes only what
//     the file itself writes more than once (a range it zeroes, a list it clears), and puts back what the game
//     changed in between.
// Both hold look_lock. The writes are the store's own, without the set function's notifications, so the game sees the
// values when it next reads them (a field load, a condition check). Loading a save again applies the file again, so
// progress made in the session is reset by a load. Each write is logged with the value it replaced (at the load step
// only the ones that change something).
//
// XCX_DEV_STATE_TRACE=1 logs every store change seen in play (up to TRACE_MAX a look), as "flag <bits>:<index> a -> b":
// what accepting a mission or finishing a step writes. It works without XCX_DEV_STATE.
// XCX_DEV_STATE_DUMP=<dir> writes the game data object to <dir>/gd_<s>.bin and the quest manager to
// <dir>/qm_<s>.bin every DUMP_MS, for comparing moments.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dev_state.h"
#include "flag_store.h"
#include "host.h"
#include "platform/platform.h"

extern const char rt_game_name[];

#define POLL_MS 20
#define QUIET_LOOKS 2          // looks without a load before the file is applied
#define TRACE_MAX 32
#define MAX_SETTINGS 16384  // room for a whole save's state as its non-zero values: a save sets far fewer than the
                            // store's 8192 2-bit and 8192 4-bit values (tools/state_log.py reads this number)
#define DATA_ZERO 99u      // Setting.bits for data:zero: index = the offset, value = the length
#define DUMP_SIZE GAME_DATA_SIZE
#define DUMP_MS 10000
#define QUEST_MANAGER 0x1DFC440u   // main + this: the quest manager's pointer (main+0xd4020 reads it)
#define QM_SIZE 0x10000u

#define DATA_BITS 100u   // Setting.bits for a data: line: this plus the width in bytes (plus DATA_OR for |=); index =
#define DATA_OR 10u      // the offset

typedef struct { uint32_t bits, index, value; } Setting;   // bits 0: accept mission <value>; above DATA_BITS: data:
typedef struct { uint32_t bits, off, count; } Region;

static const Region regions[] = FLAG_REGIONS;
enum { REGIONS = sizeof regions / sizeof regions[0] };

static Setting settings[MAX_SETTINGS];
static int nsettings;
static int trace;
static char file[1024];
static char dump_dir[1024];   // XCX_DEV_STATE_DUMP: the game data object written here every DUMP_MS

static const Region *region_of(uint32_t bits) {
    for (int i = 0; i < REGIONS; i++)
        if (regions[i].bits == bits) return &regions[i];
    return NULL;
}

// The region a store word (byte offset) belongs to.
static const Region *region_at(uint32_t off) {
    for (int i = REGIONS - 1; i >= 0; i--)
        if (off >= regions[i].off) return &regions[i];
    return &regions[0];
}

static uint32_t field_get(uint32_t word, uint32_t bits, uint32_t shift) {
    return bits == 32 ? word : (word >> shift) & ((1u << bits) - 1);
}

static int hex_digit(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

// A data: line's value: decimal, or hex after 0x; no sign. 0 when there is none.
static int value_of(const char *s, uint64_t *v, char **end) {
    int hex = s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
    if (hex ? !hex_digit(s[2]) || (s[2] == '0' && (s[3] == 'x' || s[3] == 'X')) : !(s[0] >= '0' && s[0] <= '9'))
        return 0;
    *v = strtoull(hex ? s + 2 : s, end, hex ? 16 : 10);
    return 1;
}

static int parse(const char *path) {
    uint64_t size = 0;
    uint8_t *text = plat_file_read(path, &size);
    if (!text) return rt_log("dev_state: cannot read %s", path), 0;
    char *s = malloc(size + 1);
    if (!s) rt_fatal("dev_state: out of memory");
    memcpy(s, text, size);
    s[size] = 0;
    free(text);
    int line_no = 0, bad = 0;
    for (char *line = s, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        line_no++;
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        size_t n = strlen(p);
        while (n && (p[n - 1] == ' ' || p[n - 1] == '\t' || p[n - 1] == '\r')) p[--n] = 0;
        if (!*p) continue;
        Setting st = {0};
        char *end = NULL;
        if (!strncmp(p, "scenario=", 9)) {
            st = (Setting){16, 1, (uint32_t)strtoul(p + 9, &end, 0)};
        } else if ((!strncmp(p, "accept=", 7) || !strcmp(p, "accepted=clear") || !strncmp(p, "unaccept=", 9)) &&
                   strcmp(rt_game_name, "2.0.0")) {
            rt_log("dev_state: %s:%d: accepted list lines need the 2.0.0 game, left out: %s", path, line_no, p);
            bad++;
            continue;
        } else if (!strncmp(p, "accept=", 7)) {
            st = (Setting){0, 0, (uint32_t)strtoul(p + 7, &end, 0)};
        } else if (!strcmp(p, "accepted=clear")) {
            st = (Setting){0, 2, 1};
            end = p + strlen(p);
        } else if (!strncmp(p, "unaccept=", 9)) {
            st = (Setting){0, 1, (uint32_t)strtoul(p + 9, &end, 0)};
        } else if (!strncmp(p, "data:zero:", 10)) {   // data:zero:<hex offset>:<hex length>
            if (strcmp(rt_game_name, "2.0.0")) {
                rt_log("dev_state: %s:%d: data lines need the 2.0.0 game, left out: %s", path, line_no, p);
                bad++;
                continue;
            }
            char *t = NULL;
            uint64_t off = hex_digit(p[10]) ? strtoull(p + 10, &t, 16) : ~0ull, len = 0;
            end = NULL;
            if (t && *t == ':' && hex_digit(t[1])) len = strtoull(t + 1, &end, 16);
            if (end && !*end && len && off < DUMP_SIZE && len <= DUMP_SIZE - off) {
                if (nsettings == MAX_SETTINGS) {
                    rt_log("dev_state: %s: more than %d settings, the rest are left out", path, MAX_SETTINGS);
                    break;
                }
                settings[nsettings++] = (Setting){DATA_ZERO, (uint32_t)off, (uint32_t)len};
                continue;
            }
            end = NULL;
        } else if (!strncmp(p, "data:", 5)) {   // data:<hex offset>:<type>[|]=<value>
            if (strcmp(rt_game_name, "2.0.0")) {
                rt_log("dev_state: %s:%d: data lines need the 2.0.0 game, left out: %s", path, line_no, p);
                bad++;
                continue;
            }
            char *t = NULL;
            uint64_t off = hex_digit(p[5]) ? strtoull(p + 5, &t, 16) : ~0ull;
            uint32_t w = 0, ored = 0;
            end = NULL;
            if (t && *t == ':') {
                t++;
                w = !strncmp(t, "u8", 2) ? 1 : !strncmp(t, "u16", 3) ? 2 : !strncmp(t, "u32", 3) ? 4 : 0;
                char *eq = w ? t + (w == 1 ? 2 : 3) : NULL;
                if (eq && eq[0] == '|' && eq[1] == '=') ored = 1, eq++;
                uint64_t v = 0;
                if (eq && *eq == '=' && value_of(eq + 1, &v, &end)) {
                    if ((w < 4 && v >> (w * 8)) || v >> 32 || off >= DUMP_SIZE || DUMP_SIZE - off < w || off % w)
                        end = NULL;
                    else st = (Setting){DATA_BITS + (ored ? DATA_OR : 0) + w, (uint32_t)off, (uint32_t)v};
                }
            }
            if (end && !*end) {
                if (nsettings == MAX_SETTINGS) {
                    rt_log("dev_state: %s: more than %d settings, the rest are left out", path, MAX_SETTINGS);
                    break;
                }
                settings[nsettings++] = st;
                continue;
            }
            end = NULL;
        } else if (!strncmp(p, "flag:", 5)) {
            st.bits = (uint32_t)strtoul(p + 5, &end, 0);
            if (*end == ':') st.index = (uint32_t)strtoul(end + 1, &end, 0);
            if (*end == '=') st.value = (uint32_t)strtoul(end + 1, &end, 0);
            else end = NULL;
        }
        const Region *r = st.bits ? region_of(st.bits) : &regions[0];
        if (!end || *end || !r || st.index >= r->count || (st.bits && st.bits < 32 && st.value >> st.bits) ||
            (!st.bits && (!st.value || st.value > 0xFFFF))) {
            rt_log("dev_state: %s:%d: not understood: %s", path, line_no, p);
            bad++;
            continue;
        }
        if (nsettings == MAX_SETTINGS) {
            rt_log("dev_state: %s: more than %d settings, the rest are left out", path, MAX_SETTINGS);
            break;
        }
        settings[nsettings++] = st;
    }
    free(s);
    rt_log("dev_state: %s: %d settings%s", path, nsettings, bad ? ", some lines not understood" : "");
    return nsettings > 0;
}

static uint64_t store_address(uint64_t main_base) {
    uint64_t p = 0;
    if (!plat_mem_read(main_base + STORE_PTR, &p, 8) || !p || p >= RT_ADDRESS_LIMIT) return 0;
    if (!plat_mem_read(p + 8, &p, 8) || !p || p >= RT_ADDRESS_LIMIT) return 0;
    if (!plat_mem_read(p, &p, 8) || !p || p >= RT_ADDRESS_LIMIT) return 0;
    return plat_mem_readable(p, STORE_SIZE) ? p : 0;
}

// One flag store value (bits 1, 2, 4, 8, 16 or 32 at index), for the test plan's until / press / skipif conditions
// (ui/menu.cpp plan_term), read as the game holds it now. 1 when read; the 2.0.0 game only, as the store's address is
// that build's.
int dev_state_flag(uint32_t bits, uint32_t index, uint32_t *out) {
    const Region *r = region_of(bits);
    if (!r || index >= r->count || strcmp(rt_game_name, "2.0.0")) return 0;
    uint64_t store = store_address(ldr_module(0)->base);
    if (!store) return 0;
    uint32_t bit = index * bits, word;
    if (!plat_mem_read(store + r->off + (bit / 32) * 4u, &word, 4)) return 0;
    *out = field_get(word, bits, bit % 32);
    return 1;
}

int dev_state_flag_ok(uint32_t bits, uint32_t index, uint32_t value) {
    const Region *r = region_of(bits);
    return r && index < r->count && (bits == 32 || !(value >> bits));
}

// The game's event state (main+0x1fefaf4, as frame_rate.c xcx_cutscene reads it): 0 in normal play, 2 or more while a
// cutscene plays, and 1 while a field talk is open (seen on 2.0.0 in automated runs that talk to NPCs; other screens,
// such as shops, were not checked). 1 when read; the 2.0.0 game only.
int dev_state_event(uint32_t *out) {
    return !strcmp(rt_game_name, "2.0.0") && plat_mem_read(ldr_module(0)->base + 0x1fefaf4, out, 4);
}

// The store's word can be written: read-write, or frozen (read-write to the game; memory.c thaws it on the write).
static int writable(uint64_t addr) {
    uint64_t end;
    int st = plat_mem_state(addr & ~0xFFFull, (addr & ~0xFFFull) + 0x1000, &end);
    return st == PLAT_PROT_RW || (st == PLAT_PROT_READ && mem_frozen(addr & ~0xFFFull));
}

// Every page of [addr, addr + len) can be written, so a list or range is checked whole before its first write.
static int writable_range(uint64_t addr, uint64_t len) {
    for (uint64_t a = addr & ~0xFFFull; a < addr + len; a += 0x1000)
        if (!writable(a)) return 0;
    return len > 0;
}

// accept=<id>: the mission joins the game data object's accepted list (the mission log's), as accepting it would.
static int accept(uint64_t data, uint32_t id, int at_copy) {
    uint32_t count = 0;
    uint16_t ids[ACCEPTED_MAX];
    if (!data || !plat_mem_read(data + ACCEPTED_COUNT, &count, 4) || count > ACCEPTED_MAX ||
        !plat_mem_read(data + ACCEPTED, ids, sizeof ids)) {
        rt_log("dev_state: accept %u: the accepted list cannot be read", id);
        return 0;
    }
    for (uint32_t k = 0; k < count; k++)
        if (ids[k] == id) {
            if (!at_copy) rt_log("dev_state: accept %u: already in the accepted list (%u of %u)", id, k + 1, count);
            return 0;
        }
    if (count == ACCEPTED_MAX || !writable(data + ACCEPTED + count * 2u) || !writable(data + ACCEPTED_COUNT))
        return rt_log("dev_state: accept %u: the accepted list cannot be written", id), 0;
    __atomic_store_n((uint16_t *)(uintptr_t)(data + ACCEPTED + count * 2u), (uint16_t)id, __ATOMIC_SEQ_CST);
    __atomic_store_n((uint32_t *)(uintptr_t)(data + ACCEPTED_COUNT), count + 1, __ATOMIC_SEQ_CST);
    rt_log("dev_state: accept %u: added to the accepted list (%u entries)", id, count + 1);
    return 1;
}

// unaccept=: the mission log's accepted list without <id>. A finished mission left in it is finished again by the game
// when its state goes back to taken, so a state inside a mission the save already finished takes it out first.
static int unaccept(uint64_t data, uint32_t id, int at_copy) {
    uint32_t count = 0;
    uint16_t ids[ACCEPTED_MAX];
    if (!data || !plat_mem_read(data + ACCEPTED_COUNT, &count, 4) || count > ACCEPTED_MAX ||
        !plat_mem_read(data + ACCEPTED, ids, sizeof ids))
        return rt_log("dev_state: unaccept %u: the accepted list cannot be read", id), 0;
    uint32_t n = 0;
    for (uint32_t k = 0; k < count; k++)
        if (ids[k] != id) ids[n++] = ids[k];
    if (n == count) {
        if (!at_copy) rt_log("dev_state: unaccept %u: not in the accepted list", id);
        return 0;
    }
    if (!writable_range(data + ACCEPTED, count * 2u) || !writable(data + ACCEPTED_COUNT))
        return rt_log("dev_state: unaccept %u: the accepted list cannot be written", id), 0;
    for (uint32_t k = 0; k < count; k++) {
        __atomic_store_n((uint16_t *)(uintptr_t)(data + ACCEPTED + k * 2u), k < n ? ids[k] : (uint16_t)0,
                         __ATOMIC_SEQ_CST);
    }
    __atomic_store_n((uint32_t *)(uintptr_t)(data + ACCEPTED_COUNT), n, __ATOMIC_SEQ_CST);
    rt_log("dev_state: unaccept %u: taken out of the accepted list (%u entries)", id, n);
    return 1;
}

// accepted=clear: the accepted list emptied, so the accept= lines after it rebuild it in their own order
static int clear_accepted(uint64_t data, int at_copy) {
    uint32_t count = 0;
    if (!data || !plat_mem_read(data + ACCEPTED_COUNT, &count, 4) || count > ACCEPTED_MAX)
        return rt_log("dev_state: accepted=clear: the accepted list cannot be read"), 0;
    if ((count && !writable_range(data + ACCEPTED, count * 2u)) || !writable(data + ACCEPTED_COUNT))
        return rt_log("dev_state: accepted=clear: the accepted list cannot be written"), 0;
    for (uint32_t k = 0; k < count; k++) {
        __atomic_store_n((uint16_t *)(uintptr_t)(data + ACCEPTED + k * 2u), (uint16_t)0, __ATOMIC_SEQ_CST);
    }
    __atomic_store_n((uint32_t *)(uintptr_t)(data + ACCEPTED_COUNT), 0u, __ATOMIC_SEQ_CST);
    if (count || !at_copy) rt_log("dev_state: accepted=clear: %u entries taken out", count);
    return count > 0;
}

static void apply(uint64_t store, int at_copy) {
    int changed = 0;
    uint64_t data = 0;
    if (!plat_mem_read(ldr_module(0)->base + GAME_DATA, &data, 8) || data >= RT_ADDRESS_LIMIT) data = 0;
    for (int i = 0; i < nsettings; i++) {
        const Setting *st = &settings[i];
        if (!st->bits) {
            changed += st->index == 2   ? clear_accepted(data, at_copy)
                       : st->index == 1 ? unaccept(data, st->value, at_copy)
                                        : accept(data, st->value, at_copy);
            continue;
        }
        if (st->bits == DATA_ZERO) {   // data:zero:<off>:<len>
            uint64_t a = data + st->index;
            if (!data || !writable_range(a, st->value)) {
                rt_log("dev_state: data %#x..%#x cannot be zeroed", st->index, st->index + st->value);
                continue;
            }
            uint32_t was = 0;
            for (uint32_t k = 0; k < st->value; k++) was += ((const uint8_t *)(uintptr_t)a)[k] != 0;
            memset((void *)(uintptr_t)a, 0, st->value);
            if (was) changed++;
            if (was || !at_copy)
                rt_log("dev_state: data %#x..%#x zeroed (%u bytes were set)", st->index, st->index + st->value, was);
            continue;
        }
        if (st->bits > DATA_BITS) {   // data:<offset>:<type>[|]=<value>
            uint32_t w = st->bits - DATA_BITS, was = 0, ored = w > DATA_OR;
            if (ored) w -= DATA_OR;
            uint64_t a = data + st->index;
            if (!data || !plat_mem_read(a, &was, w) || !writable(a) || !writable(a + w - 1)) {
                rt_log("dev_state: data %#x cannot be written", st->index);
                continue;
            }
            // |= in one atomic step, so a bit the game sets meanwhile is kept, as the flag writes' compare-and-swap does
            if (w == 1) was = ored ? __atomic_fetch_or((uint8_t *)(uintptr_t)a, (uint8_t)st->value, __ATOMIC_SEQ_CST)
                                   : __atomic_exchange_n((uint8_t *)(uintptr_t)a, (uint8_t)st->value, __ATOMIC_SEQ_CST);
            else if (w == 2)
                was = ored ? __atomic_fetch_or((uint16_t *)(uintptr_t)a, (uint16_t)st->value, __ATOMIC_SEQ_CST)
                           : __atomic_exchange_n((uint16_t *)(uintptr_t)a, (uint16_t)st->value, __ATOMIC_SEQ_CST);
            else was = ored ? __atomic_fetch_or((uint32_t *)(uintptr_t)a, st->value, __ATOMIC_SEQ_CST)
                            : __atomic_exchange_n((uint32_t *)(uintptr_t)a, st->value, __ATOMIC_SEQ_CST);
            uint32_t v = ored ? was | st->value : st->value;
            if (was != v) changed++;
            if (was != v || !at_copy) rt_log("dev_state: data %#x (u%u) %u -> %u", st->index, w * 8, was, v);
            continue;
        }
        const Region *r = region_of(st->bits);
        uint32_t bit = st->index * st->bits;
        uint64_t addr = store + r->off + (bit / 32) * 4u;
        uint32_t shift = bit % 32;
        uint32_t mask = st->bits == 32 ? 0xFFFFFFFFu : ((1u << st->bits) - 1) << shift;
        if (!writable(addr)) {
            rt_log("dev_state: flag %u:%u cannot be written", st->bits, st->index);
            continue;
        }
        // The game may set a neighbouring value in the same word meanwhile: one compare-and-swap per write.
        uint32_t *w = (uint32_t *)(uintptr_t)addr, old = __atomic_load_n(w, __ATOMIC_RELAXED), next;
        do next = (old & ~mask) | ((st->value << shift) & mask);
        while (!__atomic_compare_exchange_n(w, &old, next, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED));
        uint32_t was = field_get(old, st->bits, shift);
        if (was != st->value) changed++;
        if (was == st->value && at_copy) continue;
        rt_log("dev_state: flag %u:%u %u -> %u%s", st->bits, st->index, was, st->value,
               st->bits == 16 && st->index == 1 ? " (scenario)" : "");
    }
    rt_log("dev_state: applied %s, %d of %d values changed%s", file, changed, nsettings,
           at_copy ? ", before the game copied its accepted list" : "");
}

static void log_changes(const uint32_t *before, const uint32_t *after) {
    int logged = 0;
    for (uint32_t k = 0; k < STORE_SIZE / 4 && logged < TRACE_MAX; k++) {
        if (before[k] == after[k]) continue;
        const Region *r = region_at(k * 4);
        uint32_t per = 32 / r->bits, first = (k * 4 - r->off) * 8 / r->bits;
        for (uint32_t j = 0; j < per && logged < TRACE_MAX; j++) {
            uint32_t a = field_get(before[k], r->bits, j * r->bits), b = field_get(after[k], r->bits, j * r->bits);
            if (a != b) rt_log("dev_state: flag %u:%u %u -> %u", r->bits, first + j, a, b), logged++;
        }
    }
}

// The game data object as raw bytes, <dir>/gd_<seconds since start>.bin, for finding where something is kept by
// comparing two moments.
static void dump(uint64_t main_base, uint64_t now) {
    static uint8_t buf[DUMP_SIZE];
    uint64_t data = 0;
    if (!plat_mem_read(main_base + GAME_DATA, &data, 8) || !data || data >= RT_ADDRESS_LIMIT) return;
    uint32_t n = DUMP_SIZE;
    while (n && !plat_mem_read(data, buf, n)) n -= 0x1000;
    char path[1100];
    snprintf(path, sizeof path, "%s/gd_%05llu.bin", dump_dir, (unsigned long long)(now / 1000));
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(buf, 1, n, f);
    fclose(f);
    rt_log("dev_state: dumped %#x bytes of the game data object (%#llx) to %s", n, (unsigned long long)data, path);
    uint64_t qm = 0;   // the quest manager
    if (!plat_mem_read(main_base + QUEST_MANAGER, &qm, 8) || !qm || qm >= RT_ADDRESS_LIMIT) return;
    for (n = QM_SIZE; n && !plat_mem_read(qm, buf, n);) n -= 0x1000;
    snprintf(path, sizeof path, "%s/qm_%05llu.bin", dump_dir, (unsigned long long)(now / 1000));
    if (!(f = fopen(path, "wb"))) return;
    fwrite(buf, 1, n, f);
    fclose(f);
}

// One look at the store: a load seen, the file applied when it is due, or play's changes logged. at_copy: the game's
// load step is about to copy the accepted list, so the file is applied now, whatever the looks have seen. Returns 1
// when it applied the file.
static PlatMutex look_lock = PLAT_MUTEX_INIT;
static int running;   // set before the thread starts: rt_dev_state_load does nothing without it
static int look(uint64_t main_base, int at_copy) {
    static uint32_t prev[STORE_SIZE / 4], cur[STORE_SIZE / 4];
    static uint64_t last_store;
    static int have_prev, pending, quiet, loads;
    uint64_t store = store_address(main_base);
    if (!store) {
        have_prev = 0, last_store = 0;
        return 0;
    }
    if (!plat_mem_read(store, cur, STORE_SIZE)) return 0;
    int words = 0, load = 0, applied = 0;
    if (have_prev && store == last_store)
        for (uint32_t k = 0; k < STORE_SIZE / 4; k++) words += prev[k] != cur[k];
    if (!have_prev || store != last_store || words >= LOAD_WORDS) {
        if (have_prev || store != last_store)
            rt_log("dev_state: load %d seen (store %#llx, %d words changed), scenario %u", ++loads,
                   (unsigned long long)store, words, (cur[0x5800 / 4] >> 16) & 0xFFFF);
        pending = nsettings > 0, quiet = 0, load = 1;
        if (!loads) loads = 1;
    }
    // a quiet look, not an unchanged one: play may already write a value or two
    if (at_copy ? nsettings > 0 : pending && !load && ++quiet >= QUIET_LOOKS) {
        apply(store, at_copy);
        pending = 0, applied = 1;
        plat_mem_read(store, cur, STORE_SIZE);   // the file's own writes are not play
    } else if (!load && !pending && words && trace) {
        log_changes(prev, cur);
    }
    memcpy(prev, cur, sizeof prev);
    have_prev = 1, last_store = store;
    return applied;
}

// The game's load step, before it copies the accepted list (the 2.0.0 game only).
void rt_dev_state_load(Cpu *c) {
    (void)c;
    if (!running) return;
    uint64_t t0 = plat_now_ms();
    plat_mutex_lock(&look_lock);   // the thread may be applying the file just now
    uint64_t t1 = plat_now_ms();
    int applied = look(ldr_module(0)->base, 1);
    plat_mutex_unlock(&look_lock);
    if (nsettings)
        rt_log("dev_state: the game's load step waited %llu ms for the thread, then %llu ms%s",
               (unsigned long long)(t1 - t0), (unsigned long long)(plat_now_ms() - t1),
               applied ? "" : "; the file was not applied (no flag store)");
}

static void dev_thread(void *arg) {
    (void)arg;
    uint64_t main_base = ldr_module(0)->base;
    uint64_t start = plat_now_ms(), next_dump = start + DUMP_MS;
    for (;; plat_sleep_ms(POLL_MS)) {
        if (dump_dir[0] && plat_now_ms() >= next_dump) {
            dump(main_base, plat_now_ms() - start);
            next_dump += DUMP_MS;
        }
        plat_mutex_lock(&look_lock);
        look(main_base, 0);
        plat_mutex_unlock(&look_lock);
    }
}

void dev_state_start(void) {
    char t[8];
    trace = plat_getenv("XCX_DEV_STATE_TRACE", t, sizeof t) && t[0] == '1';
    if (plat_getenv("XCX_DEV_STATE", file, sizeof file) && file[0]) parse(file);
    plat_getenv("XCX_DEV_STATE_DUMP", dump_dir, sizeof dump_dir);
    if (!nsettings && !trace && !dump_dir[0]) return;
    running = 1;   // before the thread: no guest code has run yet
    if (!plat_thread_spawn(dev_thread, NULL, "dev_state", 128 << 10))
        rt_log("dev_state: no thread; only the 2.0.0 game's load step looks at the state");
}
