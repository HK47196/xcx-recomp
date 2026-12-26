// runtime/pad_choice.h (tests/pad_choice_test.py).
#include "pad_choice.h"

static int bad, checks;
static void is(const char *what, int got, int want) {
    checks++;
    if (got != want) printf("FAIL %s: %d, not %d\n", what, got, want), bad = 1;
}

int main(void) {
    char a0[64], a1[64], b0[64], b1[64];   // two models in two slots
    pad_choice_text(a0, sizeof a0, 0x045e0b13, "XInput#0"), pad_choice_text(a1, sizeof a1, 0x045e0b13, "XInput#1");
    pad_choice_text(b0, sizeof b0, 0x045e0b22, "XInput#0"), pad_choice_text(b1, sizeof b1, 0x045e0b22, "XInput#1");
    const char *ab[] = {a0, b1}, *ba[] = {b0, a1}, *just_a[] = {a0}, *just_b[] = {b1}, *b_first[] = {b0}, *aa[] = {a0, a1};
    is("own, first", pad_choice_pick(a0, b1, ab, 2), 0);
    is("own, second", pad_choice_pick(b1, a0, ab, 2), 1);
    is("chosen the other way round", pad_choice_pick(b1, a0, just_b, 1), 0);
    is("off: the other's is left alone", pad_choice_pick(a0, b1, just_b, 1), -1);
    is("off, second", pad_choice_pick(b1, a0, just_a, 1), -1);
    is("both back in the other order", pad_choice_pick(a0, b1, ba, 2), 1);
    is("both back in the other order, second", pad_choice_pick(b1, a0, ba, 2), 0);
    is("the other one came back first, in this slot", pad_choice_pick(a0, b1, b_first, 1), -1);
    is("same model: each its own", pad_choice_pick(a1, a0, aa, 2), 1);
    is("same model: the other's is left alone", pad_choice_pick(a1, a0, just_a, 1), -1);
    char c2[64], d3[64];   // four at once, the wanted one last, and one of its model that the other game has
    pad_choice_text(c2, sizeof c2, 0x054c0ce6, "XInput#2"), pad_choice_text(d3, sizeof d3, 0x057e2009, "XInput#3");
    const char *four[] = {a0, b1, c2, d3}, *three[] = {c2, a0, a1};
    is("four: the last", pad_choice_pick(d3, a0, four, 4), 3);
    is("three: moved, beside the other's of its model", pad_choice_pick("045e0b13 XInput#7", a0, three, 3), 2);
    is("three: moved, two could be it", pad_choice_pick("045e0b13 XInput#7", c2, three, 3), -1);
    is("keyboard", pad_choice_pick(PAD_CHOICE_KEYBOARD, a0, ab, 2), -1);
    is("none made", pad_choice_pick("", a0, ab, 2), -1);
    is("nothing connected", pad_choice_pick(a0, b1, NULL, 0), -1);
    char np[64];
    pad_choice_text(np, sizeof np, 1, NULL);
    const char *nps[] = {np};
    is("no path", pad_choice_pick(np, a0, nps, 1), 0);
    is("keys: none chosen", pad_choice_keys(""), 1);
    is("keys: the keyboard chosen", pad_choice_keys(PAD_CHOICE_KEYBOARD), 1);
    is("keys: a controller chosen", pad_choice_keys(a0), 0);
    is("focus: to the keyboard's player", pad_choice_gives_focus(a0, PAD_CHOICE_KEYBOARD), 1);
    is("focus: the keyboard's player keeps it", pad_choice_gives_focus(PAD_CHOICE_KEYBOARD, a0), 0);
    is("focus: two controllers", pad_choice_gives_focus(a0, b1), 0);
    is("focus: none chosen", pad_choice_gives_focus("", ""), 0);
    is("focus: only the other one chose", pad_choice_gives_focus("", PAD_CHOICE_KEYBOARD), 0);
    if (!bad) printf("pad choice: %d checks ok\n", checks);
    return bad;
}
