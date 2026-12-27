// The test plan's "challenges" line (docs/testing.md, "Test plans"): answers a fight's button challenges by itself, such as
// a Soul Challenge's closing ring, and logs them. The plan itself is in ui/menu.cpp. Test-hook code: called from the plan's
// thread only, and nothing is read before the plan's first challenges line.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The line's word: 0 off (they are only logged), 1 miss (no answer), 2 good, 3 perfect; -1 when it is none of these.
int plan_challenge_word(const char *word);
void plan_challenge_set(int word);
// Once a frame, whatever line the plan is on. no_press: why the answer's B cannot go down in this frame, NULL when it can.
void plan_challenge_frame(uint64_t frame, const char *no_press);
// Whether a line's press of this button (B_*) has to wait for the end of a challenge: the game skips X and Y, a B would be
// the answer, and the others wait to be safe. The D-pad and A work meanwhile, so arts go on. A B also waits while the
// answer's own is down and in the frame it is let go: the two would be one long press.
int plan_challenge_keeps(int bit);
void plan_challenge_end(void);   // the plan's end: lets go of B, logs how many there were

#ifdef __cplusplus
}
#endif
