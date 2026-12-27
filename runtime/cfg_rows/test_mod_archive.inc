// Test hooks: the archive reader's own process (runtime/mod_archive.h). Setting it turns the test hooks on.
// Rows: runtime/cfg_rows/README.md.
CFG_KEY("ARCHIVE_FAULTS")       // 1: the archive reader (xcx --mod-archive) obeys the requests crash, hang and eat (runtime/mod_archive.c)
