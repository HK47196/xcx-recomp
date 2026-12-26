// Settings: the XCX_* environment variables, with xcx.ini next to xcx.exe behind them.
#pragma once
#include <stddef.h>

// getenv for a setting: the environment variable when set, else the xcx.ini key (the name without "XCX_", any
// case), else the device profile's default (cfg.c: the Steam Deck), else NULL. Same string semantics as getenv; the pointer stays valid for the process (a value cfg_set replaces
// is kept). A name without the XCX_ prefix goes to getenv unchanged. Safe from any thread once cfg_init has returned.
const char *cfg_get(const char *name);

// 1 when name (with or without XCX_, any case) is a setting the runtime knows: a key xcx.ini may set.
int cfg_known(const char *name);

// The command line's settings, before mem_init: --set KEY=VALUE (or --set=KEY=VALUE; KEY as in xcx.ini, any case,
// XCX_ optional), --fullscreen (FULLSCREEN=1) and --windowed (FULLSCREEN=0). Each sets the environment variable
// XCX_<KEY>, so it wins over xcx.ini like the environment, and is removed from argv (argc updated). 0 after printing
// the problem to stderr: an unknown key, no '=' or an empty value.
int cfg_args(int *argc, char **argv);

// Reads xcx.ini once, from mem_init after the address space is claimed and before any setting is read. Logs the file, its key count, unknown keys and environment overrides.
void cfg_init(void);

// Replaces the loaded keys with those of the file at path (tests). 1 when the file was read, 0 when missing.
// Not thread-safe: nothing else may call cfg_get meanwhile.
int cfg_load(const char *path);

// Live settings (the in-game menu). cfg_set stores value as the xcx.ini value of name (XCX_ prefixed), marks it for
// cfg_save and bumps cfg_version. cfg_get returns it unless the environment sets name. Any thread.
void cfg_set(const char *name, const char *value);
// Bumped by every cfg_set. A consumer that keeps a parsed value compares this with the number it last saw (one atomic
// load) and parses again when it changed.
unsigned cfg_version(void);
// 1 when the environment sets name: cfg_set cannot change what cfg_get returns (the menu greys the setting out).
int cfg_from_env(const char *name);
// 1 when the player set name (the environment or xcx.ini), 0 when cfg_get gives a device profile's default or NULL.
int cfg_is_set(const char *name);
// The device profile in use, "deck" or "desktop" (XCX_DEVICE_PROFILE, else what the machine is).
const char *cfg_device_profile(void);
// 1 on a Steam Deck (LCD or OLED), whatever device_profile says: its board, or SteamDeck=1.
int cfg_on_steam_deck(void);
// Writes the keys cfg_set changed since the last save into xcx.ini next to xcx.exe (cfg_save_to: the file at path).
// Only those lines change: the last line of a changed key gets the new value, a missing key goes under its section
// (after the commented example line of the key when the section has one; the section is added at the end of the file
// when missing), comments and every other line stay byte for byte. 1 on success or with nothing to write.
int cfg_save(void);
int cfg_save_to(const char *path);
const char *cfg_path(void);   // the settings file this game reads and writes; "" when none
// Test hooks (test_hooks.c test_hooks_init): while held, cfg_save writes nothing and returns 1, so a test run without
// its own XCX_INI never writes the player's xcx.ini by any path (a menu row, a plan line, F11's window size, the fps
// overlay's cycle). The settings it changes hold for that run only. cfg_saves_held says whether they are held.
void cfg_hold_saves(void);
int cfg_saves_held(void);

// Reset (the menu's "Reset all settings to defaults"). Removes the active line of each key (names without XCX_, any
// case) from xcx.ini at the next cfg_save and its value from memory, so the consumer's own default applies again; the
// commented example lines stay. Keys the environment sets are skipped. Bumps cfg_version. Returns how many it reset.
int cfg_reset(const char *const *keys, int n);
// 0 when the last cfg_save / cfg_save_to failed to write (the values stay set in memory, the next save tries again).
int cfg_last_save_ok(void);
// Every setting with a value, for a bug report ("Copy system info"): the xcx.ini and cfg_set keys (name without
// XCX_, upper case; from_env 0), then the known XCX_ variables the environment sets (from_env 1).
void cfg_each_active(void (*cb)(const char *key, const char *value, int from_env, void *ctx), void *ctx);
// The same for text a player posts: a value of COOP_SECRET, COOP_ADDRESS or COOP_START (a way into their room, their
// addresses) is given as "(set)", from xcx.ini and from the environment alike.
void cfg_each_shown(void (*cb)(const char *key, const char *value, int from_env, void *ctx), void *ctx);
// The text of an xcx.ini for the same use: those settings' values replaced, also in a line without '=' and in one that
// is commented out. malloc'd, with a closing zero that *out_n leaves out; NULL without memory.
char *cfg_ini_shown(const char *text, size_t n, size_t *out_n);

// What the menu knows about a setting. key: without XCX_, upper case. def: what the consumer uses when the key is
// unset ("" = no fixed default, the consumer picks per machine). values: "0|1", "mailbox|fifo|immediate", a range
// "0..300", or NULL for free text. live: applies at once; the others are read at start.
typedef struct { const char *key, *def, *values; int live; } CfgMeta;
// The row of key (prefix and case ignored); NULL for a key the menu does not show.
const CfgMeta *cfg_meta(const char *key);
// The i-th row (0-based, table order); NULL past the last.
const CfgMeta *cfg_meta_at(int i);

// The setting's value for consumers: the environment or xcx.ini value, else the CfgMeta default. name has the XCX_
// prefix, like cfg_get; a name without a row is a bug (rt_fatal). A row with an empty default has no fixed value: its
// consumer reads cfg_get and keeps its own "unset" branch. An empty value counts as unset.
const char *cfg_value(const char *name);
// cfg_value parsed. A set value that does not parse (int: whole string; double: strtod) gives the default's number.
// cfg_bool: "0" is false, anything else true.
int cfg_int(const char *name);
double cfg_double(const char *name);
int cfg_bool(const char *name);
