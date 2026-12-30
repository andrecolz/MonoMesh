// g++ -std=c++11 -O2 tools/tests/test_notes.cpp -o /tmp/test_notes && /tmp/test_notes
#include "../../src/notes/store.h"
#include "../../src/chat_text.h"
#include "../../src/ble_devices.h"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <random>
#include <sys/resource.h>
#include <signal.h>
using namespace MonoMesh;
using namespace Notes;
using namespace Keyboard;
static Key key(int code, int mods = 0) {
    return {uint8_t(code), uint8_t(mods), false, 0};
}

void testDevices() {
    Bluetooth::Device mouse{}, keys{}, beacon{};
    const uint8_t hid[] = {3, 3, 0x12, 0x18, 3, 0x19, 0xc2, 3};
    const uint8_t response[] = {3, 0x19, 0xc1, 3, 4, 9, 'K', 'B', '1'};
    const uint8_t bad[] = {2, 8, 'x', 9, 0x19, 0xc1, 3};
    mouse.parse(hid, sizeof hid);
    keys.parse(response, sizeof response);
    beacon.parse(bad, sizeof bad);
    assert(mouse.hid && !mouse.keyboard);
    assert(keys.keyboard && keys.hid && !strcmp(keys.name, "KB1"));
    assert(!beacon.keyboard && !strcmp(beacon.name, "x"));
    assert(keys.priority() > mouse.priority() && mouse.priority() > beacon.priority());
    beacon.saved = true;
    assert(beacon.priority() > keys.priority());
}
void testChat() {
    std::string italian;
    for (int c : {51, 52, 47, 46, 50}) italian += key(c).italian();
    assert(italian == "òàèìù" && ChatText::cells(italian) == 5);
    const std::string longText(222, 'a');
    for (size_t capacity : {37u, 64u}) {
        assert(ChatText::preview(longText, longText.size(), capacity) == std::string(capacity - 1, 'a') + "_");
        assert(ChatText::preview(longText, 0, capacity) == "_" + std::string(capacity - 1, 'a'));
        std::string accented;
        for (int i = 0; i < 22; ++i) accented += italian;
        for (size_t pos = 0; pos <= accented.size(); pos += 2) {
            const auto view = ChatText::preview(accented, pos, capacity);
            assert(ChatText::cells(view) == capacity && view.size() == 2 * capacity - 1);
            const auto cursor = view.find('_');
            assert(cursor != std::string::npos && cursor <= pos && cursor % 2 == 0);
            assert(view.substr(0, cursor) == accented.substr(pos - cursor, cursor));
            assert(view.substr(cursor + 1) == accented.substr(pos, view.size() - cursor - 1));
        }
    }
    assert(ChatText::preview("ciao è", 5, 64) == "ciao _è");
    auto lines = ChatText::wrap("abc" + italian + " abc", 4, 10);
    assert(lines.size() == 3 && lines[0] == "abcò" && lines[1] == "àèìù" && lines[2] == "abc");
    assert(ChatText::wrap(italian, 4, 1)[0] == "ò...");
    for (size_t w = 1; w <= 40; ++w) {
        std::string joined;
        for (auto& line : ChatText::wrap(italian + "ciao" + italian, w, 20)) {
            assert(ChatText::cells(line) <= w && !trail(line.front()));
            joined += line;
        }
        assert(joined == italian + "ciao" + italian);
    }
    State state;
    Keys space{};
    add(space, 44);
    int toggles = 0;
    state.apply(space, 0, [&](Key k) { if (!k.repeated) ++toggles; });
    Key repeated;
    assert(state.poll(500, repeated) && repeated.code == 44 && repeated.repeated && toggles == 1);
}
void testKeys() {
    const uint8_t map[] = {5,    1,    9,    6,    0xa1, 1,    5,    7,    0x19, 224,  0x29,
                           231,  0x75, 1,    0x95, 8,    0x81, 2,    0x75, 8,    0x95, 1,
                           0x81, 3,    0x95, 6,    0x19, 0,    0x29, 101,  0x81, 0,    0xc0};
    uint8_t packet[] = {2, 0, 4, 5, 0, 0, 0, 0};
    Keys k;
    assert(decode(map, sizeof map, 0, packet, sizeof packet, k));
    assert(has(k, 225) && has(k, 4) && has(k, 5));
    State state;
    std::string input;
    auto emit = [&](Key event) { input += event.italian(); };
    state.apply(k, 0, emit);
    state.apply(k, 50, emit);
    assert(input == "AB");
    Key repeat;
    assert(!state.poll(479, repeat) && state.poll(480, repeat) && repeat.repeated && repeat.italian() == "B");
    state.apply(Keys{}, 501, emit);
    assert(!state.poll(999, repeat));
    packet[2] = 1;
    assert(!decode(map, sizeof map, 0, packet, sizeof packet, k));
    assert(!decode(map, sizeof map, 0, packet, 4, k));
    const uint8_t bitmap[] = {5, 7, 0x85, 3, 0x19, 4, 0x29, 11, 0x75, 1, 0x95, 8, 0x81, 2};
    assert(decode(bitmap, sizeof bitmap, 3, packet, 1, k) && has(k, 5));
    assert(!decode(bitmap, sizeof bitmap, 2, packet, 1, k));
    assert(key(47).italian() == "è" && key(47, 2).italian() == "é" && key(52).italian() == "à");
    assert(key(51, 64).italian() == "@" && key(8, 64).italian() == "€");
    assert(key(50).italian() == "ù" && key(51).italian() == "ò" && key(46).italian() == "ì");
    assert(key(4, 1).italian().empty());
}
void testShortcuts() {
    assert(key(48).italian() == "+" && key(56).italian() == "-");
    for (int i = 0; i < 4; i++)
        assert(key(84 + i).italian()[0] == "/*-+"[i]);
    Keys keys{};
    bool kb = true;
    uint8_t media[] = {5, 12, 0x85, 3, 9, 0x70, 9, 0x6f, 0x75, 1, 0x95, 2, 0x81, 2};
    uint8_t data[] = {2, 0};
    assert(decode(media, sizeof media, 3, data, 1, keys, &kb) && !kb && has(keys, LightUp) &&
           !has(keys, LightDown));
    uint8_t array[] = {5, 12, 0x75, 16, 0x95, 1, 0x81, 0};
    data[0] = 0x70;
    assert(decode(array, sizeof array, 0, data, 2, keys) && has(keys, LightDown));
    State state;
    int windows = 0;
    keys = {};
    add(keys, 231);
    for (int i = 0; i < 2; ++i)
        state.apply(keys, 1, [&](Key k) {
            assert(k.code == 227);
            windows++;
        });
    assert(windows == 1);
    Editor e;
    e.heading = false;
    e.layout(5, 1);
    e.replace("bella è qui");
    assert(e.end(0) == 5 && e.lines[1] == 6 && e.body.text == "bella è qui");
    e.key(key(80, 1));
    e.key(key(80, 3));
    std::string clip;
    assert(!e.clipboardKey(key(6, 1), clip) && clip == "è ");
    assert(e.clipboardKey(key(27, 1), clip) && e.body.text == "bella qui");
    assert(e.clipboardKey(key(25, 1), clip) && e.body.text == "bella è qui");
    e.key(key(74, 1));
    e.key(key(79, 1));
    assert(e.body.pos == 6);
    e.heading = true;
    clip = "più\nmeno";
    assert(e.clipboardKey(key(25, 1), clip) && e.title.text == "più meno");
}
void testEditor() {
    Editor e;
    e.layout(4, 2);
    assert(e.heading);
    e.replace("Caffè");
    e.key(key(42));
    e.key(key(47));
    assert(e.title.text == "Caffè");
    e.key(key(43));
    e.replace("abcèf\n1234\n\nè");
    assert(e.pages() == 3 && e.page() == 2);
    size_t pos = e.body.pos;
    e.layout(8, 3);
    assert(e.body.pos == pos && e.page() == 1);
    e.key(key(75));
    assert(e.page() == 0);
    e.key(key(78));
    assert(e.page() == 1);
    e.key(key(74, 1));
    e.key(key(79, 2));
    e.key(key(79, 2));
    e.replace("ù");
    assert(e.body.text == "ùcèf\n1234\n\nè");
    e.key(key(76));
    assert(e.body.text.substr(0, 4) == "ùè");
    e.key(key(77, 1));
    e.key(key(42));
    assert(e.body.text.back() == '\n');
    e.key(key(4, 1));
    e.key(key(42));
    assert(e.body.text.empty() && e.lines.size() == 1);
    std::mt19937 rng(123);
    for (int i = 0; i < 12000; i++) {
        int codes[] = {44, 4, 47, 52, 40, 42, 76, 79, 80, 74, 77, 81, 82, 75, 78};
        e.key(key(codes[rng() % 15], rng() % 4 == 0 ? 2 : 0));
        if (i % 97 == 0)
            e.layout(1 + rng() % 17, 1 + rng() % 9);
        auto copy = e;
        copy.wrap();
        assert(copy.lines == e.lines && valid(e.body.text));
        assert(e.body.pos <= e.body.text.size() && !trail(e.body.text[e.body.pos]));
    }
    e = Editor{};
    e.heading = false;
    e.layout(4, 2);
    e.replace("abcèf");
    e.key(key(74, 1));
    e.key(key(77));
    assert(e.body.pos == 5 && e.row() == 0);
    e.key(key(42));
    assert(e.body.text == "abcf");
    assert(!autosaveDue(1100, 1, 1) && autosaveDue(1101, 1, 1));
    assert(autosaveDue(6100, 5999, 100) && autosaveDue(500, UINT32_MAX - 600, UINT32_MAX - 600));
    for (int r = 0; r < 4; ++r) {
        int x = 13, y = 57;
        rotateTouch(r, x, y);
        const int xs[] = {13, 57, 466, 742}, ys[] = {57, 466, 742, 13};
        assert(x == xs[r] && y == ys[r]);
        // Physical Btn Down marker must stay on the corresponding panel edge.
        int a = 4, b = 139, c = 9, d = 230;
        rotateTouch(r, a, b);
        rotateTouch(r, c, d);
        const int left[] = {4, 139, 470, 569}, top[] = {139, 470, 569, 4};
        assert(std::min(a, c) == left[r] && std::min(b, d) == top[r]);
        assert(abs(c - a) == (r % 2 ? 91 : 5) && abs(d - b) == (r % 2 ? 5 : 91));
    }
    Orientation o;
    assert(o.sample(0, 0, 1, 0) == 0 && o.sample(0, -1, 0, 0) == 0);
    assert(o.sample(.7, -.7, 0, 0) == 0);
    assert(o.sample(0, -1, 0, 0) == 0 && o.sample(0, -1, 0, 0) == 0 && o.sample(0, -1, 0, 0) == 1);
    assert(o.sample(0, 2, 0, 1) == 1);
    // Inclined desk stand. Require three consecutive readings after each change.
    for (int r = 0; r < 4; ++r) {
        const float xs[] = {-.4f, 0, .4f, 0}, ys[] = {0, -.4f, 0, .4f};
        int old = (r + 3) % 4;
        for (int i = 1; i <= 3; i++)
            assert(o.sample(xs[r], ys[r], .916f, old) == (i == 3 ? r : old));
        assert(o.sample(0, 0, 1, r) == r);
    }
}
void testDoubleTap() {
    Editor e;
    WordTap taps;
    e.heading = false;
    e.body.text = "Un caffè, grazie!\nseconda";
    e.layout(8, 2);
    assert(!taps.tap(e.body, 3, 60, 10, 100));
    assert(taps.tap(e.body, 4, 72, 12, 340));
    assert(e.body.left() == 3 && e.body.right() == 9);
    assert(e.replace("tè") && e.body.text == "Un tè, grazie!\nseconda");
    assert(!taps.tap(e.body, 6, 90, 10, 400)); // comma
    assert(!taps.tap(e.body, 7, 100, 10, 500)); // space
    assert(!taps.tap(e.body, 8, 110, 10, 600));
    assert(!taps.tap(e.body, 8, 110, 10, 1100)); // too slow
    assert(!taps.tap(e.body, 8, 145, 10, 1200)); // too far
    e.title.text = "Titolo";
    assert(!taps.tap(e.title, 1, 145, 10, 1250)); // different field
    assert(taps.tap(e.title, 2, 146, 10, 1400));
    assert(e.title.left() == 0 && e.title.right() == 6);
    assert(!taps.tap(e.body, e.body.text.size(), 12, 90, 1700));
    e.body.text = "test_one99 parola";
    e.layout(4, 3);
    assert(!taps.tap(e.body, 5, 28, 60, 2000));
    assert(taps.tap(e.body, 6, 40, 60, 2200));
    assert(e.body.left() == 0 && e.body.right() == 10);
}
int main() {
    testDoubleTap();
    testDevices();
    testChat();
    testKeys();
    testEditor();
    testShortcuts();
    char dir[] = "/tmp/notes-XXXXXX";
    assert(mkdtemp(dir));
    Store s(dir);
    std::vector<Entry> list;
    std::string a = "0123456789abcdef", b = "1123456789abcdef", data = "Caffè\nTest\nà", out;
    assert(s.save(a, data, true, 0) && s.save(b, data, true, 0));
    Editor reopened;
    reopened.body.text = "Test\nà";
    reopened.title.text = "Caffè";
    assert(s.remember(a, fingerprint(data), 5, 3, false));
    s.restore(a, fingerprint(data), reopened);
    assert(reopened.body.pos == 5 && !reopened.heading && reopened.title.pos == 3);
    reopened.body.move(0);
    s.restore(a, 123, reopened);
    assert(!reopened.body.pos);
    assert(s.remember(a, fingerprint(data), 6, 3, false));
    s.restore(a, fingerprint(data), reopened);
    assert(!reopened.body.pos);
    assert(!s.save(a, "overwritten", true, 0));
    assert(s.list(list) && list.size() == 2);
    assert(!s.save(a, "modified", false, 123));
    assert(!rename((s.root + a + ".txt").c_str(), (s.root + a + ".bak").c_str()));
    assert(s.list(list) && s.load(a, out) && out == data);
    // A real short write: limit this process only, restore before benchmarks.
    struct rlimit limits;
    assert(!getrlimit(RLIMIT_FSIZE, &limits));
    auto small = limits;
    small.rlim_cur = 3;
    signal(SIGXFSZ, SIG_IGN);
    assert(!setrlimit(RLIMIT_FSIZE, &small));
    assert(!s.save(a, "titolo\ncorpo", false, fingerprint(data)));
    assert(!setrlimit(RLIMIT_FSIZE, &limits));
    assert(s.load(a, out) && out == data);
    assert(s.save(a, "Nota\naggiornata", false, fingerprint(data)));
    assert(s.load(a, out) && out == "Nota\naggiornata");
    assert(s.read(s.root + a + ".bak", out) && out == data);
    assert(s.erase(a) && s.erase(b));
    assert(!valid("\xc0\x80") && !valid("\xed\xa0\x80") && !valid("\xe0\xa0"));
    puts("HID, UTF-8, edit, orientation, storage OK");
    using Clock = std::chrono::steady_clock;
    for (int n : {1024, 32768, 131072}) {
        data = "Test\n";
        while (int(data.size()) < n + 5)
            data += "caffè!\n";
        assert(s.save(a, data, true, 0));
        std::vector<long> open, insert, rotate;
        Editor e;
        for (int i = 0; i < 101; i++) {
            e = Editor{};
            e.heading = false;
            auto start = Clock::now();
            assert(s.load(a, out));
            e.body.text = out.substr(5);
            e.layout(32, 21);
            auto t = Clock::now();
            e.body.move(e.body.text.size());
            e.key(key(42));
            e.key(key(4));
            auto u = Clock::now();
            e.layout(55, 11);
            auto v = Clock::now();
            auto us = [](Clock::duration d) {
                return std::chrono::duration_cast<std::chrono::nanoseconds>(d).count();
            };
            open.push_back(us(t - start));
            insert.push_back(us(u - t));
            rotate.push_back(us(v - u));
        }
        for (auto p : {&open, &insert, &rotate})
            std::sort(p->begin(), p->end());
        printf("%d bytes, median/p95 us: open %.2f/%.2f, end edit %.2f/%.2f, reflow %.2f/%.2f, buffer+index "
               "capacity %zu B\n",
               n, open[50] / 1e3, open[95] / 1e3, insert[50] / 1e3, insert[95] / 1e3, rotate[50] / 1e3,
               rotate[95] / 1e3, e.body.text.capacity() + e.lines.capacity() * sizeof(uint32_t));
        assert(s.erase(a));
    }
    assert(!rmdir(dir) && !s.load(a, out) && !s.save(b, data, true, 0));
}
