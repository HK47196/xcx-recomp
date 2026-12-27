// The per-device resets of the menu's remapping rows (runtime/input_map.c input_map_reset_keys, input_map_reset_pads):
// each puts its own device's bindings back and leaves the other's, in the tables and in the bind_ lines xcx.ini gets.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "input.h"
#include "input_map.h"

static const char *set_key, *set_value;   // the one setting that is set
const char *cfg_get(const char *key) { return set_key && !strcmp(key, set_key) ? set_value : NULL; }
void rt_log(const char *fmt, ...) { (void)fmt; }

static int fails;
static void line_is(const InputMap *m, int action, const char *want, const char *what) {
    char got[256];
    input_map_line(m, action, got, sizeof got);
    if (!strcmp(got, want)) return;
    fails++;
    printf("%s: the line is '%s', expected '%s'\n", what, got, want);
}

static void ok(int cond, const char *what) {
    if (cond) return;
    fails++;
    printf("failed: %s\n", what);
}

// The screenshot: a key and a gamepad button like any other, which the game never sees.
static void screenshot(void) {
    uint8_t k[8], p[8], keys[KEY_COUNT] = {0}, pads[PAD_COUNT] = {0};
    input_map_reset();
    InputMap m = input_map;
    line_is(&m, B_SCREENSHOT, "", "screenshot at its default");
    ok(input_map_keys_of(&m, B_SCREENSHOT, k, 8) == 1 && k[0] == KEY_F12, "F12 is the screenshot's key");
    ok(!input_map_pads_of(&m, B_SCREENSHOT, PAD_LAYOUT_XBOX, p, 8), "no gamepad button is");

    ok(input_map_set_pad(&m, B_SCREENSHOT, PAD_LAYOUT_XBOX, PAD_SHARE) == -1, "Share is taken from no one");
    line_is(&m, B_SCREENSHOT, "key:default, pad:default, pad:share", "screenshot on Share");
    line_is(&m, B_A, "", "the face buttons keep following the layout");
    InputMap back = m;
    input_map_set_pad(&back, B_SCREENSHOT, PAD_LAYOUT_XBOX, PAD_NONE);
    line_is(&back, B_SCREENSHOT, "", "screenshot's button cleared");
    input_map_reset_pads(&m);
    line_is(&m, B_SCREENSHOT, "", "pads reset, screenshot");

    ok(input_map_set_pad(&m, B_SCREENSHOT, PAD_LAYOUT_XBOX, PAD_LSTICK) == B_STICK_L, "the left stick's click is taken");
    ok(!input_map_pads_of(&m, B_STICK_L, PAD_LAYOUT_XBOX, p, 8) && !input_map_pads_of(&m, B_STICK_L, PAD_LAYOUT_NINTENDO, p, 8),
       "and its action has none left, in either layout");
    line_is(&m, B_A, "", "the face buttons still follow the layout");
    ok(input_map_set_pad(&m, B_SCREENSHOT, PAD_LAYOUT_XBOX, PAD_SOUTH) == B_A, "a face button is taken");
    ok(input_map_pads_of(&m, B_A, PAD_LAYOUT_NINTENDO, p, 8) == 1 && p[0] == PAD_LSTICK, "A gets the old one, in both layouts");

    static const int needed[] = {PAD_SOUTH, PAD_EAST, PAD_START, PAD_BACK};   // A, B, Plus and Minus
    for (int i = 0; i < 4; i++) {
        InputMap n = input_map, was = n;
        ok(input_map_set_pad(&n, B_SCREENSHOT, PAD_LAYOUT_XBOX, needed[i]) == INPUT_PAD_NEEDED && !memcmp(&n, &was, sizeof n),
           "a button our menu needs is not taken when there is none to give back");
    }

    m = input_map;
    input_map_set_pad(&m, B_X, PAD_LAYOUT_XBOX, PAD_NONE);
    ok(input_map_set_pad(&m, B_X, PAD_LAYOUT_XBOX, PAD_SOUTH) == B_A, "a game button without one still takes any");
    input_map_bind("A", "pad:default, pad:south");
    m = input_map;
    ok(input_map_set_pad(&m, B_SCREENSHOT, PAD_LAYOUT_XBOX, PAD_SOUTH) == INPUT_PAD_NEEDED, "one button named twice is one");
    input_map_reset();
    input_map_bind("SCREENSHOT", "pad:south");
    m = input_map;
    ok(input_map_set_pad(&m, B_SCREENSHOT, PAD_LAYOUT_XBOX, PAD_SOUTH) == INPUT_PAD_NEEDED, "nor when a line gave it to both");
    input_map_reset();

    ok(input_map_bind("SCREENSHOT", "key:p, pad:share"), "a screenshot line");
    keys[KEY_P] = pads[PAD_SHARE] = 1;
    ok(!input_map_buttons(keys) && !input_map_pad_buttons(pads, PAD_LAYOUT_XBOX), "the game sees neither press");

    set_key = "XCX_BIND_A", set_value = "key:f12, pad:default";
    input_map_configure();
    ok(!input_map_keys_of(&input_map, B_SCREENSHOT, k, 8), "a button bound to F12 keeps it from the screenshot");
    set_key = "XCX_BIND_SCREENSHOT", set_value = "key:e";
    input_map_configure();
    ok(input_map_keys_of(&input_map, B_SCREENSHOT, k, 8) == 1 && k[0] == KEY_E, "its own line stands");
    set_key = NULL;
    input_map_configure();
}

int main(void) {
    screenshot();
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
