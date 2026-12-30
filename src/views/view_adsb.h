#pragma once

#include "view_base.h"
#include "../adsb_service.h"

namespace MonoMesh {

// Presents a copy of the bounded receiver state. No radio, filesystem or worker
// I/O is done while drawing; opening/closing only requests the lifecycle change.
class ViewAdsb : public ViewBase {
public:
    void onEnter() override;
    void onExit() override;
    void draw(M5GFX& gfx) override;
    void update() override;
    bool handleTouch(const TouchEvent& ev) override;
    void onKey(Keyboard::Key key) override {
        if (key.code == 40 || key.code == 88) queueRefresh();
        else ViewBase::onKey(key);
    }
    bool scrollPage(int8_t direction) override;
    bool resetToRoot() override;

private:
    struct Row {
        char label[32];
        char observed[24];
        char motion[56];
        char position[36];
        bool placeholder;
    };
    static constexpr size_t MAX_ROWS = 10;
    enum class RawAction : uint8_t { Unavailable, InsertSd, Start, Stop, Writing };
    struct Panel {
        char state[40];
        char info[52];
        char receive[64];
        char drops[64];
        char rawState[32];
        char rawDetail[56];
        RawAction rawAction;
        Row rows[MAX_ROWS];
        char pageLabel[16];
        bool canPrev;
        bool canNext;
        bool canStart;
    };

    Panel sample();
    void queueRefresh();
    void drawState(M5GFX& gfx, const Panel& panel) const;
    void drawCounters(M5GFX& gfx, const Panel& panel) const;
    void drawRawStatus(M5GFX& gfx, const Panel& panel) const;
    void drawRawButton(M5GFX& gfx, const Panel& panel) const;
    void drawRow(M5GFX& gfx, size_t index, const Row& row) const;
    void drawFooter(M5GFX& gfx, const Panel& panel) const;

    AdsbSnapshot _snapshot{};
    Panel _panel{}; // actual panel state, updated only for the strip we send
    Panel _target{};
    size_t _page = 0;
    size_t _nextRow = 0;
    uint32_t _sessionAt = 0;
    uint32_t _lastSampleAt = 0;
    uint32_t _lastPaintAt = 0;
    bool _refreshRequested = false;
    bool _manual = false;
    bool _fastRawPaint = false;
    bool _rawOptedIn = false;
    bool _rawStartDeclined = false;
};

} // namespace MonoMesh
