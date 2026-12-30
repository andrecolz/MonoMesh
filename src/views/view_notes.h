#pragma once
#include "view_base.h"
#include "../notes/store.h"
#include <atomic>

namespace MonoMesh {
class ViewNotes : public ViewBase {
  public:
    void onEnter() override;
    bool canExit() override;
    void onExit() override;
    void update() override;
    void draw(M5GFX&) override;
    bool handleTouch(const TouchEvent&) override;
    void onKey(Keyboard::Key) override;
    bool scrollPage(int8_t) override;
    bool resetToRoot() override;
    bool hasModal() const override { return confirm; }
    static bool prepareUnmount(uint32_t timeout, bool flush);

  private:
    struct Save {
        std::atomic<bool> running{false};
        bool success = false, fresh = false;
        std::string id, data;
        uint32_t expected = 0, revision = 0;
        size_t bodyPos = 0, titlePos = 0;
        bool heading = false;
    } job;
    size_t paintedPage = size_t(-1);
    std::string clipboard;
    bool pending = false;
    void writeSnapshot();
    void finish();
    bool save(bool sync);
    void reload();
    void open(bool create);
    void edit(bool modified, uint32_t time);
    void layout();
    void back();
    void remove();
    void paint(M5GFX&, bool full);
    void screen();
    int listRows() const { return (viewBottom() - viewBodyTop() - (physical ? 0 : 84)) / 60; }
    int toolbarTop() const { return bottom() - (physical ? 0 : 54); }
    int titleCols() const { return (width - 166) / 12; }
    int step() const { return width == 480 ? 60 : 43; }
    int bottom() const { return viewBottom() - (touch ? step() * 5 : 0); }
    int zoom = 1;
    void changeZoom(int delta);
    float fontScale() const {
        static constexpr float scales[] = {0.83f, 1.f, 1.35f, 1.65f};
        return scales[zoom];
    }
    int cell() const { return int(14 * fontScale() + 0.5f); }
    int lineHeight() const { return int(30 * fontScale() + 2); }
    size_t titleStart() const;
    Notes::Editor editor;
    Notes::WordTap wordTap;
    size_t titleTapStart = 0;
    Notes::Store store;
    std::vector<Notes::Entry> entries;
    std::vector<std::string> cache;
    std::string id, error;
    int width = 480, height = 800, selected = 0;
    bool physical = false;
    bool editing = false, confirm = false, symbols = false, touch = false, shift = false, accents = false;
    bool dirty = false, fresh = false, redraw = false, fullPending = false, mounted = false;
    uint32_t sampleCount = 0, sampleTotal = 0;
    uint32_t generation = 0, revision = 0, expected = 0, modifiedAt = 0, firstChange = 0, painted = 0,
             inputAt = 0, measureFrom = 0;
};
} // namespace MonoMesh
