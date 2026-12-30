#pragma once

#include "settings_widgets.h"

namespace MonoMesh {
namespace FileRow {

constexpr int DELETE_W = 56;
inline int separatorX() { return viewWidth() - SWSettings::CONTENT_X - DELETE_W; }

inline void draw(M5GFX& gfx, int y, const std::string& name, bool showDelete, bool selected = false) {
    using namespace SWSettings;
    const uint16_t fg = selected ? TFT_WHITE : TFT_BLACK;
    const uint16_t bg = selected ? TFT_BLACK : TFT_WHITE;
    const int cy = y + ROW_H / 2;
    const int right = viewWidth() - CONTENT_X;
    card(gfx, CONTENT_X, y, right - CONTENT_X, ROW_H, bg);
    if (showDelete) {
        const int cx = separatorX() + DELETE_W / 2;
        gfx.drawFastVLine(separatorX(), y + GAP, ROW_H - 2 * GAP, fg);
        gfx.fillRect(cx - 10, cy - 8, 20, 3, fg);
        gfx.fillRect(cx - 3, cy - 12, 6, 4, fg);
        gfx.drawRect(cx - 7, cy - 5, 14, 16, fg);
        gfx.fillRect(cx - 3, cy - 3, 1, 11, fg);
        gfx.fillRect(cx + 2, cy - 3, 1, 11, fg);
    }
    const int width = (showDelete ? separatorX() : right) - CONTENT_X - 24;
    gfx.setTextColor(fg, bg);
    gfx.setTextDatum(textdatum_t::middle_left);
    if (gfx.textWidth(name.c_str()) <= width) {
        gfx.drawString(name.c_str(), CONTENT_X + 12, cy);
        return;
    }
    // Fit proportional fonts without splitting a UTF-8 character.
    std::string label;
    const int limit = width - gfx.textWidth("...");
    for (size_t i = 0; i < name.size();) {
        size_t start = i++;
        while (i < name.size() && (name[i] & 0xc0) == 0x80) ++i;
        label.append(name, start, i - start);
        if (gfx.textWidth(label.c_str()) > limit) {
            label.resize(start);
            break;
        }
    }
    label += "...";
    gfx.drawString(label.c_str(), CONTENT_X + 12, cy);
}

} // namespace FileRow
} // namespace MonoMesh
