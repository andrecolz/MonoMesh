#pragma once

#include "view_base.h"
#include "../mic_recorder.h"

namespace MonoMesh {

class ViewMic : public ViewBase {
public:
    void onEnter() override;
    void onExit() override;
    void draw(M5GFX& gfx) override;
    void update() override;
    void onKey(Keyboard::Key key) override;
    bool handleTouch(const TouchEvent& ev) override;
    bool scrollPage(int8_t direction) override;
    bool hasModal() const override { return !_pendingDelete.empty(); }
    bool resetToRoot() override;

private:
    void reload();
    void requestDelete(size_t index);
    void drawStatus(M5GFX& gfx);
    size_t pageCount() const;

    std::vector<std::string> _names;
    std::string _pendingDelete;
    size_t _page = 0;
    uint32_t _revision = 0;
    uint32_t _mountGeneration = 0;
    bool _mounted = false;
    bool _listError = false;
    bool _confirmDelete = false;
    bool _deleteError = false;
    MicRecorder::State _lastState = MicRecorder::State::Idle;
    bool _talk = false;
    uint32_t _displayedTick = 0;
};

} // namespace MonoMesh
