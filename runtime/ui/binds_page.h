// The remapping rows of the menu's Controls tab (ui/binds_page.cpp). Present path only (ImGui).
#pragma once

// Inside a page's opt_begin / opt_end: one device's bindings, remapped by selecting a cell and pressing the new one, and
// their reset. pad: every button's controller button; else every action's two keys. binds_after_page, after opt_end: the
// window that waits for the press.
void binds_rows(float scale, bool pad);
void binds_after_page(void);
// A cell waits for a press (or its press is still reaching the menu): B, Esc, L / R and the tab keys stay on the page.
bool binds_modal(void);
// The button of the connected gamepad that sends a game button (B_A..), as the Controls tab names it: the pad's own label
// (X, Triangle ...) or its place. NULL without a gamepad or with the action on no button.
const char *binds_pad_button(int action);
