#pragma once
#include "notes/editor.h"

namespace MonoMesh {
namespace ChatText {
struct Page {
    size_t first, end; // Half-open display range, including any overlap.
    int height;
};

// Fill the newest page first. Keep page numbers chronological for navigation.
template<typename Height>
std::vector<Page> paginate(size_t count, int available, int gap, Height height) {
    std::vector<Page> pages;
    Page page{count, count, 0};
    for (size_t i = count; i > 0; --i) {
        const int h = height(i - 1);
        if (page.height && page.height + gap + h > available) {
            pages.push_back(page);
            page.end = page.first;
            page.height = 0;
        }
        page.first = i - 1;
        page.height += h + (page.height ? gap : 0);
    }
    // Fill the oldest screen with consecutive messages from the next one.
    // Other pages retain their boundaries when the user turns back and forth.
    while (page.end < count) {
        const int extra = gap + height(page.end);
        if (page.height + extra > available) break;
        page.height += extra;
        ++page.end;
    }
    pages.push_back(page);
    std::reverse(pages.begin(), pages.end());
    return pages;
}


// Input has already passed sanitizeDisplayText. One UTF-8 character occupies
// one cell in both the editor and the message bubble.
inline size_t cells(const std::string& text) {
    return Notes::column(text, 0, text.size());
}

// The caret takes one cell. Keep it near the middle when editing a long
// message, and fill the available space at either end of the field.
inline std::string preview(const std::string& text, size_t caret, size_t capacity) {
    if (!capacity) return {};
    caret = std::min(caret, text.size());
    const size_t before = Notes::column(text, 0, caret);
    const size_t after = Notes::column(text, caret, text.size());
    const size_t slots = capacity - 1;
    const size_t left = std::min(before, slots - std::min(after, slots / 2));
    const size_t first = Notes::at(text, 0, caret, before - left);
    const size_t last = Notes::at(text, caret, text.size(), slots - left);
    auto result = text.substr(first, last - first);
    result.insert(caret - first, 1, '_');
    return result;
}

inline std::vector<std::string> wrap(const std::string& text, size_t width, size_t limit) {
    std::vector<std::string> lines;
    if (!width || !limit) return lines;
    size_t pos = 0;
    while (pos < text.size()) {
        while (pos < text.size() && text[pos] == ' ') ++pos;
        if (pos == text.size()) break;
        size_t end = Notes::at(text, pos, text.size(), width);
        const size_t newline = text.find('\n', pos);
        if (newline <= end) {
            lines.emplace_back(text, pos, newline - pos);
            pos = newline + 1;
        } else {
            if (end < text.size() && text[end] != ' ') {
                size_t space = text.rfind(' ', end);
                if (space != std::string::npos && space > pos) end = space;
            }
            lines.emplace_back(text, pos, end - pos);
            pos = end;
        }
        if (lines.size() == limit && pos < text.size()) {
            auto& tail = lines.back();
            const auto dots = std::min<size_t>(3, width);
            tail.resize(Notes::at(tail, 0, tail.size(), width - dots));
            tail.append(dots, '.');
            break;
        }
    }
    if (lines.empty()) lines.emplace_back();
    return lines;
}
} // namespace ChatText
} // namespace MonoMesh
