// Release notes in the menu: a Markdown subset drawn with ImGui's draw list (ui/notes_md.h says what is understood).
#include "notes_md.h"

#include <ctype.h>
#include <math.h>
#include <string.h>
#include <string>
#include <vector>

namespace {

enum Kind { PARA, HEAD, BULLET, NUMBER, GAP };

struct Block {
    Kind kind;
    int level;          // HEAD: 1..6; BULLET / NUMBER: 0 or 1 (a sub-item)
    std::string mark;   // NUMBER: "1."
    std::string text;   // the inline Markdown, lines of one block joined by a space
};

struct Run {
    std::string text;
    bool bold;
};

// The body without HTML: <!-- comments --> (the critical marker lives in one) and tags such as <br> or <img ...>.
// A '<' not followed by a letter, '/' or '!' stays (a "<3" or "a < b" in a note).
std::string strip_html(const char *s) {
    std::string out;
    // The next '>' and line end at or after s: looked for again only once s has passed them, and never again once the
    // text has none left, so a long text full of '<' is scanned once, not once per '<'.
    const char *gt = nullptr, *eol = nullptr;
    bool no_gt = false, no_eol = false;
    while (*s) {
        if (!strncmp(s, "<!--", 4)) {
            const char *e = strstr(s + 4, "-->");
            s = e ? e + 3 : s + strlen(s);
            continue;
        }
        if (*s == '<' && (isalpha((unsigned char)s[1]) || s[1] == '/' || s[1] == '!')) {
            if (!no_gt && (!gt || gt < s)) gt = strchr(s, '>'), no_gt = !gt;
            if (!no_eol && (!eol || eol < s)) eol = strchr(s, '\n'), no_eol = !eol;
            const char *e = gt, *nl = eol;
            if (e && (!nl || e < nl)) {
                if (!strncmp(s, "<br", 3)) out += '\n';
                s = e + 1;
                continue;
            }
        }
        out += *s++;
    }
    return out;
}

bool is_rule(const std::string &l) {
    int n = 0;
    char c = 0;
    for (char ch : l) {
        if (ch == ' ') continue;
        if (ch != '-' && ch != '*' && ch != '_') return false;
        if (c && ch != c) return false;
        c = ch, n++;
    }
    return n >= 3;
}

std::vector<Block> parse_blocks(const char *md) {
    std::string body = strip_html(md);
    std::vector<Block> out;
    bool open = false;   // the last block takes a following plain line (a paragraph's or an item's next line)
    size_t pos = 0;
    while (pos <= body.size()) {
        size_t nl = body.find('\n', pos);
        if (nl == std::string::npos) nl = body.size();
        std::string line = body.substr(pos, nl - pos);
        pos = nl + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        size_t ind = 0;
        while (ind < line.size() && (line[ind] == ' ' || line[ind] == '\t')) ind += 1;
        std::string t = line.substr(ind);
        int indent = 0;
        for (size_t i = 0; i < ind; i++) indent += line[i] == '\t' ? 4 : 1;
        if (t.empty()) {
            if (!out.empty() && out.back().kind != GAP) out.push_back({GAP, 0, "", ""});
            open = false;
            if (nl == body.size()) break;
            continue;
        }
        size_t h = 0;
        while (h < t.size() && t[h] == '#') h++;
        if (h >= 1 && h <= 6 && (h == t.size() || t[h] == ' ')) {
            std::string text = h < t.size() ? t.substr(h + 1) : "";
            while (!text.empty() && (text.back() == '#' || text.back() == ' ')) text.pop_back();   // "## New ##"
            out.push_back({HEAD, (int)h, "", text});
            open = false;
        } else if (is_rule(t)) {
            if (!out.empty() && out.back().kind != GAP) out.push_back({GAP, 0, "", ""});
            open = false;
        } else if (t.size() >= 2 && (t[0] == '-' || t[0] == '*' || t[0] == '+') && t[1] == ' ') {
            out.push_back({BULLET, indent >= 2 ? 1 : 0, "", t.substr(2)});
            open = true;
        } else if (isdigit((unsigned char)t[0])) {
            size_t d = 0;
            while (d < t.size() && isdigit((unsigned char)t[d])) d++;
            if (d < t.size() - 1 && (t[d] == '.' || t[d] == ')') && t[d + 1] == ' ') {
                out.push_back({NUMBER, indent >= 2 ? 1 : 0, t.substr(0, d) + ".", t.substr(d + 2)});
                open = true;
            } else if (open) {
                out.back().text += " " + t;
            } else {
                out.push_back({PARA, 0, "", t});
                open = true;
            }
        } else if (open) {
            out.back().text += " " + t;   // the paragraph's or the item's next line
        } else {
            out.push_back({PARA, 0, "", t});
            open = true;
        }
        if (nl == body.size()) break;
    }
    while (!out.empty() && out.back().kind == GAP) out.pop_back();
    return out;
}

// Inline Markdown to runs: bold on and off, code and links as their text, backslash escapes.
std::vector<Run> parse_inline(const std::string &s, bool bold0) {
    std::vector<Run> runs;
    std::string cur;
    bool bold = bold0;
    auto flush = [&]() {
        if (!cur.empty()) runs.push_back({cur, bold});
        cur.clear();
    };
    // The next '`', ']' and ')' found so far (npos: none left in the text), looked for again only once the scan has
    // passed them, so a long note full of '[' or '`' is searched once, not once per mark.
    const size_t none = std::string::npos;
    size_t tick_at = 0, close_at = 0, paren_at = 0;
    bool tick_known = false, close_known = false, paren_known = false;
    auto next = [&](char ch, size_t from, size_t &at, bool &known) {
        if (!known || at < from) at = s.find(ch, from), known = true;
        return at;
    };
    for (size_t i = 0; i < s.size();) {
        char c = s[i];
        if (c == '\\' && i + 1 < s.size() && ispunct((unsigned char)s[i + 1])) {
            cur += s[i + 1], i += 2;
        } else if ((c == '*' || c == '_') && i + 1 < s.size() && s[i + 1] == c) {
            flush();
            if (!bold0) bold = !bold;
            i += 2;
        } else if (c == '`') {
            size_t e = next('`', i + 1, tick_at, tick_known);
            if (e == none) cur += c, i++;
            else cur += s.substr(i + 1, e - i - 1), i = e + 1;
        } else if (c == '[' || (c == '!' && i + 1 < s.size() && s[i + 1] == '[')) {
            size_t a = c == '!' ? i + 1 : i;
            size_t close = next(']', a, close_at, close_known);
            if (close != none && close + 1 < s.size() && s[close + 1] == '(') {
                size_t end = next(')', close, paren_at, paren_known);
                if (end != none) {
                    std::vector<Run> inner = parse_inline(s.substr(a + 1, close - a - 1), bold);
                    flush();
                    for (auto &r : inner) runs.push_back(r);
                    i = end + 1;
                    continue;
                }
            }
            cur += c, i++;
        } else {
            cur += c, i++;
        }
    }
    flush();
    return runs;
}

enum ItemKind { TEXT, DOT, RING };

struct Item {
    ItemKind kind;
    float x, y, size;     // TEXT: the top left; DOT / RING: the center and the radius
    ImU32 col;
    bool bold;
    std::string text;
};

struct Writer {
    std::vector<Item> *items;
    const NotesMdLook &look;
    ImFont *font;
    float size, left, right, x, y, line_h, bold_dx;

    float width(const char *b, const char *e) const { return font->CalcTextSizeA(size, FLT_MAX, 0, b, e).x; }

    void put(const char *b, const char *e, ImU32 col, bool bold) {
        items->push_back({TEXT, roundf(x), roundf(y), size, col, bold, std::string(b, e)});
        x += width(b, e) + (bold ? bold_dx : 0);
    }
    void newline() {
        x = left;
        y += line_h;
    }
    // One run, wrapped at spaces; a word wider than the whole line is cut between characters.
    void run(const std::string &s, ImU32 col, bool bold) {
        const char *p = s.c_str(), *end = p + s.size();
        while (p < end) {
            if (*p == ' ') {
                const char *q = p;
                while (q < end && *q == ' ') q++;
                if (x > left) {
                    float w = width(p, p + 1);
                    if (x + w > right) newline();
                    else x += w;
                }
                p = q;
                continue;
            }
            const char *q = p;
            while (q < end && *q != ' ') q++;
            float w = width(p, q) + (bold ? bold_dx : 0);
            if (x + w > right && x > left) newline();
            if (w > right - left) {   // no room on a whole line: as much as fits, character by character
                const char *c = p;
                while (c < q) {
                    const char *n = c + 1;
                    while (n < q && (*n & 0xC0) == 0x80) n++;
                    if (x + width(c, n) > right && x > left) newline();
                    put(c, n, col, bold);
                    c = n;
                }
            } else {
                put(p, q, col, bold);
            }
            p = q;
        }
    }
};

std::string upper(const std::string &s) {
    std::string out = s;
    for (char &c : out)
        if ((unsigned char)c < 0x80) c = (char)toupper((unsigned char)c);
    return out;
}

}   // namespace

struct NotesMd::Impl {
    ImFont *font;
    float bold_dx;
    std::vector<Item> items;
};

void notes_md_plain(const char *line, char *out, size_t cap) {
    if (!cap) return;
    std::string s;
    for (const Run &r : parse_inline(line ? line : "", false)) s += r.text;
    size_t n = s.size() < cap ? s.size() : cap - 1;
    while (n < s.size() && n && ((unsigned char)s[n] & 0xC0) == 0x80) n--;   // never half a character
    memcpy(out, s.data(), n);
    out[n] = 0;
}

NotesMd::NotesMd() : impl(new Impl{nullptr, 1, {}}), height(0) {}
NotesMd::~NotesMd() { delete impl; }

void notes_md_layout(NotesMd &out, const char *md, float width, const NotesMdLook &look) {
    out.impl->items.clear();
    out.height = 0;
    if (!md || !*md) return;
    ImFont *font = look.font ? look.font : ImGui::GetFont();
    const float s = look.scale, size = look.size;
    out.impl->font = font;
    out.impl->bold_dx = fmaxf(roundf(0.6f * s), 1.0f);
    std::vector<Item> &items = out.impl->items;
    Writer w{&items, look, font, size, 0, width, 0, 0, roundf(size * 1.32f), out.impl->bold_dx};
    std::vector<Block> blocks = parse_blocks(md);
    const float bullet_in = roundf(size * 1.15f), sub_in = roundf(size * 1.1f);
    bool first = true;
    for (const Block &b : blocks) {
        if (b.kind == GAP) {
            w.y += roundf(size * 0.45f);
            continue;
        }
        if (b.kind == HEAD && !first) w.y += roundf(size * 0.35f);   // a little air above a section
        float left = 0;
        if (b.kind == BULLET || b.kind == NUMBER) {
            left = b.level * sub_in;
            float cy = w.y + w.line_h * 0.5f - size * 0.06f;
            if (b.kind == BULLET) {
                float r = fmaxf(roundf(size * 0.13f), 2.0f);
                items.push_back({b.level ? RING : DOT, left + bullet_in * 0.45f, cy, r, look.text, false, ""});
            } else {
                items.push_back({TEXT, roundf(left), roundf(w.y), size, look.text, false, b.mark});
            }
            left += b.kind == NUMBER ? fmaxf(bullet_in, w.width(b.mark.c_str(), NULL) + size * 0.4f) : bullet_in;
        }
        w.left = w.x = left;
        bool section = b.kind == HEAD && b.level <= 2, strong = b.kind == HEAD && b.level > 2;
        std::string text = section && look.caps ? upper(b.text) : b.text;
        for (const Run &r : parse_inline(text, strong))
            w.run(r.text, section ? look.section : r.bold ? look.strong : look.text, r.bold || section);
        w.newline();
        if (b.kind == HEAD) w.y += roundf(size * 0.1f);
        first = false;
    }
    out.height = w.y;
}

void notes_md_paint(ImDrawList *dl, const NotesMd &md, ImVec2 at, float clip_y0, float clip_y1) {
    const NotesMd::Impl &m = *md.impl;
    for (const Item &it : m.items) {
        float y = at.y + it.y;
        if (y > clip_y1 || y + it.size * 1.4f < clip_y0) continue;   // out of view
        ImVec2 p(at.x + it.x, y);
        if (it.kind == DOT) dl->AddCircleFilled(p, it.size, it.col, 12);
        else if (it.kind == RING) dl->AddCircle(p, it.size, it.col, 12, fmaxf(it.size * 0.35f, 1.0f));
        else {
            const char *b = it.text.c_str(), *e = b + it.text.size();
            dl->AddText(m.font, it.size, p, it.col, b, e);
            if (it.bold) dl->AddText(m.font, it.size, ImVec2(p.x + m.bold_dx, p.y), it.col, b, e);
        }
    }
}
