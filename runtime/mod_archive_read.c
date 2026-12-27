// What the archive reader's process does with an archive (mod_archive.h): zips through mod_zip.c, RAR 4, RAR 5 and
// 7z through libarchive's readers (deps/libarchive, with liblzma from deps/xz). Runs in that process only.
//
// A request is lines with an empty one at the end:
//     list, <archive>
//     unpack, <archive>, <folder>, <limit>, then "<entry> <size> <target>" for each wanted file, ascending
// The answer: for list one line "f|d <size> <name>" per entry, in the archive's order; for both a line "P <bytes
// written>" now and then as the work moves on; last "D <count> <bytes>" or "X <reason> <detail>". A tab stands between
// fields. No text with a control character is sent, so an archive cannot make a line of its own.
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LIBARCHIVE_STATIC 1
#include "../deps/libarchive/pristine/libarchive/archive.h"
#include "../deps/libarchive/pristine/libarchive/archive_entry.h"

#include "mod_archive.h"
#include "mod_zip.h"
#include "platform/platform.h"

// ---- saying things

static char out_buf[1 << 16];
static size_t out_n;
static uint64_t out_at, written;   // when the last lines went out; bytes written so far

static void flush(void) {
    if (out_n) mod_archive_say(out_buf, out_n);
    out_n = 0;
    out_at = plat_now_ms();
}
static void say(const char *line) {   // with its newline
    size_t n = strlen(line);
    if (out_n + n > sizeof out_buf) flush();
    memcpy(out_buf + out_n, line, n);
    out_n += n;
}
static void alive(void) {   // called often; says something four times a second
    if (plat_now_ms() - out_at < 250) return;
    char line[40];
    snprintf(line, sizeof line, "P\t%llu\n", (unsigned long long)written);
    say(line);
    flush();
}

static int why;              // the first thing that went wrong
static char detail[200];
static int fail(int reason, const char *text) {
    if (why) return 0;
    why = reason;
    snprintf(detail, sizeof detail, "%s", text ? text : "");
    mod_archive_clean(detail);
    return 0;
}

// ---- the request

typedef struct { uint32_t entry; int64_t size; const char *target; } Want;
static const char *folder;   // NULL: list
static uint64_t limit;
static Want *want;
static uint32_t want_n, want_at;

// ---- one entry, of any kind of archive

static uint32_t entries;
static size_t names;
static PlatFile *file;   // being written
static uint64_t file_n, file_size;   // bytes written of it, and how many the archive says it has
static char file_path[8192];
static uint32_t files;

// Whether file_path has a file where one of its folders below the out folder should be.
static int file_above(void) {
    int found = 0;
    for (char *p = file_path + strlen(folder) + 1; !found && (p = strchr(p, '/')); p++) {
        *p = 0;
        found = plat_fs_kind(file_path) == PLAT_FS_FILE;
        *p = '/';
    }
    return found;
}

// The entry at hand, its name passed by mod_zip_name. 1: unpack it, its bytes go to put; 0: go on; -1: stop.
static int entry(uint32_t index, const char *name, int64_t size, int dir) {
    alive();
    if (size < 0) return fail(MOD_AR_DAMAGED, name), -1;
    names += strlen(name) + 1;
    if (++entries > MOD_ARCHIVE_ENTRIES || names > MOD_ARCHIVE_NAMES) return fail(MOD_AR_MANY, ""), -1;
    if (!folder) {
        char line[1100];
        snprintf(line, sizeof line, "%c\t%lld\t%s\n", dir ? 'd' : 'f', dir ? 0 : (long long)size, name);
        say(line);
        return 0;
    }
    if (want_at == want_n || want[want_at].entry != index) return 0;
    const Want *w = &want[want_at++];
    if (dir || size != w->size) return fail(MOD_AR_CHANGED, name), -1;
    if ((uint64_t)size > limit - written) return fail(MOD_AR_LARGE, name), -1;
    snprintf(file_path, sizeof file_path, "%s/%s", folder, w->target);
    char *slash = strrchr(file_path, '/');
    *slash = 0;
    plat_file_mkdir_p(file_path);
    *slash = '/';
    int err = 0;
    file = plat_fs_create(file_path, &err);
    if (!file) {   // something is there (Windows: access denied for a folder), or the path can't be made, as one too long
        int taken = err == PLAT_FS_EXISTS || file_above() || plat_dir_exists(file_path);
        return fail(taken ? MOD_AR_TWICE : MOD_AR_WRITE, w->target), -1;
    }
    file_n = 0, file_size = (uint64_t)size;
    return 1;
}

static int put(const uint8_t *data, size_t n, void *unused) {
    (void)unused;
    while (n) {
        uint32_t k = n > 1u << 20 ? 1u << 20 : (uint32_t)n;
        if (k > file_size - file_n) return fail(MOD_AR_DAMAGED, "a file is larger than the archive says");
        if (plat_file_pwrite(file, data, k, file_n) != k) return fail(MOD_AR_WRITE, file_path + strlen(folder) + 1);
        data += k, n -= k, file_n += k, written += k;
        alive();
    }
    return 1;
}

static int entry_done(void) {
    if (!file) return 1;
    plat_file_close(file);
    file = NULL;
    files++;
    return file_n == file_size || fail(MOD_AR_DAMAGED, "a file is smaller than the archive says");
}

// ---- zip

static int zip_each(const ModZipItem *item, void *unused) {
    (void)unused;
    if (!entry_done()) return -1;
    return entry(item->index, item->name, (int64_t)item->size, item->dir);
}

static int zip_reason(const char *text) {
    static const struct { const char *text; int why; } all[] = {
        {MOD_ZIP_NOT_ZIP, MOD_AR_DAMAGED}, {MOD_ZIP_64, MOD_AR_METHOD}, {MOD_ZIP_LOCKED, MOD_AR_LOCKED}, {MOD_ZIP_METHOD, MOD_AR_METHOD},
        {MOD_ZIP_UNSAFE, MOD_AR_UNSAFE}, {MOD_ZIP_LONG, MOD_AR_UNSAFE}, {MOD_ZIP_VOLUME, MOD_AR_VOLUME}, {MOD_ZIP_NO_MEMORY, MOD_AR_BIG_FILE},
    };
    for (size_t i = 0; i < sizeof all / sizeof *all; i++)
        if (!strcmp(text, all[i].text)) return all[i].why;
    return strstr(text, "16 GB") ? MOD_AR_LARGE : MOD_AR_DAMAGED;
}

static int read_zip(PlatFile *f, uint64_t size) {
    if (size > MOD_ARCHIVE_ZIP_MAX) return fail(MOD_AR_LARGE, "");
    const uint8_t *zip = plat_file_map(f);   // not memory of ours: the limit does not count it
    if (!zip) return fail(MOD_AR_OPEN, "");
    mod_inflate_alive = alive;
    const char *err = mod_zip_walk(zip, size, zip_each, put, NULL);
    if (err) return fail(zip_reason(err), err);
    return entry_done() && !why;
}

// ---- RAR and 7z

typedef struct { PlatFile *f; uint64_t at, size; uint8_t buf[1 << 16]; } Source;

static la_ssize_t src_read(struct archive *a, void *ctx, const void **data) {
    Source *s = ctx;
    alive();
    int64_t n = plat_file_pread(s->f, s->buf, sizeof s->buf, s->at);
    if (n < 0) {
        archive_set_error(a, EIO, "the file could not be read");
        return -1;
    }
    s->at += (uint64_t)n;
    *data = s->buf;
    return (la_ssize_t)n;
}
static la_int64_t src_skip(struct archive *a, void *ctx, la_int64_t n) {
    (void)a;
    Source *s = ctx;
    if (n <= 0 || s->at >= s->size) return 0;
    uint64_t k = (uint64_t)n > s->size - s->at ? s->size - s->at : (uint64_t)n;
    s->at += k;
    return (la_int64_t)k;
}
static la_int64_t src_seek(struct archive *a, void *ctx, la_int64_t off, int whence) {
    (void)a;
    Source *s = ctx;
    int64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (int64_t)s->at : (int64_t)s->size, to;
    if (__builtin_add_overflow(base, off, &to) || to < 0 || (uint64_t)to > s->size) return ARCHIVE_FATAL;
    s->at = (uint64_t)to;
    return to;
}

// libarchive's word for why it stopped.
static int library_fail(struct archive *a) {
    const char *text = archive_error_string(a);
    if (!text) text = "";
    if (archive_errno(a) == ENOMEM || strstr(text, "allocate memory")) return fail(MOD_AR_MEMORY, text);
    if (archive_read_has_encrypted_entries(a) > 0) return fail(MOD_AR_LOCKED, text);
    if (strstr(text, "nsupported") || strstr(text, "not supported") || strstr(text, "codec ID") ||
        strstr(text, "solid archive support")) return fail(MOD_AR_METHOD, text);
    return fail(MOD_AR_DAMAGED, text);
}

// One of RAR 5's numbers: seven bits a byte, the high bit when more follow.
static int vint(const uint8_t **p, const uint8_t *end, uint64_t *v) {
    *v = 0;
    for (int shift = 0; *p < end && shift < 63; shift += 7) {
        uint8_t b = *(*p)++;
        *v |= (uint64_t)(b & 0x7f) << shift;
        if (!(b & 0x80)) return 1;
    }
    return 0;
}

// Whether the archive's files may be packed in one run: to reach one, all before it are unpacked. A 7z, and every RAR 5, as
// a header further on can make it solid.
static int one_run;

// The main header's own words on volumes and passwords, which libarchive tells late or as damage, and on one_run.
static void rar_header(const uint8_t *h, size_t n) {
    const uint8_t *end = h + n;
    if (n >= 12 && !memcmp(h, "Rar!\x1a\x07\x00", 7)) {   // CRC (2), type (1), flags (2)
        unsigned flags = h[10] | (unsigned)h[11] << 8;
        if (h[9] != 0x73) return;
        if (flags & 0x80) fail(MOD_AR_LOCKED, "");
        else if (flags & 0x01) fail(MOD_AR_VOLUME, "");
    } else if (n > 12) {   // signature (8), CRC (4), then numbers: size, type, flags, sizes, the archive's flags
        const uint8_t *p = h + 12;
        uint64_t size, type, flags, extra, archive;
        one_run = 1;
        if (!vint(&p, end, &size) || !vint(&p, end, &type) || !vint(&p, end, &flags)) return;
        if (type == 4) fail(MOD_AR_LOCKED, "");
        if (type != 1 || ((flags & 1) && !vint(&p, end, &extra)) || ((flags & 2) && !vint(&p, end, &extra))) return;
        if (vint(&p, end, &archive) && (archive & 1)) fail(MOD_AR_VOLUME, "");
    }
}

// A 7z starts with where its list of files is: at its very end. One that says it is past this file's end is the first
// piece of several, or was cut off while downloading; the name tells which.
static void seven_header(const uint8_t *h, size_t n, uint64_t size, const char *path) {
    uint64_t at, list;
    if (n < 32) return;
    memcpy(&at, h + 12, 8), memcpy(&list, h + 20, 8);
    if (at < size && list < size && 32 + at + list <= size) return;
    const size_t k = strlen(path);
    fail(k > 4 && !strcmp(path + k - 4, ".001") ? MOD_AR_VOLUME : MOD_AR_DAMAGED, "the archive goes on past the end of the file");
}

static struct archive *library_open(Source *s, int seven) {
    struct archive *a = archive_read_new();
    if (!a) return fail(MOD_AR_MEMORY, ""), NULL;
    s->at = 0;
    if (seven) archive_read_support_format_7zip(a);
    else archive_read_support_format_rar(a), archive_read_support_format_rar5(a);
    archive_read_set_read_callback(a, src_read);
    archive_read_set_skip_callback(a, src_skip);
    archive_read_set_seek_callback(a, src_seek);
    archive_read_set_callback_data(a, s);
    if (archive_read_open1(a) != ARCHIVE_OK) return library_fail(a), NULL;
    return a;
}

// The list of a 7z says nothing of whether its files can be unpacked: the first one's first byte tells, so that one packed in a way
// this reader does not have, or for more memory than there is, is refused before the player is asked. (Its first run of files only.)
static int seven_starts(Source *s) {
    struct archive_entry *e;
    struct archive *a = library_open(s, 1);
    if (!a) return 0;
    for (int r; (r = archive_read_next_header(a, &e)) != ARCHIVE_EOF;) {
        char c;
        if (r != ARCHIVE_OK && r != ARCHIVE_WARN) return library_fail(a);
        if (archive_entry_filetype(e) == AE_IFREG && archive_entry_size(e) > 0) return archive_read_data(a, &c, 1) == 1 || library_fail(a);
    }
    return 1;
}

static int read_library(PlatFile *f, uint64_t size, int seven) {
    Source *s = malloc(sizeof *s);
    uint8_t *buf = malloc(1 << 16);
    if (!s || !buf) return fail(MOD_AR_MEMORY, "");   // the process ends: nothing to free
    s->f = f, s->size = size;
    struct archive *a = library_open(s, seven);
    if (!a) return 0;
    uint64_t all = 0;
    for (uint32_t index = 0;; index++) {
        struct archive_entry *e;
        int r = archive_read_next_header(a, &e);
        if (r == ARCHIVE_EOF && seven && !folder) {
            archive_read_free(a);   // its list may be large
            return seven_starts(s);
        }
        if (r == ARCHIVE_EOF) return 1;
        if (r != ARCHIVE_OK && r != ARCHIVE_WARN) return library_fail(a);
        const char *raw = archive_entry_pathname_utf8(e);   // no fallback to the raw bytes: those may not be UTF-8
        char name[1024];
        int kind = raw ? mod_zip_name(raw, name, sizeof name) : -1;
        int type = archive_entry_filetype(e);
        if (archive_entry_is_encrypted(e)) return fail(MOD_AR_LOCKED, kind >= 0 ? name : "");
        // (a file without a size is one of RAR 5's links that libarchive does not know: a junction, a copy of another file)
        if (kind < 0 || (type == AE_IFREG && !archive_entry_size_is_set(e)) || archive_entry_hardlink(e) || archive_entry_symlink(e) || archive_entry_sparse_count(e) ||
            (type != AE_IFREG && type != AE_IFDIR))
            return fail(MOD_AR_UNSAFE, kind >= 0 ? name : raw ? raw : "");
        int64_t bytes = type == AE_IFREG ? archive_entry_size(e) : 0;
        // In one run the limit is on all files, not only on the wanted ones.
        if (one_run && bytes > 0 && (all += (uint64_t)bytes) > MOD_ZIP_LIMIT) return fail(MOD_AR_LARGE, name);
        int go = entry(index, name, bytes, type == AE_IFDIR);
        if (go < 0) return 0;
        if (!go) {
            if (folder && want_at == want_n) return 1;   // the rest is not wanted
            if (archive_read_data_skip(a) < ARCHIVE_WARN) return library_fail(a);
            continue;
        }
        la_ssize_t n;
        while ((n = archive_read_data(a, buf, 1 << 16)) > 0)
            if (!put(buf, (size_t)n, NULL)) return 0;
        if (n < 0) return library_fail(a);
        if (!entry_done()) return 0;
    }
}

// ---- the whole request

static char *next_line(char **at) {
    char *line = *at;
    if (*line) *at += strlen(line) + 1;
    return line;
}

static int parse(char *at, const char **path) {
    char *verb = next_line(&at);
    *path = next_line(&at);
    if (!**path) return 0;
    if (!strcmp(verb, "list")) return !*at;
    if (strcmp(verb, "unpack")) return 0;
    folder = next_line(&at);
    char *end, *text = next_line(&at);
    limit = strtoull(text, &end, 10);
    if (!*folder || strlen(folder) > 4096 || !*text || *end) return 0;
    uint32_t cap = 0;
    for (char *line; *(line = next_line(&at));) {
        if (want_n == cap) {
            Want *more = realloc(want, (cap = cap ? cap * 2 : 256) * sizeof *want);
            if (!more) return 0;
            want = more;
        }
        Want *w = &want[want_n];
        w->entry = (uint32_t)strtoul(line, &end, 10);
        if (*end != '\t' || (want_n && w->entry <= want[want_n - 1].entry)) return 0;
        w->size = strtoll(end + 1, &end, 10);
        if (*end != '\t') return 0;
        w->target = end + 1;
        char name[1024];
        if (mod_zip_name(w->target, name, sizeof name) != 1 || strcmp(name, w->target)) return 0;
        want_n++;
    }
    return want_n > 0;
}

int mod_archive_read(char *request) {
    const char *path;
    if (!parse(request, &path)) return 0;
    out_at = plat_now_ms();
    uint8_t head[64];
    PlatFile *f = plat_file_open(path);
    PlatFileId id;
    int64_t n = f && plat_file_id(f, &id) ? plat_file_pread(f, head, sizeof head, 0) : -1;
    int ok = 0;
    if (n < 0) fail(MOD_AR_OPEN, "");
    else if (n >= 4 && (!memcmp(head, "PK\x03\x04", 4) || !memcmp(head, "PK\x05\x06", 4))) ok = read_zip(f, id.size);
    else if (n >= 4 && !memcmp(head, "PK\x07\x08", 4)) fail(MOD_AR_VOLUME, "");   // the first piece of a split zip
    else if (n >= 7 && !memcmp(head, "Rar!\x1a\x07", 6) && (!head[6] || (head[6] == 1 && n >= 8 && !head[7]))) {
        rar_header(head, (size_t)n);
        ok = !why && read_library(f, id.size, 0);
    } else if (n >= 6 && !memcmp(head, "7z\xbc\xaf\x27\x1c", 6)) {
        seven_header(head, (size_t)n, id.size, path);
        one_run = 1;
        ok = !why && read_library(f, id.size, 1);
    } else fail(MOD_AR_KIND, "");
    if (ok && !why && want_at != want_n) ok = fail(MOD_AR_CHANGED, "");
    char line[300];
    if (ok && !why) snprintf(line, sizeof line, "D\t%u\t%llu\n", folder ? files : entries, (unsigned long long)written);
    else snprintf(line, sizeof line, "X\t%s\t%s\n", mod_archive_reason(why), detail);
    say(line);
    mod_archive_last_words();
    flush();
    return 1;
}
