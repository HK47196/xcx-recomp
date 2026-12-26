// Which controller a game uses when two games on one computer share the controllers (coop_couch.h), free of SDL. A
// choice is one line of text: "<vendor><product> <device path>" (hex, pad_choice_text), "keyboard" for no controller,
// or "" for none made. On Windows a path is only the slot the controller connected to, so the model is kept with it: a
// controller that comes back in another slot is still found when it is the only one of its model.
#ifndef PAD_CHOICE_H
#define PAD_CHOICE_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { PAD_CHOICE_MAX = 512 };
#define PAD_CHOICE_KEYBOARD "keyboard"

static inline void pad_choice_text(char *out, size_t cap, uint32_t model, const char *path) {
    snprintf(out, cap, "%08x %s", (unsigned)model, path ? path : "");
}

// The one of the n connected controllers (their choice texts) that `mine` names; -1 when it is not there. `other` is the
// other game's choice: its controller is never taken.
static inline int pad_choice_pick(const char *mine, const char *other, const char *const *seen, int n) {
    if (!mine[0] || !strcmp(mine, PAD_CHOICE_KEYBOARD)) return -1;
    int only = -1, count = 0;
    for (int i = 0; i < n; i++) {
        if (!strcmp(seen[i], mine)) return i;
        if (strncmp(seen[i], mine, 9) || !strcmp(seen[i], other)) continue;   // another model, or the other game's
        only = i, count++;
    }
    return count == 1 ? only : -1;
}

// 1 when a game with the choice `mine` listens to the keyboard and mouse: always, except on a chosen controller.
static inline int pad_choice_keys(const char *mine) { return !mine[0] || !strcmp(mine, PAD_CHOICE_KEYBOARD); }

// 1 when the window in front belongs to the other game: that player has the keyboard and mouse, this one a controller.
static inline int pad_choice_gives_focus(const char *mine, const char *other) {
    return !pad_choice_keys(mine) && !strcmp(other, PAD_CHOICE_KEYBOARD);
}
#endif
