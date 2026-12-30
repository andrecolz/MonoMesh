#pragma once
#include <M5Unified.h>
#include <string>
namespace MonoMesh {
namespace TouchKeys {
// The same key geometry drives drawing and hit testing. Compact mode is for landscape.
template <class F> void visit(int width, int top, int step, bool shifted, bool symbols, bool accents, F f) {
    const char* rows[] = {shifted ? ",.;:?!\"/-'" : "1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"};
    const char* punctuation[] = {"!\"#$%&'()*", "+,-./:;<=>", "?@[\\]^_`{", "|}~    "};
    const char* italian[] = {"à", "è", "é", "ì", "ò", "ù", "À", "È", "É", "Ù"};
    for (int r = 0; r < 4; r++) {
        int n = r == 2 ? 9 : 10;
        int pitch = r == 2 ? 51 : r == 3 ? 49 : 47;
        for (int i = 0; i < (r == 3 ? 8 : n); i++) {
            int left = (r < 2 ? 7 : 12) + i * pitch;
            bool back = r == 3 && i == 7;
            int right = back ? 468 : left + pitch - 5;
            std::string label;
            if (back)
                label = "<-";
            else if (accents && r == 0)
                label = italian[i];
            else {
                char c = symbols ? punctuation[r][i] : rows[r][i];
                label += shifted || symbols ? c : char(tolower((unsigned char)c));
            }
            f(left * width / 480, top + r * step, (right - left) * width / 480, step - 6, label, back);
        }
    }
}
inline void draw(M5GFX& g, int width, int top, int step, bool shift, bool symbols, bool accents = false) {
    g.setTextDatum(textdatum_t::middle_center);
    visit(width, top, step, shift, symbols, accents,
          [&](int x, int y, int w, int h, const std::string& label, bool back) {
              uint16_t bg = back ? TFT_LIGHTGRAY : TFT_WHITE;
              g.drawRoundRect(x, y, w, h, 5, TFT_BLACK);
              g.fillRoundRect(x + 1, y + 1, w - 2, h - 2, 4, bg);
              g.setTextColor(TFT_BLACK, bg);
              g.drawString(label.c_str(), x + w / 2, y + h / 2);
          });
}
inline std::string hit(int x, int y, int width, int top, int step, bool shift, bool symbols,
                       bool accents = false) {
    std::string result;
    visit(width, top, step, shift, symbols, accents,
          [&](int l, int t, int w, int h, const std::string& label, bool back) {
              if (x >= l && x <= l + w && y >= t && y <= t + h && label != " ")
                  result = back ? "\b" : label;
          });
    return result;
}
} // namespace TouchKeys
} // namespace MonoMesh
