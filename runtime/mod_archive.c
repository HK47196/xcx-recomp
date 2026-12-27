// The archive reader's process and the game's side of it: see mod_archive.h.
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#include <process.h>
#define fd_read _read
#define fd_write _write
#else
#include <unistd.h>
#define fd_read read
#define fd_write write
#endif

#include "mod_archive.h"
#include "mod_zip.h"
#include "platform/platform.h"

enum { EXIT_DONE, EXIT_BAD_REQUEST = 2, EXIT_NOT_WANTED = 3 };

// ---- the process

static _Atomic int answered;   // the answer is on its way: stdin closing is no cancel any more

// Its own thread, so it also ends a reader that is stuck: stdin closes when the game cancels, or when the game is gone.
static void stdin_watch(void *unused) {
    (void)unused;
    char c;
    while (fd_read(0, &c, 1) > 0) {}
    _exit(answered ? EXIT_DONE : EXIT_NOT_WANTED);
}

void mod_archive_last_words(void) { answered = 1; }

void mod_archive_say(const char *data, size_t n) {
    while (n) {
        int put = (int)fd_write(1, data, (unsigned)n);
        if (put <= 0) _exit(EXIT_NOT_WANTED);
        data += put, n -= (size_t)put;
    }
}

static int answer_line(const char *line) {
    mod_archive_last_words();
    mod_archive_say(line, strlen(line));
    return 1;
}

// Faults on purpose, for tests: only with XCX_ARCHIVE_FAULTS=1 in the environment the process was started with.
// Any other value than 1 names what a list or unpack answers instead of the truth; "deaf" does not even read the request.
static int fault(const char *request) {
    const char *on = getenv("XCX_ARCHIVE_FAULTS");
    if (!on || !*on || !strcmp(on, "0")) return 0;
    if (strcmp(on, "1")) {
        static const struct { const char *name, *answer; } lies[] = {
            {"nonsense", "how do you do\n"}, {"half", "f\t12"}, {"empty", "\n"}, {"reason", "X\tbecause\t\n"}, {"control", "X\tdamaged\ta\x1b[31m\x01z\xff\n"},
            {"badname", "f\t1\t../../evil.dll\nD\t1\t0\n"}, {"device", "f\t1\tromfs/aux.bdat\nD\t1\t0\n"},
            {"size", "f\t-7\ta.bdat\nD\t1\t0\n"}, {"count", "f\t1\ta.bdat\nD\t9\t0\n"}, {"liar", "D\t1\t99\n"},
        };
        for (size_t i = 0; i < sizeof lies / sizeof *lies; i++)
            if (!strcmp(on, lies[i].name)) return answer_line(lies[i].answer);
        if (!strcmp(on, "flood")) for (;;) mod_archive_say("f\t1\tromfs/a.bdat\n", 18);
        if (!strcmp(on, "line")) for (;;) mod_archive_say("aaaaaaaaaaaaaaaa", 16);
        if (!strcmp(on, "crash")) *(volatile int *)8 = 1;
        if (!strcmp(on, "hang")) for (volatile unsigned n = 0;; n++) {}
        return 0;
    }
    if (!strcmp(request, "crash")) *(volatile int *)8 = 1;
    if (!strcmp(request, "overrun")) {   // for a build with the address checker, which must see it
        volatile char *p = malloc(16);
        for (int i = 0; p && i < 17; i++) p[i] = 1;
        return answer_line("{\"ok\": true}\n");
    }
    if (!strcmp(request, "linger")) {   // answers, then ends late: the game has closed stdin by then
        answer_line("{\"ok\": true}\n");
        plat_sleep_ms(300);
        return 1;
    }
    if (!strcmp(request, "hang")) for (volatile unsigned n = 0;; n++) {}
    if (strcmp(request, "eat")) return 0;
    // how much memory the process gets: written to, since memory that is only asked for costs nothing
    unsigned mb = 0;
    for (volatile char *p; mb < 4096 && (p = malloc(16u << 20)); mb += 16)
        for (unsigned i = 0; i < 16u << 20; i += 4096) p[i] = 1;
    char line[64];
    snprintf(line, sizeof line, "{\"ok\": true, \"mb\": %u}\n", mb);
    return answer_line(line);
}

int mod_archive_serve(void) {
    const uint64_t up = plat_process_uptime_ns();
    if (!plat_helper_process(MOD_ARCHIVE_MEMORY)) return EXIT_BAD_REQUEST;   // no limit, no work
    const char *deaf = getenv("XCX_ARCHIVE_FAULTS");
    if (deaf && !strcmp(deaf, "deaf")) {
        plat_sleep_ms(20000);   // not for good: nothing but the game ends it
        return EXIT_NOT_WANTED;
    }
    // One line, or for the reader proper several with an empty one at the end; each line ends in a NUL here.
    size_t n = 0, cap = 1 << 16, line = 0;
    char *request = malloc(cap + 1);
    for (int more = 1; more && request;) {
        int got = n == cap ? 0 : (int)fd_read(0, request + n, (unsigned)(cap - n < 1u << 20 ? cap - n : 1u << 20));
        if (n == cap) {
            request = cap < MOD_ARCHIVE_NAMES * 2 ? realloc(request, (cap *= 2) + 1) : NULL;
            continue;
        }
        if (got <= 0) return EXIT_NOT_WANTED;
        for (size_t end = n + (size_t)got; n < end && more; n++) {
            if (request[n] != '\n') continue;
            request[n] = 0;
            if (n == line || (!line && strcmp(request, "list") && strcmp(request, "unpack"))) more = 0;
            line = n + 1;
        }
    }
    if (!request) return EXIT_BAD_REQUEST;
    request[n] = 0;
    if (!plat_thread_spawn(stdin_watch, NULL, "stdin", PLAT_STACK_MIN)) return EXIT_BAD_REQUEST;
    if (!strcmp(request, "ping")) {
        char line[64];
        snprintf(line, sizeof line, "{\"ok\": true, \"up_us\": %llu}\n", (unsigned long long)(up / 1000));
        answer_line(line);
    } else if (!fault(request) && !mod_archive_read(request)) {
        _exit(EXIT_BAD_REQUEST);
    }
    _exit(EXIT_DONE);   // at once: the thread above still waits on stdin
}

// ---- the reasons, for both sides

static const char *const REASONS[] = {
    [MOD_AR_OK] = "ok", [MOD_AR_OPEN] = "open", [MOD_AR_KIND] = "kind", [MOD_AR_DAMAGED] = "damaged",
    [MOD_AR_LOCKED] = "locked", [MOD_AR_VOLUME] = "volume", [MOD_AR_METHOD] = "method", [MOD_AR_UNSAFE] = "unsafe",
    [MOD_AR_MANY] = "many", [MOD_AR_LARGE] = "large", [MOD_AR_DISK] = "disk", [MOD_AR_WRITE] = "write", [MOD_AR_TWICE] = "twice",
    [MOD_AR_CHANGED] = "changed", [MOD_AR_MEMORY] = "memory", [MOD_AR_BIG_FILE] = "big-file",
    [MOD_AR_NO_START] = "no-start", [MOD_AR_STOPPED] = "stopped", [MOD_AR_SILENT] = "silent", [MOD_AR_CANCELED] = "canceled",
};
const char *mod_archive_reason(int why) {
    return why >= 0 && why < (int)(sizeof REASONS / sizeof *REASONS) ? REASONS[why] : "damaged";
}

void mod_archive_clean(char *text) {
    char ok[1024];   // it may be anything: only one that is a name keeps its own letters
    int name = mod_zip_name(text, ok, sizeof ok) >= 0;
    for (char *p = text; *p; p++)
        if ((unsigned char)*p < 0x20 || *p == 0x7f || (!name && (unsigned char)*p > 0x7f)) *p = '?';
}

// ---- the game's side

// A request on its way to a reader, from a thread of its own: a reader that does not read keeps that thread waiting, and
// not the one that hears a cancel. The thread is joined before the child's pipes are closed.
typedef struct {
    PlatChild *c;
    PlatThread *thread;
    const char *text;   // the caller's, until send_end
    size_t n;
} Sending;

static void send_thread(void *arg) {
    Sending *s = arg;   // when a write fails, the reader is gone, and its answer ends too
    if (plat_child_write(s->c, s->text, s->n)) plat_child_write(s->c, "\n", 1);
}

// Starts a reader and sends it text and a line end. MOD_ARCHIVE_OK or MOD_ARCHIVE_NO_START.
static int send_start(Sending *s, const char *text, size_t n) {
    char exe[4096];
    s->text = text, s->n = n;
    if (!plat_exe_path(exe, sizeof exe) || !(s->c = plat_child_start(exe, MOD_ARCHIVE_ARG, NULL))) return MOD_ARCHIVE_NO_START;
    if ((s->thread = plat_thread_new_ex(send_thread, s, "archive request", PLAT_STACK_MIN))) return MOD_ARCHIVE_OK;
    plat_child_stop(s->c);
    return MOD_ARCHIVE_NO_START;
}

// ended: the reader has answered or is ending, so this only waits for the end; else it is ended here. Its exit code, or -1.
static int send_end(Sending *s, int ended) {
    if (ended && plat_thread_join_ns(s->thread, 2000000000ull)) return plat_child_finish(s->c, 2000);
    plat_child_kill(s->c);   // which also ends a write it did not read
    plat_thread_join(s->thread);
    plat_child_stop(s->c);
    return -1;
}

int mod_archive_ask(const char *request, char *answer, size_t cap, uint32_t quiet_ms, int *code) {
    Sending s;
    if (code) *code = -1;
    if (cap) answer[0] = 0;
    if (!cap || send_start(&s, request, strlen(request)) != MOD_ARCHIVE_OK) return MOD_ARCHIVE_NO_START;
    int result = MOD_ARCHIVE_STOPPED;
    for (size_t n = 0; n + 1 < cap;) {
        long got = plat_child_read_for(s.c, answer + n, cap - 1 - n, quiet_ms);
        if (got == PLAT_CHILD_QUIET) result = MOD_ARCHIVE_SILENT;
        if (got <= 0) break;
        n += (size_t)got;
        answer[n] = 0;
        char *end = strpbrk(answer, "\r\n");
        if (end) {
            *end = 0;
            result = MOD_ARCHIVE_OK;
            break;
        }
    }
    if (result != MOD_ARCHIVE_OK) answer[0] = 0;   // half a line is no answer
    int ended = send_end(&s, result != MOD_ARCHIVE_SILENT);
    if (code) *code = ended;
    return result;
}

uint32_t mod_archive_quiet_ms = MOD_ARCHIVE_QUIET_MS;

static int refuse(ModArchiveError *err, int why, const char *detail) {
    err->why = why;
    snprintf(err->detail, sizeof err->detail, "%s", detail ? detail : "");
    mod_archive_clean(err->detail);   // the reader's text is not taken on trust either
    return 0;
}

typedef struct {
    Sending s;
    char buf[1 << 16];
    size_t at, n;
    uint64_t done, heard, ticked;   // bytes written by its word; when it last said something, when tick was last called
    ModArchiveTick tick;
    void *ctx;
    ModArchiveError *err;
} Talk;

// The next line of the answer without its end, valid until the next call; NULL with err set.
static char *hear(Talk *t) {
    for (;;) {
        uint64_t now = plat_now_ms();
        if (t->tick && now - t->ticked >= 250) {
            t->ticked = now;
            if (!t->tick(t->done, t->ctx)) return refuse(t->err, MOD_AR_CANCELED, ""), NULL;
        }
        char *end = memchr(t->buf + t->at, '\n', t->n - t->at);
        if (end) {
            char *line = t->buf + t->at;
            *end = 0;
            t->at = (size_t)(end + 1 - t->buf);
            if (strlen(line) != (size_t)(end - line)) return refuse(t->err, MOD_AR_STOPPED, "a line with a NUL"), NULL;
            if (line[0] != 'P' || line[1] != '\t') return line;
            t->done = strtoull(line + 2, NULL, 10);
            continue;
        }
        memmove(t->buf, t->buf + t->at, t->n -= t->at);
        t->at = 0;
        if (t->n == sizeof t->buf) return refuse(t->err, MOD_AR_STOPPED, "a line without an end"), NULL;
        long got = plat_child_read_for(t->s.c, t->buf + t->n, sizeof t->buf - t->n, 100);
        if (got > 0) {
            t->n += (size_t)got;
            t->heard = plat_now_ms();
        } else if (got != PLAT_CHILD_QUIET) {
            return refuse(t->err, MOD_AR_STOPPED, "it ended without an answer"), NULL;
        } else if (plat_now_ms() - t->heard > mod_archive_quiet_ms) {
            return refuse(t->err, MOD_AR_SILENT, ""), NULL;
        }
    }
}

// Starts a reader with request, all but the empty line at its end; it must stay until talk_end. NULL with *err.
static Talk *talk(const char *request, size_t n, ModArchiveTick tick, void *ctx, ModArchiveError *err) {
    Talk *t = calloc(1, sizeof *t);
    if (!t) return refuse(err, MOD_AR_MEMORY, ""), NULL;
    t->tick = tick, t->ctx = ctx, t->err = err;
    if (send_start(&t->s, request, n) != MOD_ARCHIVE_OK) {
        refuse(err, MOD_AR_NO_START, "");
        free(t);
        return NULL;
    }
    t->heard = t->ticked = plat_now_ms();
    return t;
}
static void talk_end(Talk *t, int ok) {
    send_end(&t->s, ok);
    free(t);
}

static int number(const char *text, char **end, int64_t *v) {
    if (*text != '-' && (*text < '0' || *text > '9')) return 0;
    errno = 0;
    *v = strtoll(text, end, 10);
    return !errno;
}

// The last line, "D <count> <bytes>" or "X <reason> <detail>": 1 when it says all went well with this count.
static int last_line(const char *line, int64_t count, int64_t *bytes, ModArchiveError *err) {
    char *end;
    int64_t n;
    if (line[0] == 'D' && line[1] == '\t') {
        if (number(line + 2, &end, &n) && *end == '\t' && n == count && number(end + 1, &end, bytes) && !*end) return 1;
        return refuse(err, MOD_AR_STOPPED, "a count that is not right");
    }
    if (line[0] == 'X' && line[1] == '\t') {
        const char *name = line + 2, *tab = strchr(name, '\t');
        for (int i = MOD_AR_OPEN; tab && i < MOD_AR_FROM_READER; i++)
            if (strlen(REASONS[i]) == (size_t)(tab - name) && !memcmp(REASONS[i], name, (size_t)(tab - name)))
                return refuse(err, i, tab + 1);
    }
    return refuse(err, MOD_AR_STOPPED, "an answer that is none");
}

// A path as a line of the request: a line end in it (Linux allows one) would be a second line.
static int path_ok(const char *path, ModArchiveError *err) {
    return *path && !strpbrk(path, "\r\n") ? 1 : refuse(err, MOD_AR_OPEN, "");
}

void mod_archive_list_free(ModArchiveList *list) {
    free(list->entry);
    free(list->names);
    memset(list, 0, sizeof *list);
}

int mod_archive_list(const char *path, ModArchiveList *list, ModArchiveTick tick, void *ctx, ModArchiveError *err) {
    memset(list, 0, sizeof *list);
    memset(err, 0, sizeof *err);
    char request[4096 + 16];
    if (!path_ok(path, err)) return 0;
    int len = snprintf(request, sizeof request, "list\n%s\n", path);
    if (len >= (int)sizeof request || !plat_file_stat(path, &list->size, &list->mtime)) return refuse(err, MOD_AR_OPEN, "");
    Talk *t = talk(request, (size_t)len, tick, ctx, err);
    if (!t) return 0;
    size_t names_n = 0, names_cap = 0;
    int cap = 0, ok = 0;
    for (char *line; (line = hear(t));) {
        if ((line[0] != 'f' && line[0] != 'd') || line[1] != '\t') {
            int64_t bytes;
            ok = last_line(line, list->n, &bytes, err);
            break;
        }
        char *end, name[1024];
        int64_t size;
        int dir = line[0] == 'd';
        // the same rules again, and the name exactly as they leave it: 0 is a folder's name with '/' at its end
        if (!number(line + 2, &end, &size) || *end != '\t' || size < 0 || mod_zip_name(end + 1, name, sizeof name) != 1 ||
            strcmp(name, end + 1)) {
            refuse(err, MOD_AR_STOPPED, "an entry that is none");
            break;
        }
        size_t n = strlen(name) + 1;
        if (list->n == MOD_ARCHIVE_ENTRIES || names_n + n > MOD_ARCHIVE_NAMES) {
            refuse(err, MOD_AR_STOPPED, "too many entries");
            break;
        }
        if (list->n == cap) {
            ModArchiveEntry *more = realloc(list->entry, (size_t)(cap = cap ? cap * 2 : 256) * sizeof *more);
            if (!more) { refuse(err, MOD_AR_MEMORY, ""); break; }
            list->entry = more;
        }
        if (names_n + n > names_cap) {
            char *more = realloc(list->names, names_cap = names_cap * 2 + (1 << 16));
            if (!more) { refuse(err, MOD_AR_MEMORY, ""); break; }
            list->names = more;
        }
        memcpy(list->names + names_n, name, n);
        list->entry[list->n++] = (ModArchiveEntry){NULL, size, dir};
        names_n += n;
    }
    talk_end(t, ok);
    if (!ok) {
        mod_archive_list_free(list);
        return 0;
    }
    const char *name = list->names;   // where the text stays now
    for (int i = 0; i < list->n; i++, name += strlen(name) + 1) list->entry[i].name = name;
    return 1;
}

int mod_archive_unpack(const char *path, const ModArchiveList *list, const ModArchivePick *picks, int n,
                       const char *folder, ModArchiveTick tick, void *ctx, ModArchiveError *err) {
    memset(err, 0, sizeof *err);
    if (!path_ok(path, err) || !path_ok(folder, err)) return 0;
    int64_t size, mtime, disk = plat_disk_free(folder);
    if (!plat_file_stat(path, &size, &mtime)) return refuse(err, MOD_AR_OPEN, "");
    if (size != list->size || mtime != list->mtime) return refuse(err, MOD_AR_CHANGED, "");
    // What it may write: 16 GB, or less when the disk has less room.
    uint64_t room = disk < 0 ? MOD_ZIP_LIMIT : (uint64_t)disk > MOD_ARCHIVE_DISK_LEFT ? (uint64_t)disk - MOD_ARCHIVE_DISK_LEFT : 0;
    uint64_t limit = room < MOD_ZIP_LIMIT ? room : MOD_ZIP_LIMIT, sum = 0;
    int too_large = room < MOD_ZIP_LIMIT ? MOD_AR_DISK : MOD_AR_LARGE;
    size_t cap = strlen(path) + strlen(folder) + 64, len = 0;
    for (int i = 0; i < n; i++) {
        char name[1024];
        if (picks[i].entry < 0 || picks[i].entry >= list->n || (i && picks[i].entry <= picks[i - 1].entry) ||
            list->entry[picks[i].entry].dir || mod_zip_name(picks[i].target, name, sizeof name) != 1 || strcmp(name, picks[i].target))
            return refuse(err, MOD_AR_UNSAFE, picks[i].target);
        cap += strlen(picks[i].target) + 40;
        uint64_t one = (uint64_t)list->entry[picks[i].entry].size;
        if (one > limit - sum) return refuse(err, too_large, picks[i].target);
        sum += one;
    }
    if (n <= 0) return refuse(err, MOD_AR_UNSAFE, "");
    char *request = malloc(cap);
    if (!request) return refuse(err, MOD_AR_MEMORY, "");
    len = (size_t)snprintf(request, cap, "unpack\n%s\n%s\n%llu\n", path, folder, (unsigned long long)limit);
    for (int i = 0; i < n; i++)
        len += (size_t)snprintf(request + len, cap - len, "%d\t%lld\t%s\n", picks[i].entry,
                                (long long)list->entry[picks[i].entry].size, picks[i].target);
    Talk *t = talk(request, len, tick, ctx, err);
    if (!t) return free(request), 0;
    int64_t bytes = 0;
    char *line = hear(t);
    int ok = line && last_line(line, n, &bytes, err);
    talk_end(t, ok);
    free(request);
    if (!ok) {
        if (err->why == MOD_AR_LARGE) err->why = too_large;
        return 0;
    }
    // Its word is not taken for it: every file is there, with the size the list gave.
    for (int i = 0; i < n; i++) {
        char file[8192];
        int64_t want = list->entry[picks[i].entry].size, got = -1;
        if (snprintf(file, sizeof file, "%s/%s", folder, picks[i].target) < (int)sizeof file) got = plat_file_size(file);
        if (got != want) return refuse(err, MOD_AR_STOPPED, "a file that is not what the list said");
    }
    return sum == (uint64_t)bytes ? 1 : refuse(err, MOD_AR_STOPPED, "sizes that do not add up");
}
