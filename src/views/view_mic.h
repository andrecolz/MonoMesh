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
    bool handleTouch(const TouchEvent& ev) override;
    bool scrollPage(int8_t direction) override;
    bool hasModal() const override { return !_pendingDelete.empty(); }
    bool resetToRoot() override;

private:
    void reload();
    void drawStatus(M5GFX& gfx) const;
    size_t pageCount() const;

    std::vector<std::string> _names;
    std::string _pendingDelete;
    size_t _page = 0;
    uint32_t _revision = 0;
    uint32_t _mountGeneration = 0;
    bool _mounted = false;
    bool _listError = false;
    bool _deleteError = false;
    MicRecorder::State _lastState = MicRecorder::State::Idle;
};

} // namespace MonoMesh
