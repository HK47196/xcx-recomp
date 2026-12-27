// A mod's stored settings (runtime/mod_settings.c, mod_settings_load and _save) on their own, for
// tests/mod_settings_keep_test.py. Script mods and data mods both go through these two; the page here is made by hand.
//
//   mod_settings_check <settings folder> <command> ...     one mod, "demo": on (bool, 1), level (0-10, 5),
//                                                          mode (calm, bright; calm), size (1-9, 4)
//       load                  a new start: "load on=1 level=5 mode=0 size=4 dirty=0 note=<save_note>", after "line <what the
//                             log hears>" when there is something
//       other                 from now on the notes are in another language: each is "[<kind>]", with its number or name
//       set:<field>:<value>   sets and saves: "set <ok> dirty=<n> note=<save_note>"
//       hold / drop           another program has demo.ini open and shares nothing (Windows)
#include "../runtime/mod_settings.c"
#include <stdarg.h>

void rt_log(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    printf("log ");
    vprintf(fmt, a);
    printf("\n");
    va_end(a);
}
void rt_mods_shutdown(void) {}   // plat_exit (platform/win32.c) calls it

static const char *other_language(int note) {
    static char text[32];
    snprintf(text, sizeof text, note == MOD_NOTE_UNFIT ? "[%d] %%d" : note == MOD_NOTE_SAVED_COPY ? "[%d] %%s" : "[%d]", note);
    return text;
}

static ModView v;

static ModField *add(const char *id, int type, int lo, int hi, int def) {
    ModField *f = &v.fields[v.field_count++];
    snprintf(f->id, sizeof f->id, "%s", id);
    f->type = type, f->minimum = lo, f->maximum = hi, f->value = f->default_value = def;
    return f;
}
static void page(void) {
    memset(&v, 0, sizeof v);
    snprintf(v.id, sizeof v.id, "demo");
    add("on", MOD_BOOL, 0, 1, 1);
    add("level", MOD_INTEGER, 0, 10, 5);
    ModField *m = add("mode", MOD_ENUM, 0, 1, 0);
    snprintf(m->options[m->option_count++].id, sizeof m->options[0].id, "calm");
    snprintf(m->options[m->option_count++].id, sizeof m->options[0].id, "bright");
    add("size", MOD_INTEGER, 1, 9, 4);
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    setvbuf(stdout, NULL, _IONBF, 0);
    mod_ui_reset(argv[1]);
#ifdef _WIN32
    HANDLE held = INVALID_HANDLE_VALUE;
#endif
    page();
    for (int i = 2; i < argc; i++) {
        char cmd[200], *field = NULL, *value = NULL;
        snprintf(cmd, sizeof cmd, "%s", argv[i]);
        if ((field = strchr(cmd, ':'))) *field++ = 0;
        if (field && (value = strchr(field, ':'))) *value++ = 0;
        if (!strcmp(cmd, "load")) {
            page();
            mod_settings_load(&v);
            char line[257];
            mod_settings_load_line(&v, line, sizeof line);
            if (line[0]) printf("line %s\n", line);
            printf("load");
            for (int f = 0; f < v.field_count; f++) printf(" %s=%d", v.fields[f].id, v.fields[f].value);
            printf(" dirty=%d note=%s\n", v.persistence_dirty, v.save_note);
        } else if (!strcmp(cmd, "set") && value) {
            for (int f = 0; f < v.field_count; f++)
                if (!strcmp(v.fields[f].id, field)) v.fields[f].value = atoi(value);
            const int ok = mod_settings_save(&v);
            printf("set %d dirty=%d note=%s\n", ok, v.persistence_dirty, v.save_note);
        } else if (!strcmp(cmd, "other")) {
            mod_settings_texts(other_language);
#ifdef _WIN32
        } else if (!strcmp(cmd, "hold")) {
            char path[4096];
            setting_path("demo", 0, path, sizeof path);
            held = CreateFileA(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
            printf("hold %d\n", held != INVALID_HANDLE_VALUE);
        } else if (!strcmp(cmd, "drop")) {
            CloseHandle(held);
            printf("drop\n");
#endif
        } else return printf("bad command %s\n", argv[i]), 1;
    }
    return 0;
}
