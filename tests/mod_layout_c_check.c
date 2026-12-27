// runtime/mod_layout.c for mod_layout_c_test.py, over stdin and stdout. An archive: "top <folder>" or "any", then its
// entries as "f <name>" or "d <name>", then an empty line. Whether the game has a file is asked back: "? <0|1> <path>",
// answered with 1 or 0. The plan: one line per value, then an empty line.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "../runtime/mod_layout.h"

static char line[4096];
static int next(void) {
    if (!fgets(line, sizeof line, stdin)) return 0;
    line[strcspn(line, "\n")] = 0;
    return 1;
}
static int has(const char *path, int archive_only, void *ctx) {
    (void)ctx;
    printf("? %d %s\n", archive_only, path);
    fflush(stdout);
    if (!next()) exit(1);
    return line[0] == '1';
}

int main(void) {
#ifdef _WIN32
    _setmode(0, _O_BINARY);
    _setmode(1, _O_BINARY);
#endif
    const ModLayoutGame game = {has, NULL};
    while (next()) {
        char top[1024], *names = NULL;
        int any = strcmp(line, "any") == 0, n = 0;
        snprintf(top, sizeof top, "%s", any ? "" : line + 4);
        size_t bytes = 0;
        ModArchiveEntry *entry = malloc(sizeof *entry);
        while (next() && line[0]) {
            size_t k = strlen(line + 2) + 1;
            names = realloc(names, bytes + k);
            memcpy(names + bytes, line + 2, k);
            entry = realloc(entry, (size_t)(n + 1) * sizeof *entry);
            entry[n++] = (ModArchiveEntry){(const char *)bytes, 1, line[0] == 'd'};
            bytes += k;
        }
        for (int i = 0; i < n; i++) entry[i].name = names + (size_t)entry[i].name;
        ModArchiveList list = {entry, n, 1, 1, names};
        ModLayout p;
        int ok = mod_layout_plan(&list, &game, any ? NULL : top, &p);
        printf("error %d %s\n", p.error, p.detail);
        for (int i = 0; i < p.nchoices; i++) printf("choice %s\n", p.choices[i]);
        if (ok) {
            printf("how %d\nmatched %d\nlook %d\ntop %s\n", p.how, p.matched, mod_layout_needs_look(&p), p.top);
            for (int i = 0; i < n; i++) printf("what %d %d\n", i, p.what[i]);
            for (int i = 0; i < p.npicks; i++) printf("pick %d %s\n", p.picks[i].entry, p.picks[i].target);
        }
        printf("\n");
        fflush(stdout);
        mod_layout_free(&p);
        free(entry);
        free(names);
    }
    return 0;
}
