// Old names of a mod's settings: "was" at the top level of mod.json.
//
//     "was": { "settings": { "speed": ["pace", "rate"],          the setting "speed" was "pace", and "rate" before that
//                            "mode.fast": ["quick"],             the option "fast" of "mode" was "quick"
//                            "camera": [{ "key": "free-camera",  "camera" was "free-camera", with other values
//                                         "values": { "false": "fixed", "true": "free" } }] } }
//
// The names are used when the stored values are read (runtime/mod_settings.c): a setting without a line of its own in
// mod-settings/<id>.ini takes the newest old name's. Nothing is written then, and a setting's old lines stay in the file,
// so the version before finds them. A setting may name itself ("speed": ["speed"]), for a stored value that no longer fits:
// a whole number then goes to the range's nearest end, as it does under an old name, and "values" can say what others are
// now. That and an old option change the setting's own line, so the save that rewrites it keeps a copy of the file first.
//
// A mistake skips its own entry and never the page. A setting or option listed twice counts once, the first, so a page has
// MOD_WAS_NAMES names for each at most. mod_was_parse and mod_was_value know no files and no log.
#pragma once
#include "mod_settings.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOD_WAS_NAMES 8      // old names of one setting or option
#define MOD_WAS_VALUES 16    // entries of one "values"
#define MOD_WAS_NOTES 20     // skipped entries note hears of; one more line says that there are others
// The names in a mod.json that fit the page; NULL when it has none. note hears each entry that is skipped: where
// ("was.settings.speed") and why, in English. Free with mod_was_free.
typedef void (*ModWasNote)(void *ctx, const char *where, const char *why);
ModWas *mod_was_parse(const char *json, size_t n, const ModView *page, ModWasNote note, void *ctx);
void mod_was_free(ModWas *w);
// A stored line, key and text ("i:5"), read for the page's field: 0 when key is no name of it, else how old the name is
// (1: its own or the newest). *fits: whether the text gives a value of the field, then in *value.
int mod_was_value(const ModWas *w, const ModView *page, int field, const char *key, const char *text, int *value, int *fits);
int mod_was_named(const ModWas *w, const char *key);   // key is an old name of any field

// From now on stored values are read with the names in mods/<id>/mod.json. Once, before the first page is read.
void mod_was_install(void);

#ifdef __cplusplus
}
#endif
