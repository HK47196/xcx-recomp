// Counts the enemies the party defeats, says so at every tenth, and keeps the count with the save in a flag of its own ("flags" in mod.json).
// clang --target=wasm32 -O2 -nostdlib -ffreestanding -I tools/wasm_mod -Wl,--no-entry,-z,stack-size=8192,--max-memory=131072 main.c -o main.wasm
#include "mod_api.h"

static uint32_t defeated;

static void say(void) {
    char line[] = "Enemies defeated:           ";
    char *at = line + sizeof line - 1;
    uint32_t n = defeated;
    do *--at = (char)('0' + n % 10); while (n /= 10);
    char *to = line + 18;   // the digits moved up to the text
    while (*at) *to++ = *at++;
    action_toast_n(line, (uint32_t)(to - line));
}

// The save's own count: what this holds belongs to the save before it.
void MOD_EXPORT(on_save_loaded)(void) {
    defeated = flag("defeated");
    if (defeated) say();
}

void MOD_EXPORT(on_enemy_defeated)(void) {
    action_flag("defeated", ++defeated);
    if (defeated % 10 == 0) say();
}
