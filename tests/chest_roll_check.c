// runtime/chest_roll.c on its own, for tests/chest_roll_test.py: with no answer the roll's registers are the game's own, bit
// for bit; with one only w2 grows by it. No game files.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "../runtime/chest_roll.c"

static int fails;
#define WANT(cond, ...) do { if (!(cond)) fails++, printf("FAIL line %d: ", __LINE__), printf(__VA_ARGS__), puts(""); } while (0)

int g_test_hooks;
static char line[200];
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt), vsnprintf(line, sizeof line, fmt, ap), va_end(ap);
}
static uint32_t answer;
static int logging;
uint32_t mod_answer(int q) { return q == MOD_Q_CHEST_BONUS ? answer : 99; }
int mod_events_test_log(void) { return logging; }

int main(void) {
    static Cpu was, c;
    memset(&was, 0x5a, sizeof was);   // every register in use, the upper halves too
    static const uint64_t bonus[] = {0, 15, 100, 0xffffffffull, 0xdeadbeef00000005ull};
    for (int test = 0; test < 2; test++) {
        g_test_hooks = logging = test;
        for (unsigned i = 0; i < sizeof bonus / sizeof *bonus; i++) {
            was.x[1] = 0xabcd00000123ull, was.x[2] = bonus[i];
            answer = 0, c = was, rt_chest_roll(&c);
            WANT(!memcmp(&c, &was, sizeof c), "no answer, bonus %llx: a register changed", (unsigned long long)bonus[i]);
            answer = 20, rt_chest_roll(&c);
            WANT(c.x[2] == (uint32_t)((uint32_t)bonus[i] + 20), "bonus %llx + 20: %llx", (unsigned long long)bonus[i], (unsigned long long)c.x[2]);
            c.x[2] = was.x[2];
            WANT(!memcmp(&c, &was, sizeof c), "an answer: only w2 changes");
        }
        WANT(!line[0] == !test, "logged only in a test run: %s", line);
    }
    WANT(strstr(line, "table row 291, the game's bonus 5, the mods' 20, rolled with 25"), "%s", line);
    printf("%s: %d failure(s)\n", fails ? "FAIL" : "ok", fails);
    return fails != 0;
}
