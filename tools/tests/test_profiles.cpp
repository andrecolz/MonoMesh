#include "../../src/hardware_profile.h"
#include "../../src/settings_service.h"
#include "../../src/mic_button.h"
#include "../../src/chat_text.h"
#include <cassert>
#include <initializer_list>

using namespace MonoMesh::HardwareProfile;

static void testMicButton() {
    using Button = MonoMesh::MicButton;
    using Action = Button::Action;
    Button button;
    auto press = [&](uint32_t t, bool down, bool busy = false, bool allowed = true) {
        return button.update(down, allowed, busy, t, 500);
    };
    assert(press(0, true) == Action::None);
    assert(press(499, false) == Action::Next);
    assert(press(1000, true) == Action::None);
    assert(press(1500, true) == Action::Start);
    assert(press(4000, false, true) == Action::None);
    assert(press(6100, true, true) == Action::Stop);
    assert(press(12000, true) == Action::None);
    assert(press(12100, false) == Action::None);
    assert(press(13000, true) == Action::None);
    assert(press(13600, true) == Action::Start);
    assert(press(16001, true, true) == Action::None && button.pushToTalk());
    assert(press(18100, false, true, false) == Action::Stop && !button.pushToTalk());
    assert(press(19000, true) == Action::None);
    assert(press(19200, true, false, false) == Action::None);
    assert(press(19600, false) == Action::None);
    assert(press(UINT32_MAX - 300, true) == Action::None);
    assert(press(200, false) == Action::Start);
    assert(press(400, true, true) == Action::Stop);
    assert(press(450, false) == Action::None);
}

static void testChatPages() {
    using MonoMesh::ChatText::paginate;
    auto shortBubble = [](size_t) { return 52; };
    auto pages = paginate(0, 568, 8, shortBubble);
    assert(pages.size() == 1 && pages[0].first == 0 && pages[0].height == 0);
    pages = paginate(3, 568, 8, shortBubble);
    assert(pages.size() == 1 && pages[0].height == 172);
    pages = paginate(12, 568, 8, shortBubble);
    assert(pages.size() == 2 && pages[0].first == 0 && pages[1].first == 3);
    assert(pages[0].end == 9 && pages[0].height == 532);
    assert(pages[1].end == 12 && pages[1].height == 532);
    pages = paginate(30, 568, 8, shortBubble);
    assert(pages.size() == 4 && pages[0].end == 9 && pages[1].first == 3);
    assert(pages[1].end == pages[2].first && pages[2].end == pages[3].first && pages[3].end == 30);
    const int heights[] = {52, 72, 152, 72, 52};
    pages = paginate(5, 232, 8, [&](size_t i) { return heights[i]; });
    assert(pages.size() == 3 && pages[0].first == 0 && pages[1].first == 1 && pages[1].height == 232 && pages[2].first == 3);
    assert(pages[0].end == 2 && pages[0].height == 132);
    pages = paginate(4, 232, 8, [&](size_t i) { return heights[i]; });
    assert(pages.size() == 2 && pages[1].first == 2 && pages[1].height == 232);
}

int main() {
    testMicButton();
    testChatPages();
    static_assert(navCount == 4, "Four shortcuts");
    static_assert(appCount == (hasLoRa ? 9 : 6), "Unexpected drawer size");
    bool seen[ViewCount]{};
    for (const auto& app : apps) {
        assert(app.viewIndex >= 0 && app.viewIndex < ViewCount);
        assert(!seen[app.viewIndex] && *app.label);
        seen[app.viewIndex] = true;
    }
    assert(validHistory(defaultNav));
    for (int id = 0; id < ViewCount; ++id) {
        bool radio = id == Chat || id == Nodes || id == Adsb;
        assert(seen[id] == (hasLoRa || !radio));
        if (radio) {
            int fromSD[] = {Notes, Settings, Calc, id};
            assert(validHistory(fromSD) == hasLoRa);
        }
    }
    int order[] = {Notes, Settings, Mic, Calc};
    assert(validHistory(order));
    for (int bad : {-1, int(ViewCount), int(Notes), 255}) {
        order[3] = bad;
        assert(!validHistory(order));
    }
    auto& prefs = MonoMesh::SettingsService::getInstance();
    for (int i = 0; i <= 255; ++i) {
        prefs.setPowerBtnAction(i);
        assert(prefs.getPowerBtnAction() == (i <= 2 || (i == 3 && hasLoRa) ? i : 1));
    }
    prefs.setFrontlight(255);
    assert(prefs.getFrontlight() == 100);
}
