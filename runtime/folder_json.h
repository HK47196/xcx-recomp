// A small JSON reader for the files in a mod's folder (runtime/mod_was.c): it walks the text once, member by
// member, and builds nothing. After any mistake `bad` is set, every call answers 0 and the walk ends, so a caller checks
// folder_json_end() once and drops what it gathered.
//
//     FolderJson j = folder_json(text, size);
//     char key[64], name[64];
//     for (folder_json_open(&j, '{'); folder_json_member(&j, key, sizeof key);)
//         if (!strcmp(key, "name")) folder_json_string(&j, name, sizeof name); else folder_json_skip(&j);
//     if (!folder_json_end(&j)) ...
#pragma once
#include <stddef.h>

typedef struct { const char *p, *end; int depth, first, bad; } FolderJson;
enum { FOLDER_JSON_DEPTH = 32 };   // objects and lists inside each other, as mod_page.c and mod_state.c read them

FolderJson folder_json(const char *text, size_t size);
int folder_json_open(FolderJson *j, char kind);   // '{' or '['; anything else there is a mistake
// The next member of the object (its name in key), or the next item of the list: 1 with the value to be read now, 0 at the
// end. A name that doesn't fit is "".
int folder_json_member(FolderJson *j, char *key, size_t cap);
int folder_json_item(FolderJson *j);
// The value: 1 when it is of that kind. A value of another kind is skipped, and a string that doesn't fit is "": both
// answer 0 and are no mistake. \u0000 reads as \u0001, which no text of ours may hold.
int folder_json_string(FolderJson *j, char *out, size_t cap);
int folder_json_opens(FolderJson *j, char kind);  // 1 and opened when the value is that kind, else skipped
void folder_json_skip(FolderJson *j);
char folder_json_peek(FolderJson *j);   // the value's first character, 0 at the end of the text
int folder_json_end(FolderJson *j);   // 1 when the whole text was read without a mistake
