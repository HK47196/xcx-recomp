// Made by make_api.py from tools/data/mod_calls.json: change it there.
// What a mod written in C and compiled to WebAssembly may ask the game for. EXPERIMENTAL: names and meanings can still change.
//
// The module exports a function for each thing it wants to hear, all void f(void): init, on_started, on_settings_changed,
// on_enemy_defeated, on_save_loaded, on_zone_entered, on_fast_traveled, on_party_wiped, on_zone_moved, on_city_entered. The game
// calls them a moment after the event, as it does a Lua script's (docs/lua-mods.md).
//
// Each call has a limit of steps. A step is a loop turn or a function call, one more for every 32 lines of C in it; a call here is 32.
// Past it, or outside its memory, the mod is stopped. Memory: at most 1 MB, with a largest size declared.
#pragma once
#include <stdint.h>
#define MOD_EXPORT(name) __attribute__((export_name(#name), visibility("default"))) name
#define MOD_IMPORT(name) __attribute__((import_module("host"), import_name(#name)))
static inline uint32_t mod_length(const char *s) {
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

// a line in the game's log, at most 256 bytes; 16 lines a run
MOD_IMPORT(log) void mod_log_n(const char *s, uint32_t len);
static inline void mod_log(const char *s) { mod_log_n(s, mod_length(s)); }
// 1 when this build has it: "game.enemy.defeated", "event.seq" (host.has in docs/lua-mods.md)
MOD_IMPORT(has) uint32_t has_n(const char *name, uint32_t len);
static inline uint32_t has(const char *name) { return has_n(name, mod_length(name)); }
// one of this build's limits: "steps_per_event", "memory", "event_queue"; 0 when it has no such one
MOD_IMPORT(limit) uint32_t limit_n(const char *name, uint32_t len);
static inline uint32_t limit(const char *name) { return limit_n(name, mod_length(name)); }
// a field of the event being handled; 0 when it has no such one
MOD_IMPORT(event_get) uint32_t event_get(uint32_t field);
// one of the mod's flags ("flags" in mod.json); 0 for a name that is not there, and in init and on_started
MOD_IMPORT(flag) uint32_t flag_n(const char *name, uint32_t len);
static inline uint32_t flag(const char *name) { return flag_n(name, mod_length(name)); }
// a value of the mod's rules ("logic", "values" in mod.json); 0 for a name that is not there, and in init and on_started
MOD_IMPORT(value) uint32_t value_n(const char *name, uint32_t len);
static inline uint32_t value(const char *name) { return value_n(name, mod_length(name)); }
// a setting of the mod's page: 1 or 0 for on or off, a choice's place in its list from 0, a number as it is
MOD_IMPORT(setting) uint32_t setting_n(const char *name, uint32_t len);
static inline uint32_t setting(const char *name) { return setting_n(name, mod_length(name)); }
// sets one of the mod's flags. As every action: 1 taken, 0 refused (the log says why), as all are in init and on_started
MOD_IMPORT(action_flag) uint32_t action_flag_n(const char *name, uint32_t len, uint32_t value);
static inline uint32_t action_flag(const char *name, uint32_t value) { return action_flag_n(name, mod_length(name), value); }
// gives the player an item: type 1 to 63 but not 27, id 1 to 8191, count 1 to 99
MOD_IMPORT(action_give) uint32_t action_give(uint32_t type, uint32_t id, uint32_t count);
// a line on a card at the left, 1 to 95 bytes, in the player's language
MOD_IMPORT(action_toast) uint32_t action_toast_n(const char *s, uint32_t len);
static inline uint32_t action_toast(const char *s) { return action_toast_n(s, mod_length(s)); }
// event_get's fields: which event of its kind this is, when it happened (ms, compare by subtracting); a defeat's row, family and kind; a zone and the one before
enum { EVENT_SEQ = 0, EVENT_TIME = 1, EVENT_ROW = 2, EVENT_FAMILY = 3, EVENT_KIND = 4, EVENT_ZONE = 5, EVENT_FROM = 6 };
