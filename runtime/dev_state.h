// Dev state: a file of story, mission and flag values applied to each save the game loads (runtime/dev_state.c).
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void dev_state_start(void);   // nothing without XCX_DEV_STATE, XCX_DEV_STATE_TRACE or XCX_DEV_STATE_DUMP
// For the test plan's until / press / skipif conditions (ui/menu.cpp plan_term):
int dev_state_flag(uint32_t bits, uint32_t index, uint32_t *out);   // one flag store value now; 1 when read
int dev_state_flag_ok(uint32_t bits, uint32_t index, uint32_t value);   // the store has that index and the value fits
int dev_state_event(uint32_t *out);                                 // the game's event state now; 1 when read

#ifdef __cplusplus
}
#endif
