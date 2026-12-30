#include "file_row.h"
#include "view_notes.h"
#include "../bsp_papermono.h"
#include "../storage_manager.h"
#include "../ui_engine.h"
#include "../touch_keys.h"

namespace MonoMesh {
using namespace Notes;
namespace {
ViewNotes* active = nullptr;
void button(M5GFX& g, int x, int y, int w, int h, const char* label, bool black = false) {
    auto fg = black ? TFT_WHITE : TFT_BLACK, bg = black ? TFT_BLACK : TFT_WHITE;
    g.fillRoundRect(x + 2, y + 2, w - 4, h - 4, 6, bg);
    g.drawRoundRect(x + 2, y + 2, w - 4, h - 4, 6, TFT_BLACK);
    g.setTextColor(fg, bg);
    g.setTextDatum(textdatum_t::middle_center);
    g.drawString(label, x + w / 2, y + h / 2);
}
} // namespace
void ViewNotes::screen() {
    fullPending = true;
    UIEngine::getInstance().requestFullRefresh();
}
void ViewNotes::changeZoom(int delta) {
    int level = std::max(0, std::min(3, zoom + delta));
    if (level == zoom)
        return;
    zoom = level;
    layout();
    screen();
}
void ViewNotes::layout() {
    wordTap.reset();
    width = M5.Display.width();
    height = M5.Display.height();
    physical = Keyboard::connected();
    if (physical)
        touch = shift = accents = symbols = false;
    editor.layout((width - 28) / cell(), std::max(1, (toolbarTop() - viewBodyTop()) / lineHeight()));
}
void ViewNotes::reload() {
    auto& sd = StorageManager::getInstance();
    mounted = sd.isSdMounted();
    generation = sd.getSdMountGeneration();
    entries.clear();
    confirm = false;
    error = !mounted ? "Insert microSD" : store.list(entries) ? "" : "microSD error";
    selected = std::max(0, std::min(selected, int(entries.size()) - 1));
    screen();
}
void ViewNotes::onEnter() {
    active = this;
    layout();
    if (!editing)
        reload();
}
bool ViewNotes::canExit() {
    if (save(true)) return true;
    confirm = true;
    screen();
    return false;
}
void ViewNotes::onExit() {
    active = nullptr;
    editing = confirm = touch = false;
    editor = Editor{};
    entries.clear();
    cache.clear();
}
void ViewNotes::open(bool create) {
    uint32_t start = micros();
    if (!StorageManager::getInstance().isSdMounted()) {
        reload();
        return;
    }
    Editor doc;
    if (create) {
        char name[17];
        snprintf(name, sizeof name, "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
        if (!store.unused(name)) {
            error = "microSD error";
            screen();
            return;
        }
        id = name;
    } else {
        if (entries.empty())
            return;
        id = entries[selected].id;
        std::string data;
        if (!store.load(id, data)) {
            error = "Read failed";
            screen();
            return;
        }
        expected = fingerprint(data);
        size_t split = data.find('\n');
        doc.title.text = data.substr(0, split);
        doc.title.move(split);
        doc.body.text = data.substr(split + 1);
        doc.heading = false;
        store.restore(id, expected, doc);
    }
    editor = std::move(doc);
    editing = true;
    touch = shift = accents = symbols = false;
    error.clear();
    fresh = create;
    dirty = false;
    revision = 0;
    layout();
    screen();
    if (create)
        edit(true, millis());
    ESP_LOGI("Notes", "open=%lu us bytes=%u heap=%u psram=%u", (unsigned long)(micros() - start),
             (unsigned)editor.body.text.size(), ESP.getFreeHeap(), ESP.getFreePsram());
}
// Only the immutable snapshot crosses tasks. The release/acquire on running
// publishes the result before the UI compares its current revision.
void ViewNotes::writeSnapshot() {
    job.success = store.save(job.id, job.data, job.fresh, job.expected);
    if (!job.success) {
        // A short-lived VFS error can clear once another SD client closes its file.
        // Repeat the same guarded transaction, never bypass the version check.
        const int reason = errno;
        delay(35);
        job.success = store.save(job.id, job.data, job.fresh, job.expected);
        ESP_LOGW("Notes", "Save retry (errno %d), success=%d", reason, int(job.success));
    }
    if (job.success && !store.remember(job.id, fingerprint(job.data), job.bodyPos, job.titlePos, job.heading))
        ESP_LOGW("Notes", "Cursor metadata unavailable");
    job.running = false;
}
void ViewNotes::finish() {
    if (!pending || job.running.load())
        return;
    pending = false;
    if (job.success) {
        expected = fingerprint(job.data);
        fresh = false;
        dirty = revision != job.revision;
        error.clear();
    } else {
        error = StorageManager::getInstance().isSdMounted() ? "SD! Retry" : "No SD card";
        modifiedAt = millis();
    }
    firstChange = millis();
    std::string().swap(job.data);
    redraw = true;
}
bool ViewNotes::save(bool sync) {
    if (sync)
        while (job.running.load())
            delay(2);
    finish();
    if (!dirty || pending) {
        if (sync && editing && !dirty && !fresh && !confirm && StorageManager::getInstance().isSdMounted())
            store.remember(id, expected, editor.body.pos, editor.title.pos, editor.heading);
        return !dirty;
    }
    if (!StorageManager::getInstance().isSdMounted()) {
        error = "No SD card";
        redraw = true;
        firstChange = modifiedAt = millis();
        return false;
    }
    job.data = editor.title.text + "\n" + editor.body.text;
    job.bodyPos = editor.body.pos;
    job.titlePos = editor.title.pos;
    job.heading = editor.heading;
    job.id = id;
    job.fresh = fresh;
    job.expected = expected;
    job.revision = revision;
    pending = true;
    job.running = true;
    if (sync) {
        writeSnapshot();
        finish();
        return !dirty;
    }
    if (xTaskCreate(
            [](void* ptr) {
                static_cast<ViewNotes*>(ptr)->writeSnapshot();
                vTaskDelete(nullptr);
            },
            "NoteSave", 6144, this, 1, nullptr) != pdPASS) {
        // BLE can leave too little contiguous internal RAM for another task stack.
        ESP_LOGW("Notes", "No worker stack, saving on UI task");
        writeSnapshot();
        finish();
    }
    return false;
}
bool ViewNotes::prepareUnmount(uint32_t timeout, bool flush) {
    if (!active)
        return true;
    uint32_t start = millis();
    while (active->job.running.load()) {
        if (millis() - start >= timeout)
            return false;
        delay(2);
    }
    active->finish();
    return !flush || active->save(true);
}
void ViewNotes::edit(bool modified, uint32_t time) {
    if (modified) {
        if (!dirty)
            firstChange = millis();
        dirty = true;
        revision++;
        modifiedAt = millis();
    }
    if (!inputAt)
        inputAt = time;
    redraw = true;
}
bool ViewNotes::resetToRoot() {
    if (!editing)
        return false;
    if (!canExit()) return false;
    editing = touch = false;
    editor = Editor{};
    reload();
    return true;
}
void ViewNotes::back() {
    if (confirm) {
        confirm = false;
        screen();
    } else if (editing)
        resetToRoot();
    else {
        UIEngine::getInstance().openFuncDrawer();
    }
}
void ViewNotes::remove() {
    if (confirm && editing) {
        // Explicit discard only. A failed save never drops the buffer on its own.
        confirm = false;
        dirty = false;
        resetToRoot();
        return;
    }
    if (!confirm || entries.empty())
        return;
    confirm = false;
    if (!store.erase(entries[selected].id)) {
        error = "Delete failed";
        screen();
    } else
        reload();
}
bool ViewNotes::scrollPage(int8_t dir) {
    wordTap.reset();
    if (confirm)
        return false;
    if (editing) {
        if ((dir < 0 && !editor.page()) || (dir > 0 && editor.page() + 1 >= editor.pages()))
            return false;
        editor.key({uint8_t(dir < 0 ? 75 : 78), 0, false, 0});
        edit(false, millis());
    } else {
        selected = std::max(0, std::min(int(entries.size()) - 1, selected + dir * listRows()));
        screen();
    }
    return true;
}
void ViewNotes::onKey(Keyboard::Key k) {
    wordTap.reset();
    if (k.code == 41) {
        back();
        return;
    }
    if (confirm) {
        if (k.code == 40 && !editing)
            remove();
        return;
    }
    if (k.code == 75 || k.code == 78) {
        if (editing && k.shift()) {
            editor.key(k);
            edit(false, k.time);
        } else
            scrollPage(k.code == 75 ? -1 : 1);
        return;
    }
    if (!editing) {
        if (k.code == 44)
            open(true);
        else if (k.code == 40 || k.code == 88)
            open(false);
        else if (k.code == 76 && !entries.empty()) {
            confirm = true;
            screen();
        } else if (k.code >= 79 && k.code <= 82) {
            int dir = k.code == 79 || k.code == 81 ? 1 : -1;
            int old = selected;
            selected = std::max(0, std::min(int(entries.size()) - 1, selected + dir));
            if (old / listRows() != selected / listRows())
                screen();
            else
                redraw = true;
        }
        return;
    }
    const bool ctrl = k.ctrl() && !(k.mods & 64);
    if (ctrl && (k.code == 6 || k.code == 27 || k.code == 25)) {
        edit(editor.clipboardKey(k, clipboard), k.time);
        return;
    }
    if (ctrl && (k.code == 48 || k.code == 56 || k.code == 86 || k.code == 87)) {
        bool zoomIn = k.code == 48 || k.code == 87;
        changeZoom(zoomIn ? 1 : -1);
        return;
    }
    if (ctrl && k.code == 22) {
        save(true);
        return;
    }
    edit(editor.key(k), k.time);
}
void ViewNotes::update() {
    if (physical != Keyboard::connected()) {
        layout();
        screen();
    }
    finish();
    auto& sd = StorageManager::getInstance();
    if (mounted != sd.isSdMounted() || generation != sd.getSdMountGeneration()) {
        if (!editing)
            reload();
        else {
            mounted = sd.isSdMounted();
            generation = sd.getSdMountGeneration();
            if (mounted) {
                // The card may have returned between the two renames.
                std::vector<Entry> recovered;
                if (!store.list(recovered))
                    error = "SD error";
                else
                    error.clear();
            } else
                error = "No SD card";
            redraw = true;
        }
    }
    uint32_t now = millis();
    if (!confirm && dirty && !pending && autosaveDue(now, modifiedAt, firstChange))
        save(false);
    auto& g = M5.Display;
    if (measureFrom && !g.displayBusy()) {
        sampleTotal += now - measureFrom;
        if (++sampleCount == 16) {
            ESP_LOGI("Notes", "16 updates: mean input-to-idle %lu ms, free heap %u, free PSRAM %u",
                     (unsigned long)(sampleTotal / sampleCount), ESP.getFreeHeap(), ESP.getFreePsram());
            sampleCount = sampleTotal = 0;
        }
        measureFrom = 0;
    }
    const auto& ui = UIEngine::getInstance();
    if (ui.isQuickMenuOpen() || ui.isFuncDrawerOpen())
        return;
    if (!confirm && redraw && !fullPending && now - painted >= 60 && !g.displayBusy())
        paint(g, false);
}
size_t ViewNotes::titleStart() const {
    // Keep a scrolled title still between the two taps.
    if (wordTap.field == &editor.title) return titleTapStart;
    size_t pos = editor.title.pos;
    for (int i = 0; i < titleCols() && pos; i++)
        pos = prev(editor.title.text, pos);
    return pos;
}
void ViewNotes::draw(M5GFX& g) {
    layout();
    fullPending = false;
    paint(g, true);
}
void ViewNotes::paint(M5GFX& g, bool full) {
    auto old = g.getFont();
    g.setFont(&fonts::efontJA_24);
    g.setTextSize(1);
    int top = height, low = 0;
    size_t slot = 0;
    const bool pageTurn = editing && !full && paintedPage != editor.page();
    paintedPage = editor.page();
    if (full || pageTurn)
        cache.clear();
    auto changed = [&](int y, int h, const std::string& value) {
        if (slot == cache.size())
            cache.emplace_back();
        auto& last = cache[slot++];
        if (!full && !pageTurn && last == value)
            return false;
        last = value;
        top = std::min(top, y);
        low = std::max(low, y + h);
        g.fillRect(0, y, width, h, TFT_WHITE);
        return true;
    };
    auto label = [&](const std::string& text, int x, int y) {
        g.setTextColor(TFT_BLACK, TFT_WHITE);
        g.setTextDatum(textdatum_t::middle_center);
        g.drawString(text.c_str(), x, y);
    };
    std::string warning = !error.empty() ? error : editing && editor.limit ? "Limit" : "";
    auto header = [&](size_t page, size_t total) {
        const int cy = viewTop() + VIEW_HEADER_HEIGHT / 2;
        drawAppHeaderBackground(g, viewTop());
        g.setFont(&fonts::Font0);
        g.setTextSize(2);
        g.setTextColor(TFT_BLACK);
        g.setTextDatum(textdatum_t::middle_left);
        if (!editing)
            g.drawString("NOTE", 18, cy);
        else if (editor.title.text.empty() && !editor.heading)
            g.drawString("Title", 18, cy);
        g.setTextDatum(textdatum_t::middle_right);
        const bool numbered = total > 1 && (editing || warning.empty());
        if (numbered) {
            std::string number = "[" + std::to_string(page) + "/" + std::to_string(total) + "]";
            if (!warning.empty())
                g.setTextSize(1.5f);
            g.drawString(number.c_str(), width - 14, !warning.empty() ? cy - 5 : cy);
        }
        if (!warning.empty()) {
            g.setTextColor(TFT_WHITE, TFT_BLACK);
            if (editing)
                g.setTextSize(1);
            g.drawString(warning.c_str(), width - 14, numbered ? cy + 11 : cy);
        }
        g.setFont(&fonts::efontJA_24);
        g.setTextSize(1);
    };
    if (!editing) {
        int start = selected / listRows() * listRows();
        if (full)
            header(start / listRows() + 1,
                   std::max(size_t(1), (entries.size() + listRows() - 1) / listRows()));
        for (int i = start; i < int(entries.size()) && i < start + listRows(); i++) {
            int y = viewBodyTop() + (i - start) * 60;
            if (!changed(y, 56, selected == i ? "1" : "0"))
                continue;
            auto& t = entries[i].title;
            FileRow::draw(g, y, t.empty() ? "Untitled" : t, !physical, selected == i);
        }
        if (full && !physical) {
            int cy = viewBottom() - 42;
            g.fillCircle(width - 52, cy, 32, TFT_BLACK);
            g.fillRect(width - 68, cy - 2, 33, 5, TFT_WHITE);
            g.fillRect(width - 54, cy - 16, 5, 33, TFT_WHITE);
        }
    } else {
        auto& e = editor;
        std::string pages = std::to_string(e.page() + 1) + "/" + std::to_string(e.pages());
        auto line = [&](const Field& f, size_t start, size_t end, int y, int h, bool title, bool cursor) {
            int pitch = title ? 12 : cell(), x = title ? 18 : 14;
            size_t a = std::min(end, std::max(start, f.left())),
                   b = std::min(end, std::max(start, f.right()));
            if (title != e.heading || a == b)
                a = b = start;
            auto signature = f.text.substr(start, end - start) + "\n" + std::to_string(a - start) + "," +
                             std::to_string(b - start) + "," + (cursor ? std::to_string(f.pos - start) : "-");
            if (title)
                signature += ":" + pages + warning;
            if (!changed(y, h, signature))
                return;
            if (title) {
                header(e.page() + 1, e.pages());
                g.setFont(&fonts::Font0);
                g.setTextSize(2);
            } else
                g.setTextSize(fontScale());
            g.setTextDatum(textdatum_t::middle_center);
            int caret = x;
            for (size_t p = start; p < end;) {
                bool selected = p >= a && p < b;
                if (selected)
                    g.fillRect(x, y + 2, pitch, h - 4, TFT_BLACK);
                if (title && !selected)
                    g.setTextColor(TFT_BLACK);
                else
                    g.setTextColor(selected ? TFT_WHITE : TFT_BLACK, selected ? TFT_BLACK : TFT_WHITE);
                size_t q = next(f.text, p);
                // Keep the system GLCD metrics for ASCII. Use a Unicode glyph for accented letters.
                if (title && q - p > 1) {
                    g.setFont(&fonts::efontJA_24);
                    g.setTextSize(0.82f);
                }
                auto glyph = f.text.substr(p, q - p);
                g.drawString(glyph.c_str(), x + pitch / 2, y + h / 2);
                if (title) {
                    g.setTextColor(selected ? TFT_WHITE : TFT_BLACK);
                    g.drawString(glyph.c_str(), x + pitch / 2 + 1, y + h / 2);
                }
                if (title && q - p > 1) {
                    g.setFont(&fonts::Font0);
                    g.setTextSize(2);
                }
                x += pitch;
                if (p < f.pos)
                    caret = x;
                p = q;
            }
            if (cursor)
                g.fillRect(caret - 2, y + 5, 2, h - 10, TFT_BLACK);
            if (title)
                g.setFont(&fonts::efontJA_24);
            g.setTextSize(1);
        };
        size_t ts = titleStart();
        line(e.title, ts, at(e.title.text, ts, e.title.text.size(), titleCols()), viewTop(),
             VIEW_HEADER_HEIGHT, true, e.heading);
        size_t row = e.row();
        for (size_t i = 0; i < e.rows; i++) {
            size_t r = e.page() * e.rows + i;
            bool exists = r < e.lines.size();
            line(e.body, exists ? e.lines[r] : 0, exists ? e.end(r) : 0, viewBodyTop() + i * lineHeight(),
                 lineHeight(), false, !e.heading && row == r);
        }
        int y = toolbarTop();
        if (!physical && changed(y, 54, symbols ? "symbols" : "toolbar")) {
            button(g, 10, y, 54, 52, "A-");
            button(g, 64, y, 54, 52, "A+");
            if (touch)
                button(g, 118, y, 76, 52, symbols ? "ABC" : "SYM", symbols);
            button(g, width - 284, y, 112, 52, "Exit");
            button(g, width - 170, y, 158, 52, "Keyboard", touch);
        }
        if (touch && changed(bottom(), viewBottom() - bottom(),
                             std::to_string(shift) + std::to_string(accents) + std::to_string(symbols))) {
            TouchKeys::draw(g, width, bottom(), step(), shift, symbols, accents);
            int w = width / 5, y = viewBottom() - step();
            button(g, 0, y, w, step(), "Shift", shift);
            button(g, w, y, w, step(), "àèì", accents);
            button(g, w * 2, y, 2 * w, step(), "Space");
            button(g, w * 4, y, w, step(), "Send");
        }
    }
    if (confirm) {
        int x = width / 2 - 195, y = height / 2 - 76;
        g.fillRoundRect(x, y, 390, 152, 10, TFT_WHITE);
        g.drawRoundRect(x, y, 390, 152, 10, TFT_BLACK);
        label(editing ? "Exit without saving?" : "Delete note?", width / 2, y + 40);
        button(g, x + 10, y + 78, 180, 60, "Cancel");
        button(g, x + 200, y + 78, 180, 60, editing ? "Discard" : "Delete", true);
    }
    g.setFont(old);
    g.setTextSize(1);
    if (!full && low > top)
        EPDDriver::getInstance().flushRect(0, top, width, low - top, !pageTurn);
    painted = millis();
    redraw = false;
    if (inputAt && !full && low > top) {
        measureFrom = inputAt;
#ifdef MONOMESH_KEYBOARD_TIMING
        ESP_LOGI("Notes", "input to flush return %lu ms", (unsigned long)(painted - inputAt));
#endif
    }
    inputAt = 0;
}
bool ViewNotes::handleTouch(const TouchEvent& ev) {
    int x = ev.x, y = ev.y, sx = ev.startX, sy = ev.startY;
    if (ev.type != TouchEventType::Down && ev.type != TouchEventType::Move &&
        !(ev.type == TouchEventType::Click && editing && !confirm && y < toolbarTop()))
        wordTap.reset();
    if (confirm) {
        if (ev.type == TouchEventType::Click && y >= height / 2 + 2 && y <= height / 2 + 62 &&
            abs(x - width / 2) < 185) {
            if (x > width / 2)
                remove();
            else
                back();
        }
        return true;
    }
    if (editing && ((ev.type == TouchEventType::SwipeRight && sx <= TOUCH_EDGE_PX) ||
                    (ev.type == TouchEventType::SwipeLeft && sx >= width - 1 - TOUCH_EDGE_PX))) {
        back();
        return true;
    }
    if (ev.type == TouchEventType::SwipeLeft || ev.type == TouchEventType::SwipeRight ||
        ev.type == TouchEventType::SwipeDown || ev.type == TouchEventType::SwipeUp) {
        if (!editing || sy < bottom())
            scrollPage((abs(x - sx) > abs(y - sy) ? x - sx : y - sy) < 0 ? 1 : -1);
        return true;
    }
    auto position = [&](int px, int py) {
        size_t r = editor.page() * editor.rows +
                   std::min(editor.rows - 1, size_t(std::max(0, py - viewBodyTop()) / lineHeight()));
        return editor.hit(r, std::max(0, (px - 14 + cell() / 2) / cell()));
    };
    if (editing && ev.type == TouchEventType::Up && ev.durationMs >= 600 && sy >= viewBodyTop() &&
        sy < toolbarTop() && y >= viewBodyTop() && y < toolbarTop()) {
        size_t from = position(sx, sy), to = position(x, y);
        editor.heading = editor.trailing = false;
        editor.body.move(from);
        editor.body.move(to, true);
        edit(false, millis());
        return true;
    }
    if (ev.type != TouchEventType::Click)
        return true;
    if (!editing) {
        if (!physical && y >= viewBottom() - 82 && x >= width - 96)
            open(true);
        else if (x >= SWSettings::CONTENT_X && x < width - SWSettings::CONTENT_X &&
                 y >= viewBodyTop() && y < viewBodyTop() + 60 * listRows() &&
                 (y - viewBodyTop()) % 60 < SWSettings::ROW_H) {
            int i = selected / listRows() * listRows() + (y - viewBodyTop()) / 60;
            if (i < int(entries.size())) {
                selected = i;
                if (!physical && x >= FileRow::separatorX()) {
                    confirm = true;
                    screen();
                } else
                    open(false);
            }
        }
        return true;
    }
    auto key = [&](uint8_t code) { onKey({code, 0, false, millis()}); };
    if (y < viewBodyTop()) {
        editor.heading = true;
        auto& t = editor.title;
        const size_t start = titleStart();
        titleTapStart = start;
        const int col = (x - 18) / 12;
        const size_t hit = x >= 18 && col < titleCols() ? at(t.text, start, t.text.size(), col)
                                                        : t.text.size();
        if (!wordTap.tap(t, hit, x, y, millis()))
            t.move(at(t.text, start, t.text.size(), std::min(titleCols(), std::max(0, (x - 12) / 12))));
        edit(false, millis());
    } else if (y < toolbarTop()) {
        const size_t row = editor.page() * editor.rows + (y - viewBodyTop()) / lineHeight();
        auto& body = editor.body;
        size_t hit = body.text.size();
        if (x >= 14 && row < editor.lines.size() && row / editor.rows == editor.page()) {
            const size_t end = editor.end(row);
            const size_t p = at(body.text, editor.lines[row], end, (x - 14) / cell());
            if (p < end) hit = p;
        }
        editor.heading = false;
        editor.trailing = wordTap.tap(body, hit, x, y, millis());
        if (!editor.trailing) body.move(position(x, y));
        edit(false, millis());
    } else if (y < bottom()) {
        if (x >= 10 && x < 118) {
            changeZoom(x < 64 ? -1 : 1);
        } else if (touch && x >= 118 && x < 194) {
            symbols = !symbols;
            shift = accents = false;
            redraw = true;
        } else if (x >= width - 284 && x < width - 172)
            back();
        else if (x >= width - 170 && x < width - 12) {
            touch = !touch;
            layout();
            screen();
        }
    } else if (y >= viewBottom() - step()) {
        int col = x * 5 / width;
        if (col == 0)
            shift = !shift;
        else if (col == 1) {
            accents = !accents;
            symbols = false;
        } else
            key(col == 4 ? 40 : 44);
        redraw = true;
    } else {
        auto value = TouchKeys::hit(x, y, width, bottom(), step(), shift, symbols, accents);
        if (value == "\b")
            key(42);
        else if (!value.empty()) {
            shift = false;
            edit(editor.replace(value), millis());
        }
    }
    return true;
}
} // namespace MonoMesh
