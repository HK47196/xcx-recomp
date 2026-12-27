// The JSON of a mod's folder (folder_json.h).
#include "folder_json.h"
#include <stdlib.h>
#include <string.h>

FolderJson folder_json(const char *text, size_t size) {
    FolderJson j = {text, text + size, 0, 0, 0};
    if (size >= 3 && !memcmp(text, "\xef\xbb\xbf", 3)) j.p += 3;   // an editor's byte order mark
    return j;
}

static int bad(FolderJson *j) { return j->bad = 1, 0; }

static char peek(FolderJson *j) {   // the next character that is no space, 0 at the end
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\r' || *j->p == '\n')) j->p++;
    return j->p < j->end ? *j->p : 0;
}

char folder_json_peek(FolderJson *j) { return peek(j); }

int folder_json_open(FolderJson *j, char kind) {
    if (j->bad || peek(j) != kind || ++j->depth > FOLDER_JSON_DEPTH) return bad(j);
    j->p++, j->first = 1;
    return 1;
}

static int next(FolderJson *j, char close) {
    if (j->bad) return 0;
    const char c = peek(j);
    if (c == close) {
        j->p++, j->depth--, j->first = 0;
        return 0;
    }
    if (!j->first) {
        if (c != ',') return bad(j);
        j->p++;
        if (peek(j) == close) return bad(j);   // a comma with nothing after it
    }
    j->first = 0;
    return 1;
}

static int hex4(FolderJson *j, unsigned *v) {
    if (j->end - j->p < 4) return bad(j);
    *v = 0;
    for (int i = 0; i < 4; i++) {
        const char c = *j->p++;
        const int h = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (h < 0) return bad(j);
        *v = *v << 4 | (unsigned)h;
    }
    return 1;
}

// A \u escape after its 'u', as UTF-8; half of a pair alone comes out as bytes that are no UTF-8, which a text's check refuses.
static int escape_u(FolderJson *j, char out[4]) {
    unsigned c, lo;
    if (!hex4(j, &c)) return 0;
    if (c >= 0xd800 && c < 0xdc00 && j->end - j->p >= 6 && j->p[0] == '\\' && j->p[1] == 'u') {
        const char *was = j->p;
        j->p += 2;
        if (!hex4(j, &lo)) return 0;
        if (lo >= 0xdc00 && lo < 0xe000) c = 0x10000 + ((c - 0xd800) << 10) + (lo - 0xdc00);
        else j->p = was;
    }
    if (!c) c = 1;
    if (c < 0x80) return out[0] = (char)c, 1;
    if (c < 0x800) return out[0] = (char)(0xc0 | c >> 6), out[1] = (char)(0x80 | (c & 63)), 2;
    if (c < 0x10000)
        return out[0] = (char)(0xe0 | c >> 12), out[1] = (char)(0x80 | (c >> 6 & 63)), out[2] = (char)(0x80 | (c & 63)), 3;
    return out[0] = (char)(0xf0 | c >> 18), out[1] = (char)(0x80 | (c >> 12 & 63)), out[2] = (char)(0x80 | (c >> 6 & 63)),
           out[3] = (char)(0x80 | (c & 63)), 4;
}

// The string at p, which is at its quote. 1 when it fits cap; "" and 0 when it doesn't.
static int string(FolderJson *j, char *out, size_t cap) {
    size_t n = 0;
    int fits = 1;
    for (j->p++; j->p < j->end && *j->p != '"';) {
        char c[4];
        int k = 1;
        if ((unsigned char)*j->p < 0x20) return bad(j);
        if (*j->p != '\\') c[0] = *j->p++;
        else {
            static const char from[] = "\"\\/bfnrt", to[] = "\"\\/\b\f\n\r\t";
            if (++j->p == j->end) return bad(j);
            const char e = *j->p++, *at = memchr(from, e, sizeof from - 1);
            if (at) c[0] = to[at - from];
            else if (e != 'u' || !(k = escape_u(j, c))) return bad(j);
        }
        if (n + (size_t)k >= cap) fits = 0;
        if (fits) memcpy(out + n, c, (size_t)k), n += (size_t)k;
    }
    if (j->p == j->end) return bad(j);
    j->p++;
    if (cap) out[fits ? n : 0] = 0;
    return fits;
}

int folder_json_member(FolderJson *j, char *key, size_t cap) {
    if (!next(j, '}')) return 0;
    if (peek(j) != '"') return bad(j);
    string(j, key, cap);
    if (j->bad || peek(j) != ':') return bad(j);
    j->p++;
    return 1;
}

int folder_json_item(FolderJson *j) { return next(j, ']'); }

int folder_json_string(FolderJson *j, char *out, size_t cap) {
    if (cap) out[0] = 0;
    if (!j->bad && peek(j) == '"') return string(j, out, cap);
    folder_json_skip(j);
    return 0;
}

// Reads a number; 1 when it is a whole one that fits.
static int number(FolderJson *j, long *out) {
    char t[64];
    size_t n = 0;
    while (j->p < j->end && n + 1 < sizeof t && (*j->p == '-' || *j->p == '+' || *j->p == '.' || *j->p == 'e' || *j->p == 'E' ||
                                                 (*j->p >= '0' && *j->p <= '9')))
        t[n++] = *j->p++;
    t[n] = 0;
    char *stop;
    (void)strtod(t, &stop);
    if (*stop || stop == t) return bad(j);
    const long long v = strtoll(t, &stop, 10);
    if (*stop || v < -0x7fffffffll || v > 0x7fffffffll) return 0;
    return *out = (long)v, 1;
}

int folder_json_opens(FolderJson *j, char kind) {
    if (!j->bad && peek(j) == kind) return folder_json_open(j, kind);
    folder_json_skip(j);
    return 0;
}

void folder_json_skip(FolderJson *j) {
    if (j->bad) return;
    const char c = peek(j);
    long n;
    if (c == '"') string(j, NULL, 0);
    else if (c == '{')
        for (folder_json_open(j, '{'); folder_json_member(j, NULL, 0);) folder_json_skip(j);
    else if (c == '[')
        for (folder_json_open(j, '['); folder_json_item(j);) folder_json_skip(j);
    else if (c == '-' || (c >= '0' && c <= '9')) number(j, &n);
    else if (j->end - j->p >= 4 && (!memcmp(j->p, "true", 4) || !memcmp(j->p, "null", 4))) j->p += 4;
    else if (j->end - j->p >= 5 && !memcmp(j->p, "false", 5)) j->p += 5;
    else bad(j);
}

int folder_json_end(FolderJson *j) { return !j->bad && !j->depth && !peek(j) && j->p == j->end; }
