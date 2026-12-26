// The per-device resets of the menu's remapping rows (runtime/input_map.c input_map_reset_keys, input_map_reset_pads):
// each puts its own device's bindings back and leaves the other's, in the tables and in the bind_ lines xcx.ini gets.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "input.h"
#include "input_map.h"

const char *cfg_get(const char *key) { (void)key; return NULL; }
void rt_log(const char *fmt, ...) { (void)fmt; }

static int fails;
static void line_is(const InputMap *m, int action, const char *want, const char *what) {
    char got[256];
    input_map_line(m, action, got, sizeof got);
    if (!strcmp(got, want)) return;
    fails++;
    printf("%s: the line is '%s', expected '%s'\n", what, got, want);
}

int main(void) {
    input_map_reset();
    InputMap m = input_map;
    line_is(&m, B_Y, "", "untouched");
    input_map_set_key(&m, B_Y, 0, KEY_G);
    input_map_set_pad(&m, B_L, PAD_LAYOUT_XBOX, PAD_R);   // L and R swap; the face buttons turn physical (Y: north)
    line_is(&m, B_Y, "key:g, pad:north", "remapped key");
    InputMap keys = m, pads = m;
    input_map_reset_keys(&keys);
    line_is(&keys, B_L, "key:default, pad:r", "keys reset, pad kept");
    line_is(&keys, B_R, "key:default, pad:l", "keys reset, swapped pad kept");
    input_map_reset_pads(&pads);
    line_is(&pads, B_Y, "key:g, pad:default", "pads reset, key kept");
    line_is(&pads, B_L, "", "pads reset");
    line_is(&pads, B_R, "", "pads reset, swapped");
    input_map_reset_keys(&pads);
    line_is(&pads, B_Y, "", "both reset");

    // a button beside the layout's own one stays that when the keys are reset, in both layouts
    input_map_bind("Y", "key:g, pad:default, pad:l");
    keys = input_map;
    input_map_reset_keys(&keys);
    line_is(&keys, B_Y, "key:default, pad:default, pad:l", "keys reset, a second button kept beside the default");
    // east is A's default in one layout and south in the other; the line read again gives the same map
    input_map_bind("A", "key:g, pad:default, pad:east");
    keys = input_map;
    input_map_reset_keys(&keys);
    line_is(&keys, B_A, "key:default, pad:default, pad:east", "keys reset, one layout's own button beside the default");
    input_map_bind("A", "key:default, pad:default, pad:east");
    line_is(&input_map, B_A, "key:default, pad:default, pad:east", "read again");
    printf("%s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
