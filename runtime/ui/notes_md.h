// Release notes in the menu: the subset of Markdown GitHub release bodies and our changelog use, drawn with ImGui's
// draw list. The update window (ui/update_ui.cpp) shows the release bodies with it.
//
// Understood: headings (# to ######: a level-1 or level-2 heading as a section name in label cyan, capitals in the
// Game look; deeper ones as a bold line), bullets ("- ", "* ", "+ ", indented once more for a sub-bullet), numbered
// items ("1. "), **bold** and __bold__, `code` (shown as its text), [links](url) (the text only: nothing in the notes
// opens a link), <!-- comments --> and other HTML tags (dropped), blank lines between paragraphs, "---" rules (a gap).
// Anything else shows as plain text. Text wraps at word ends; a run with no space (Chinese, a long URL) is cut between
// characters.
#pragma once

#include "imgui.h"

struct NotesMdLook {
    ImFont *font;          // the text font (ImGui's current font when NULL)
    float size;            // the text size in pixels
    float scale;           // the menu's scale (gaps and the bullet's indent)
    ImU32 text;            // body text
    ImU32 strong;          // **bold** and level-3+ headings: drawn twice, a pixel apart, in this color
    ImU32 section;         // level-1 and level-2 headings
    bool caps;             // section names in capitals (the Game look, after the game's group names)
};

// Laid-out notes: every piece of text, bullet and number placed at an offset from the top left. Lay out once per text,
// width and look (notes_md_layout), then paint it each frame (notes_md_paint): the parse, the wrap and the measuring
// happen only in the layout.
struct NotesMd {
    NotesMd();
    ~NotesMd();
    NotesMd(const NotesMd &) = delete;
    NotesMd &operator=(const NotesMd &) = delete;
    struct Impl;
    Impl *impl;
    float height;   // the height the notes take
};

void notes_md_layout(NotesMd &out, const char *md, float width, const NotesMdLook &look);
// One line's inline Markdown as the plain text the notes draw (bold marks dropped, code and links as their text,
// backslash escapes undone), for a line drawn on its own (What's new's highlight cards).
void notes_md_plain(const char *line, char *out, size_t cap);
// Paints the layout with its top left at `at`; only what falls between clip_y0 and clip_y1 (screen y) is drawn.
void notes_md_paint(ImDrawList *dl, const NotesMd &md, ImVec2 at, float clip_y0, float clip_y1);
