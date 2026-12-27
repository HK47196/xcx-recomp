// The archive reader: a second, short process of this program (xcx --mod-archive) that opens the archives a player
// downloaded. A file made to harm its reader ends that process, not the game: a crash, a hang and its memory stay there.
// The process has no window, no log and no settings; it reads one request from stdin and answers in lines on stdout
// (mod_archive_read.c has both). The game takes nothing it says on trust: names are checked again here, and what it
// wrote is measured. stdin stays open while the game wants the answer: when it closes (cancel, or the game is gone), the
// process ends.
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MOD_ARCHIVE_ARG "--mod-archive"
#ifndef MOD_ARCHIVE_MEMORY   // (a build with the address checker needs more)
#define MOD_ARCHIVE_MEMORY (1ull << 30)   // what the process may allocate
#endif

// main.c, before anything else in main: the whole life of the reading process. Its exit code.
int mod_archive_serve(void);

enum {
    MOD_ARCHIVE_OK,
    MOD_ARCHIVE_NO_START,   // the process could not be started
    MOD_ARCHIVE_STOPPED,    // it ended without an answer: a crash, or a file it could not take
    MOD_ARCHIVE_SILENT,     // no answer for quiet_ms: it was ended
};
// The game's side: starts the process, sends a request of one line (without its newline) and waits for the answer's line:
// what the plan's "archive" line and the tests ask. Blocks: never on the game's own threads. *code (may be NULL): the exit code, -1 when the process was ended or killed.
int mod_archive_ask(const char *request, char *answer, size_t cap, uint32_t quiet_ms, int *code);

void mod_archive_probe_init(void);   // boot.c, behind TEST_HOOKS_ON(): plan line "archive" (mod_archive_probe.c)

// Why an archive was not read, for a line of ours on screen. The first part also travels between the two processes, by
// name (mod_archive.c, REASONS).
enum {
    MOD_AR_OK,
    MOD_AR_OPEN,         // the file could not be opened
    MOD_AR_KIND,         // not a zip, RAR or 7z
    MOD_AR_DAMAGED,
    MOD_AR_LOCKED,       // a password, on the files or on their names
    MOD_AR_VOLUME,       // one piece of an archive in several files
    MOD_AR_METHOD,       // a compression, or an archive feature, this reader does not have
    MOD_AR_UNSAFE,       // a name nothing may write, a link, a device; which one is in detail
    MOD_AR_MANY,         // more than MOD_ARCHIVE_ENTRIES entries, or too much text in their names
    MOD_AR_LARGE,        // unpacks to more than MOD_ZIP_LIMIT (a 7z or a RAR 5: all of it, wanted or not), or a zip of more than MOD_ARCHIVE_ZIP_MAX
    MOD_AR_DISK,         // unpacks to more than the disk has room for
    MOD_AR_WRITE,        // a file could not be written
    MOD_AR_TWICE,        // the same file twice, or a file where a folder is needed
    MOD_AR_CHANGED,      // not the archive that was listed
    MOD_AR_MEMORY,
    MOD_AR_BIG_FILE,     // a zip's file that MOD_ARCHIVE_MEMORY has no room for: those are unpacked in memory
    MOD_AR_FROM_READER,  // ---- from here on only the game's side says it
    MOD_AR_NO_START = MOD_AR_FROM_READER,
    MOD_AR_STOPPED,      // the reader crashed, or answered what no reader of ours says
    MOD_AR_SILENT,       // nothing from it for MOD_ARCHIVE_QUIET_MS
    MOD_AR_CANCELED,
};
#define MOD_ARCHIVE_ENTRIES 100000
#define MOD_ARCHIVE_NAMES ((size_t)64 << 20)       // bytes all names may take
#define MOD_ARCHIVE_ZIP_MAX ((uint64_t)2 << 30)    // a zip's own size
#define MOD_ARCHIVE_DISK_LEFT ((uint64_t)512 << 20)   // what an unpack leaves free
#define MOD_ARCHIVE_QUIET_MS 30000

typedef struct { const char *name; int64_t size; int dir; } ModArchiveEntry;   // '/' between parts, none at the end
typedef struct {
    ModArchiveEntry *entry;   // in the archive's order
    int n;
    int64_t size, mtime;      // the archive file's own, when it was listed
    char *names;              // what entry[].name points into
} ModArchiveList;
typedef struct { int entry; const char *target; } ModArchivePick;   // an entry's index, and its path below the out folder
typedef struct { int why; char detail[256]; } ModArchiveError;      // detail: a name or a reason, for the log, may be ""; it may come from the archive, so it is not for the screen as it is

// Called about four times a second with the bytes written so far (0 while listing), also while the request is still being
// sent; returning 0 cancels.
typedef int (*ModArchiveTick)(uint64_t done, void *ctx);

// Both block (a worker thread's job) and return 1, or 0 with *err. Names in a list have passed mod_zip_name.
int mod_archive_list(const char *path, ModArchiveList *list, ModArchiveTick tick, void *ctx, ModArchiveError *err);
void mod_archive_list_free(ModArchiveList *list);
// Unpacks the picked files (sorted by entry, each once) of the archive that was listed below folder, which exists and is
// empty. Nothing is ever written over a file that is there. On failure the folder may hold part of the files: the caller
// deletes it.
int mod_archive_unpack(const char *path, const ModArchiveList *list, const ModArchivePick *picks, int n,
                       const char *folder, ModArchiveTick tick, void *ctx, ModArchiveError *err);
extern uint32_t mod_archive_quiet_ms;   // MOD_ARCHIVE_QUIET_MS; tests ask for less

// ---- between mod_archive.c and mod_archive_read.c, in the process
const char *mod_archive_reason(int why);
void mod_archive_clean(char *text);                  // control characters become '?', and in what is no name all but ASCII; both sides do it
void mod_archive_say(const char *data, size_t n);    // onto stdout; the process ends when nobody reads it
void mod_archive_last_words(void);                   // before the last line: stdin closing is no cancel any more
// request: its lines, each ending in a NUL, then an empty one. 0 when it is none of the reader's.
int mod_archive_read(char *request);

#ifdef __cplusplus
}
#endif
