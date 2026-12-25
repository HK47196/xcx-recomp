// Unpacks a mod zip (runtime/mod_library.c), by the rules of installer/mod_layout.py (from_romfs, take_root): the
// files below the last "romfs" folder of each path, without a leading "mod/" (the XCXDE mod loader's layout), go to
// <folder>/romfs/<path>; the MOD_ROOT entries of the mod's folder, the one folder that holds the romfs folder (in any
// case; a zip with several holds none), go to <folder>/<entry>. A name Setup would not write (installer/archive.py,
// safe_name: "..", absolute, a drive letter, a device name, a part ending in a dot or space, not UTF-8), a symbolic
// link, a path of more than 128 parts or a folder above romfs named with another game's title id refuses the whole
// zip, as do two files whose paths differ only in (ASCII) case.
#pragma once
#include <stddef.h>
#include <stdint.h>

#define MOD_ZIP_LIMIT ((uint64_t)16 << 30)   // bytes a mod may unpack to

// What the game reads from a mod's own folder, mods/<id>/, beside romfs/: a file, or a folder (ending in '/') with
// everything below it. Matched in any case, installed in this spelling. installer/mod_layout.py MOD_ROOT is the same
// list (tests/mods_manager_test.py compares them). mod_zip_unpack_romfs takes these from beside a zip's romfs folder,
// and runtime/mod_library.c (lift_root_files) from beside a hand-unpacked mod's.
static const char *const MOD_ROOT[] = {"mod.json",    // its names for data tables (mod_state.c, mod_manifest_read)
                                       "cheats/",     // its Atmosphere cheat files (cheats.c, load_mod)
                                       "minimap/",    // its minimap tiles (minimap_tiles.c)
                                       "mapscreen/",  // its map screen tiles (minimap_tiles.c)
                                       "collectopedia/",   // collectible pictures, region banners (collect_sheets.c)
                                       "variants/"};   // file sets its settings page picks (romfs_mods.c, mod_state.c)

// zip: the whole archive in memory. folder: an existing, empty directory. NULL on success, else an English reason
// (the folder may then hold part of the files; the caller deletes it).
const char *mod_zip_unpack_romfs(const uint8_t *zip, size_t size, const char *folder);

// Every file of a zip into folder (created as needed), by the same name rules; strip_top: every entry must be in one
// top folder, which is left out (make_release.py's zips hold XCX-Setup/...). tick (may be NULL) is called before each
// entry with the entries done and the total, and once at the end; returning 0 stops the unpack with MOD_ZIP_STOPPED.
// NULL on success, MOD_ZIP_WRITE_FAILED when a file could not be written, else an English reason (the folder may then
// hold part of the files; the caller deletes it). Nothing is written unless every entry passes the checks first.
#define MOD_ZIP_STOPPED "the unpack was stopped"
#define MOD_ZIP_WRITE_FAILED "a file could not be written (is the disk full?)"
const char *mod_zip_unpack_all(const uint8_t *zip, size_t size, const char *folder, int strip_top,
                               int (*tick)(uint32_t done, uint32_t total, void *ctx), void *ctx);

// Raw deflate (RFC 1951) of src into dst, which holds exactly the expected size; 1 when the stream filled dst exactly.
int mod_inflate(const uint8_t *src, size_t n, uint8_t *dst, size_t want);
// Raw deflate of src into dst, which holds cap bytes: one block with the fixed Huffman codes. The compressed size, or
// 0 when it would not fit in cap (the caller stores the data instead). For the bug report (runtime/bug_report.c).
size_t mod_deflate(const uint8_t *src, size_t n, uint8_t *dst, size_t cap);
uint32_t mod_crc32(const uint8_t *p, size_t n);
