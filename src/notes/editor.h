#pragma once
#include "../keyboard.h"
#include <vector>
#include <cmath>

namespace MonoMesh {
namespace Notes {
constexpr size_t MaxBody = 128 * 1024, MaxTitle = 240;
inline bool trail(char c) {
    return (c & 0xc0) == 0x80;
}
inline size_t next(const std::string& s, size_t pos) {
    if (pos < s.size())
        while (++pos < s.size() && trail(s[pos])) {
        }
    return pos;
}
inline size_t prev(const std::string& s, size_t pos) {
    if (pos)
        while (--pos && trail(s[pos])) {
        }
    return pos;
}
inline size_t column(const std::string& s, size_t from, size_t to) {
    size_t count = 0;
    for (; from < to; from = next(s, from))
        count++;
    return count;
}
inline size_t at(const std::string& s, size_t start, size_t end, size_t col) {
    while (start < end && col--)
        start = next(s, start);
    return start;
}
inline bool wordChar(const std::string& text, size_t p) {
    unsigned char c = text[p];
    return c >= 128 || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}
inline size_t word(const std::string& text, size_t p, bool forward) {
    if (forward) {
        while (p < text.size() && wordChar(text, p))
            p = next(text, p);
        while (p < text.size() && !wordChar(text, p))
            p = next(text, p);
    } else {
        while (p && !wordChar(text, prev(text, p)))
            p = prev(text, p);
        while (p && wordChar(text, prev(text, p)))
            p = prev(text, p);
    }
    return p;
}
struct Field {
    std::string text;
    size_t pos = 0, anchor = 0;
    size_t left() const { return std::min(pos, anchor); }
    size_t right() const { return std::max(pos, anchor); }
    void move(size_t p, bool shift = false) {
        pos = p;
        if (!shift)
            anchor = p;
    }
};
// The touched glyph and the nearest caret differ on the right half of a cell.
struct WordTap {
    const Field* field = nullptr;
    size_t glyph = 0;
    uint32_t when = 0;
    int x = 0, y = 0;

    void reset() { field = nullptr; }

    bool tap(Field& f, size_t hit, int px, int py, uint32_t now) {
        if (hit >= f.text.size() || !wordChar(f.text, hit)) {
            reset();
            return false;
        }
        if (field == &f && now - when <= 450 && std::abs(px - x) <= 24 && std::abs(py - y) <= 16) {
            size_t start = hit, end = hit;
            while (start && wordChar(f.text, prev(f.text, start)))
                start = prev(f.text, start);
            while (end < f.text.size() && wordChar(f.text, end))
                end = next(f.text, end);
            if (glyph >= start && glyph < end) {
                f.move(start);
                f.move(end, true);
                reset();
                return true;
            }
        }
        field = &f;
        glyph = hit;
        when = now;
        x = px;
        y = py;
        return false;
    }
};

struct Editor {
    Field title, body;
    bool heading = true, limit = false;
    // At a soft wrap one byte offset has two possible visual positions.
    bool trailing = false;
    size_t cols = 24, rows = 20;
    std::vector<uint32_t> lines{0};
    Field& field() { return heading ? title : body; }
    size_t row() const {
        size_t r = std::upper_bound(lines.begin(), lines.end(), body.pos) - lines.begin() - 1;
        return trailing && r && lines[r] == body.pos && body.text[body.pos - 1] != '\n' ? r - 1 : r;
    }
    size_t page() const { return row() / rows; }
    size_t pages() const { return (lines.size() + rows - 1) / rows; }
    size_t end(size_t r) const {
        if (r + 1 == lines.size())
            return body.text.size();
        size_t e = lines[r + 1];
        // A separator beyond the last cell stays in the document, like a newline.
        if (body.text[e - 1] == '\n' || (body.text[e - 1] == ' ' && column(body.text, lines[r], e) > cols))
            --e;
        return e;
    }
    size_t hit(size_t r, size_t c) const {
        if (r >= lines.size())
            return body.text.size();
        size_t e = end(r);
        if (r + 1 < lines.size() && e == lines[r + 1])
            e = prev(body.text, e);
        return at(body.text, lines[r], e, c);
    }
    // A soft break belongs to the next line. Reuse all rows before the edited row.
    void wrap(size_t start = 0) {
        lines.resize(start + 1);
        auto& s = body.text;
        size_t col = 0;
        for (size_t p = lines.back(); p < s.size();) {
            if (s[p] == '\n') {
                lines.push_back(++p);
                col = 0;
                continue;
            }
            if (col == cols) {
                if (s[p] == ' ')
                    ++p;
                lines.push_back(p);
                col = 0;
                continue;
            }
            p = next(s, p);
            col++;
        }
    }
    void layout(size_t width, size_t height) {
        rows = std::max(size_t(1), height);
        cols = std::max(size_t(1), width);
        trailing = false;
        wrap();
    }
    bool replace(const std::string& value) {
        auto& f = field();
        size_t l = f.left(), r = f.right();
        if (l == r && value.empty())
            return false;
        limit = f.text.size() - (r - l) + value.size() > (heading ? MaxTitle : MaxBody);
        if (limit)
            return false;
        trailing = false;
        f.move(l);
        size_t line = row();
        f.text.replace(l, r - l, value);
        f.move(l + value.size());
        if (!heading)
            wrap(line ? line - 1 : 0);
        return true;
    }
    bool clipboardKey(Keyboard::Key k, std::string& clipboard) {
        auto& f = field();
        if (k.code == 25) {
            if (clipboard.empty())
                return false;
            if (!heading)
                return replace(clipboard);
            auto text = clipboard;
            std::replace(text.begin(), text.end(), '\n', ' ');
            return replace(text);
        }
        if (f.left() == f.right())
            return false;
        clipboard = f.text.substr(f.left(), f.right() - f.left());
        return k.code == 27 && replace("");
    }
    bool key(Keyboard::Key k) {
        auto& f = field();
        bool shift = k.shift();
        size_t line = row();
        if (k.code == 74 || k.code == 77 || k.code == 79 || k.code == 80 || k.code == 81 || k.code == 82 ||
            k.code == 75 || k.code == 78)
            trailing = false;
        auto vertical = [&](int delta) {
            size_t c = column(body.text, lines[line], body.pos);
            int dest = std::max(0, std::min(int(lines.size()) - 1, int(line) + delta));
            heading = false;
            body.move(hit(dest, c), shift);
        };
        switch (k.code) {
        case 43:
            heading = !heading;
            return false;
        case 40:
        case 88:
            if (heading) {
                heading = false;
                return false;
            }
            break;
        case 4:
            if (k.ctrl() && !(k.mods & 64)) {
                f.anchor = 0;
                f.pos = f.text.size();
                return false;
            }
            break;
        case 79:
            if (k.ctrl()) {
                f.move(word(f.text, f.pos, true), shift);
                return false;
            }
            f.move(!shift && f.pos != f.anchor ? f.right() : next(f.text, f.pos), shift);
            return false;
        case 80:
            if (k.ctrl()) {
                f.move(word(f.text, f.pos, false), shift);
                return false;
            }
            f.move(!shift && f.pos != f.anchor ? f.left() : prev(f.text, f.pos), shift);
            return false;
        case 82:
            vertical(-1);
            return false;
        case 81:
            vertical(1);
            return false;
        case 75:
            vertical(-int(rows));
            return false;
        case 78:
            vertical(rows);
            return false;
        case 74:
            f.move(heading || k.ctrl() ? 0 : lines[line], shift);
            return false;
        case 77:
            f.move(heading || k.ctrl() ? f.text.size() : end(line), shift);
            trailing = !heading && !k.ctrl() && line + 1 < lines.size() && f.pos == lines[line + 1];
            return false;
        case 42:
        case 76:
            if (f.pos == f.anchor)
                f.anchor = k.code == 42 ? prev(f.text, f.pos) : next(f.text, f.pos);
            return replace("");
        }
        auto s = k.italian();
        return !s.empty() && replace(s);
    }
};
inline bool autosaveDue(uint32_t now, uint32_t last, uint32_t first) {
    return now - last >= 1100 || now - first >= 6000;
}
inline void rotateTouch(int rotation, int& x, int& y) {
    if (rotation & 1)
        std::swap(x, y);
    if (rotation & 2)
        x = (rotation & 1 ? 800 : 480) - 1 - x;
    if (rotation == 1 || rotation == 2)
        y = (rotation & 1 ? 480 : 800) - 1 - y;
}
struct Orientation {
    int candidate = -1, samples = 0;
    int sample(float x, float y, float z, int current) {
        float g = x * x + y * y + z * z;
        int r = -1;
        if (g >= 0.64f && g <= 1.44f) {
            if (fabs(x) > .3f && fabs(x) > 1.45f * fabs(y))
                r = x < 0 ? 0 : 2;
            if (fabs(y) > .3f && fabs(y) > 1.45f * fabs(x))
                r = y < 0 ? 1 : 3;
        }
        if (candidate != r || r < 0) {
            candidate = r;
            samples = 0;
        }
        if (r >= 0 && samples < 3)
            samples++;
        return samples >= 3 ? r : current;
    }
};
} // namespace Notes
} // namespace MonoMesh
