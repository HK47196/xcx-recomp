// Breaks in its own way (BAD) at the 5th enemy after it started, or in init (6); counts the ones before with a give.
#include "mod_api.h"
static uint32_t n;
static volatile uint32_t zero __attribute__((unused));
#if BAD == 3
static __attribute__((noinline)) uint32_t deep(uint32_t a) { zero = a; return deep(a + 1) / 3 + zero; }   // no stack of its own in the module's memory, which would run out first
#endif
void MOD_EXPORT(init)(void) {
    mod_log("begins");
#if BAD == 6
    n = 7 / zero;
#endif
}
void MOD_EXPORT(on_enemy_defeated)(void) {
    action_give(1, ++n, 1);
    if (n < 5) return;
#if BAD == 1
    for (;;) zero++;
#elif BAD == 2
    *(volatile uint32_t *)0x7fffff00 = 1;
#elif BAD == 3
    zero = deep(zero);
#elif BAD == 4
    n = 7 / zero;
#elif BAD == 5
    mod_log_n((const char *)0, 257);
#endif
}
