#include "../settings_service.h"
#include "../firmware_version.h"
#include "../ble_devices.h"
#include "view_settings.h"
#if MONOMESH_HAS_LORA
#include "../mesh_service.h"
#endif
#include "../bsp_papermono.h"
#include "../epd_driver.h"
#include "../storage_manager.h"
#include "../ui_engine.h"
#include "../connectivity_service.h"
#include "../ota_service.h"
#include <esp_log.h>

static constexpr const char* TAG = "MonoMesh-Settings";

namespace MonoMesh {

using namespace SWSettings;

// ---------------------------------------------------------------- local tables
#if MONOMESH_HAS_LORA
static const int8_t TX_POWERS[] = {13, 14, 17, 20, 22};
static constexpr int NUM_TX_POWERS = 5;

static const int DUTY_VALUES[] = {0, 1, 5, 10, 25, 50, 100};
static const char* DUTY_LABELS[] = {"REGION DEFAULT", "1 %", "5 %", "10 %", "25 %", "50 %", "100 % (OVERRIDE)"};
static constexpr int NUM_DUTY = 7;

static const char* PRESET_LABELS[] = {
    "LONG FAST", "LONG MODERATE", "LONG SLOW", "MEDIUM SLOW", "MEDIUM FAST", "SHORT FAST", "SHORT SLOW"
};
static constexpr int NUM_PRESETS = 7;

static const char* BUZZER_LABELS[] = {"ALL", "NOTIFICATIONS", "DIRECT MSG", "SYSTEM ONLY", "DISABLED"};
static constexpr int NUM_BUZZER_MODES = 5;
#else
static const char* BUZZER_LABELS[] = {"SYSTEM", "DISABLED"};
static constexpr int NUM_BUZZER_MODES = 2;
#endif

static const char* CLOCK_LABELS[] = {"PORTRAIT", "LANDSCAPE", "PORTRAIT 180", "LANDSCAPE 180", "AUTO"};
static constexpr int NUM_CLOCK_FACES = sizeof(CLOCK_LABELS) / sizeof(CLOCK_LABELS[0]);
static constexpr int CLOCK_FACE_AUTO = NUM_CLOCK_FACES - 1;
#if MONOMESH_HAS_LORA
static const char* POWER_BTN_LABELS[] = {"POWER OFF", "STANDBY", "CLOCK", "CLOCK+RX"};
static const char* ROLE_LABELS[] = {"CLIENT", "CLIENT MUTE", "ROUTER"};
static const char* RBC_LABELS[] = {"ALL", "KNOWN ONLY", "OFF"};

static const uint32_t NI_VALUES[] = {1800, 3600, 7200, 10800, 21600, 43200, 86400};
static const char* NI_LABELS[] = {"30 MIN", "1 HOUR", "2 HOURS", "3 HOURS", "6 HOURS", "12 HOURS", "24 HOURS"};
static constexpr int NUM_NI = 7;
static const uint32_t TEL_VALUES[] = {900, 1800, 3600, 7200, 10800, 21600, 43200};
static const char* TEL_LABELS[] = {"15 MIN", "30 MIN", "1 HOUR", "2 HOURS", "3 HOURS", "6 HOURS", "12 HOURS"};
static constexpr int NUM_TEL = 7;
static const uint32_t POS_VALUES[] = {0, 300, 900, 1800, 3600, 7200, 10800};
static const char* POS_LABELS[] = {"OFF", "5 MIN", "15 MIN", "30 MIN", "1 HOUR", "2 HOURS", "3 HOURS"};
static constexpr int NUM_POS = 7;
static const uint32_t NB_VALUES[] = {0, 900, 1800, 3600, 7200, 21600};
static const char* NB_LABELS[] = {"OFF", "15 MIN", "30 MIN", "1 HOUR", "2 HOURS", "6 HOURS"};
static constexpr int NUM_NB = 6;

#else
static const char* POWER_BTN_LABELS[] = {"POWER OFF", "STANDBY", "CLOCK"};
#endif
// ---------------------------------------------------------------- page layouts
// Single source of truth for both drawing and touch. The row indexes used by the handlers below
// follow these tables.
static constexpr const char* ROOT_LABELS[] = {
#if MONOMESH_HAS_LORA
    "SYSTEM", "RADIO", "CHANNELS", "NODE", "MESH", "DATE & TIME", "STORAGE & INFO", "WI-FI", "BLUETOOTH"
#else
    "SYSTEM", "DATE & TIME", "STORAGE & INFO", "WI-FI", "BLUETOOTH"
#endif
};
static constexpr int ROOT_COUNT = sizeof(ROOT_LABELS) / sizeof(ROOT_LABELS[0]);
static_assert(ROOT_COUNT + 1 == int(ViewSettings::Page::Count), "Settings pages and drawer disagree");
static_assert(STATUS_BAR_HEIGHT + VIEW_HEADER_MARGIN + VIEW_BODY_OFFSET +
              ROOT_COUNT * (ROOT_ROW_H + ROOT_GAP) - ROOT_GAP <= NAV_BAR_TOP,
              "Settings categories must fit above the navigation bar");

static constexpr int WIFI_ACTION_OFFSET = 2 * (ROW_H + GAP);
static int WIFI_ACTION_W() { return landscape() ? 214 : 118; }
static int WIFI_WPS_X() { return CONTENT_X + WIFI_ACTION_W() + GAP; }
static int WIFI_SAVED_X() { return WIFI_WPS_X() + WIFI_ACTION_W() + GAP; }
static int WIFI_SAVED_W() { return viewWidth() - CONTENT_X - WIFI_SAVED_X(); }
static constexpr int WIFI_PANEL_HEADER_H = 38;
static constexpr int WIFI_MESSAGE_H = 38;
static constexpr int WIFI_NETWORK_H = 56;
static constexpr int WIFI_PAGE_BUTTON_W = 48;
static int WIFI_NEXT_X() { return viewWidth() - CONTENT_X - WIFI_PAGE_BUTTON_W - GAP; }
static int WIFI_PREV_X() { return WIFI_NEXT_X() - WIFI_PAGE_BUTTON_W - GAP; }
static int wifiActionY() { return viewBodyTop() + (landscape() ? ROW_H + GAP : WIFI_ACTION_OFFSET); }
static int wifiPanelY() { return wifiActionY() + ROW_H + GAP; }

static size_t wifiNetworksPerPage() {
    return (viewBottom() - wifiPanelY() - WIFI_PANEL_HEADER_H - WIFI_MESSAGE_H) / WIFI_NETWORK_H;
}

static RowRect standardRow(int index) {
    RowRect row;
    row.column(index);
    row.y = viewBodyTop() + (landscape() ? 0 : index * (ROW_H + GAP));
    return row;
}

static RowRect rootRow(int index) {
    RowRect r;
    r.column(index / 5);
    r.h = landscape() ? 56 : ROOT_ROW_H;
    r.y = viewBodyTop() + (landscape() ? index % 5 : index) * (r.h + ROOT_GAP);
    return r;
}

static const RowDef SYSTEM_ROWS[] = {
    {RowKind::Slider, "Brightness"},     // 0
    {RowKind::Slider, "Volume"},         // 1
#if MONOMESH_HAS_LORA
    {RowKind::Toggle, "LED notifications"}, // 2
#else
    {RowKind::Action, "Refresh screen"},
#endif
    {RowKind::Toggle, "Map dark theme"}, // 3
    {RowKind::Value, "Buzzer mode"},     // 4
    {RowKind::Value, "Clock face"},      // 5
    {RowKind::Value, "Power button"},    // 6
    {RowKind::Toggle, "Status bar"},    // 7
    {RowKind::Toggle, "Auto-rotate"},   // 8
    {RowKind::Toggle, "Bottom bar"},    // 9
    {RowKind::Toggle, "Hide with keyboard"} // 10, or drawer handle with bar off
};
static constexpr int SYSTEM_N = sizeof(SYSTEM_ROWS) / sizeof(SYSTEM_ROWS[0]);

static int systemRowCount() {
    return SYSTEM_N;
}

#if MONOMESH_HAS_LORA
static const RowDef RADIO_ROWS[] = {
    {RowKind::Value, "Region"},         // 0
    {RowKind::Value, "Preset"},         // 1
    {RowKind::Value, "Frequency slot"}, // 2
    {RowKind::Stepper, "TX power"},     // 3
    {RowKind::Stepper, "Hop limit"},    // 4
    {RowKind::Value, "Duty cycle"},     // 5
    {RowKind::Info, "Airtime 1h"}       // 6
};
static constexpr int RADIO_N = 7;

static inline int SLOT_BUTTON_Y() { return CONFIRM_Y() + 120; }
static constexpr int SLOT_BUTTON_W = 80;
static constexpr int SLOT_BUTTON_H = 48;
static constexpr int SLOT_STEPS[] = {-10, -1, 1, 10};
static constexpr int SLOT_STEP_COUNT = sizeof(SLOT_STEPS) / sizeof(SLOT_STEPS[0]);

static int slotButtonX(int i) {
    return CONFIRM_X() + 19 + i * (SLOT_BUTTON_W + 14);
}

static const RowDef CHANNEL_ROWS[] = {
    {RowKind::Value, "Channel Ch0"},   // 0
    {RowKind::Value, "PSK key"},       // 1
    {RowKind::Info, "Local hash"},     // 2
    {RowKind::Info, "Learned hash"},   // 3
    {RowKind::Toggle, "DM PKI (OFF: LEGACY)"},          // 4
    {RowKind::Value, "Node role"},     // 5
    {RowKind::Action, "Regenerate keys + ID"}, // 6
    {RowKind::Value, "Secondary channels"} // 7
};
static constexpr int CHANNEL_N = 8;

static const RowDef NODE_ROWS[] = {
    {RowKind::Value, "Long name"},     // 0
    {RowKind::Value, "Short name"},    // 1
    {RowKind::Info, "Node ID"},        // 2
    {RowKind::Info, "PKI fingerprint"},// 3
    {RowKind::Info, "Key status"}      // 4
};
static constexpr int NODE_N = 5;

static const RowDef MESH_ROWS[] = {
    {RowKind::Value, "NodeInfo interval"},  // 0
    {RowKind::Value, "Telemetry interval"}, // 1
    {RowKind::Value, "Position interval"},  // 2
    {RowKind::Value, "Neighbor interval"},  // 3
    {RowKind::Value, "Rebroadcast"},        // 4
    {RowKind::Toggle, "Mesh time sync"},    // 5
    {RowKind::Action, "Broadcast NodeInfo now"} // 6
};
static constexpr int MESH_N = 7;
#endif

static const RowDef DATETIME_ROWS[] = {
    {RowKind::Stepper, "Timezone"},  // 0
    {RowKind::Value, "Set time"},    // 1
    {RowKind::Value, "Set date"},    // 2
    {RowKind::Info, "RTC status"}    // 3
};
static constexpr int DATETIME_N = 4;

static const RowDef STORAGE_ROWS[] = {
    {RowKind::SdCard, "SD card"},           // 0
#if MONOMESH_HAS_LORA
    {RowKind::Action, "Save all to SD & NVS"}, // 1
    {RowKind::Action, "Clear chat history"},   // 2
    {RowKind::Action, "Clear discovered nodes"}, // 3
#else
    {RowKind::Action, "Save settings to NVS"},
#endif
    {RowKind::Action, "Refresh screen"},       // 4
    {RowKind::Value, "Firmware update"},       // 5
    {RowKind::Info, "Memory"},                 // 6
#if MONOMESH_HAS_LORA
    {RowKind::Info, "Radio counters"},         // 7
    {RowKind::Info, "Last RX / TX"},           // 8
    {RowKind::Info, "TX channel"}              // 9
#endif
};
static constexpr int STORAGE_N = sizeof(STORAGE_ROWS) / sizeof(STORAGE_ROWS[0]);
static constexpr int REFRESH_ROW = MONOMESH_HAS_LORA ? 4 : 2;
static constexpr int UPDATE_ROW = REFRESH_ROW + 1;
static constexpr int MEMORY_ROW = UPDATE_ROW + 1;

// The time/date pickers are shared with the alarm editor: geometry, drawing and hit-testing live in
// settings_widgets.h (SWSettings::TimePicker / DatePicker).

// ---------------------------------------------------------------- small helpers
#if MONOMESH_HAS_LORA
static void formatInterval(uint32_t sec, char* out, size_t cap) {
    if (sec == 0) {
        snprintf(out, cap, "OFF");
    } else if (sec % 3600 == 0) {
        snprintf(out, cap, "%uh", (unsigned)(sec / 3600));
    } else if (sec < 3600) {
        snprintf(out, cap, "%um", (unsigned)(sec / 60));
    } else {
        snprintf(out, cap, "%uh %um", (unsigned)(sec / 3600), (unsigned)((sec % 3600) / 60));
    }
}
#endif

static const char* powerModeLabel(uint8_t action) {
    switch (action) {
        case 0: return "POWER OFF";
        case 2: return "CLOCK";
#if MONOMESH_HAS_LORA
        case 3: return "CLOCK+RX";
#endif
        default: return "STANDBY";
    }
}

static const char* buzzerModeLabel(uint8_t mode) {
#if MONOMESH_HAS_LORA
    return (mode < NUM_BUZZER_MODES) ? BUZZER_LABELS[mode] : "ALL";
#else
    return BUZZER_LABELS[mode == uint8_t(BSP::BuzzerMode::Disabled)];
#endif
}

static const char* volumeLabel(uint8_t vol) {
    switch (vol) {
        case 0: return "MUTE";
        case 1: return "MIN";
        case 2: return "MED";
        default: return "MAX";
    }
}

// The stored frontlight can exceed 100 (hand-edited config.json recovered into NVS): setFrontlight
// clamps on write, but the getter returns the raw byte, so the slider would position its knob past
// the track. Clamp where the value enters the view.
static uint8_t clampedFrontlight() {
    const uint8_t fl = SettingsService::getInstance().getFrontlight();
    return fl > 100 ? 100 : fl;
}

// Clock face selection index, shared by the value row and the picker: 0 = portrait, 1 = landscape,
// 2 = portrait 180°, 3 = landscape 180°. The low bit is landscape, the high bit the 180° flip, so
// CLOCK_LABELS can stay indexed by it.
static int clockFaceIndex(const SettingsService& ms) {
    if (ms.getClockAuto()) return CLOCK_FACE_AUTO;
    return (ms.getClockLandscape() ? 1 : 0) | (ms.getClockFlip180() ? 2 : 0);
}

#if MONOMESH_HAS_LORA
static int dutyIndexFromValue(int pct) {
    for (int i = 0; i < NUM_DUTY; ++i) {
        if (DUTY_VALUES[i] == pct) return i;
    }
    return -1; // value not in the list (e.g. hand-edited config.json): no row highlighted
}
#endif

// ---------------------------------------------------------------- lifecycle
void ViewSettings::onEnter() {
    _keyRow = -1;
    _dragRow = -1;
    _sliderBrightness = clampedFrontlight();
    _sliderVolume = BSP::getInstance().getBuzzerVolume();
    _arrowHeld = 0;
    // A pending save is flushed when leaving the tab anyway; nothing to restore here.
}

void ViewSettings::onExit() {
    _devices.deleteSprite();
    if (_savePending) {
        _savePending = false;
        SettingsService::getInstance().saveConfig(false);
    }
    _dragRow = -1;
    _arrowHeld = 0;
    _modal = Modal::None;
}

void ViewSettings::markSavePending() {
    _savePending = true;
    _saveAtMs = millis() + 1000; // debounce: one NVS/SD write per burst of changes
}

void ViewSettings::noteInteraction() {
    _partialCount++;
    _lastInteractionMs = millis();
}

void ViewSettings::drawFocus(lgfx::LGFXBase& gfx) {
    if (_keyRow >= 0) {
        RowRect rows[20];
        int n = keyboardRows(rows);
        if (_keyRow < n) {
            auto r = rows[_keyRow];
            if ((_page == Page::Bluetooth || _page == Page::Wifi) && _keyRow >= 2 && _keyRow <= 4) {
                gfx.drawRoundRect(r.x + 3, r.y + 3, r.w - 6, r.h - 6, 4, TFT_BLACK);
            } else gfx.fillRoundRect(r.x - 10, r.y + 3, 6, r.h - 6, 3, TFT_BLACK);
        }
    }
}

// Drawing to the SSD1677 expands its dirty rectangle even for unchanged
// pixels. Compose off-screen and push only the changed bounds.
void ViewSettings::refreshConnectivity(bool partial) {
    auto& gfx = M5.Display;
    const int w = viewWidth(), top = viewTop(), h = viewBottom();
    const bool flush = partial;
    if (_devices.width() != w || _devices.height() != h) {
        _devices.deleteSprite();
        _devices.setPsram(true);
        _devices.setColorDepth(lgfx::grayscale_8bit);
        _devices.createSprite(w, h);
        _devices.setTextWrap(false);
        partial = false;
    }
    auto pixels = static_cast<uint8_t*>(_devices.getBuffer());
    auto before = partial && pixels ? static_cast<uint8_t*>(ps_malloc(w * h)) : nullptr;
    if (before) memcpy(before, pixels, w * h);
    lgfx::LGFXBase& canvas = pixels ? static_cast<lgfx::LGFXBase&>(_devices) : gfx;
    canvas.fillRect(0, top, w, h - top, TFT_WHITE);
    if (_page == Page::Wifi) drawWifi(canvas);
    else drawBluetooth(canvas);
    drawFocus(canvas);
    int x0 = 0, y0 = top, x1 = w - 1, y1 = h - 1;
    if (before) {
        x0 = w; y0 = h; x1 = y1 = -1;
        for (int y = top; y < h; ++y) {
            const auto old = before + w * y, line = pixels + w * y;
            if (!memcmp(old, line, w)) continue;
            int left = 0, right = w - 1;
            while (old[left] == line[left]) ++left;
            while (old[right] == line[right]) --right;
            x0 = std::min(x0, left);
            x1 = std::max(x1, right);
            y0 = std::min(y0, y);
            y1 = y;
        }
        free(before);
        if (x1 < x0) return;
    }
    const int width = x1 - x0 + 1, height = y1 - y0 + 1;
    if (pixels) {
        gfx.setClipRect(x0, y0, width, height);
        _devices.pushSprite(&gfx, 0, 0);
        gfx.clearClipRect();
    }
    if (flush) EPDDriver::getInstance().flushRect(x0, y0, width, height, false);
}

void ViewSettings::update() {
    const auto& connectivity = ConnectivityService::getInstance();
    if ((_page == Page::Wifi || _page == Page::Bluetooth) &&
        _connectivityRevision != connectivity.revision() && !UIEngine::getInstance().isKeyboardOpen()) {
        refreshConnectivity();
    }
    if (_page == Page::Firmware && _modal == Modal::None) updateFirmware();

    // Debounced persistence: sliders and steppers only touch RAM until the user stops.
    if (_savePending && (int32_t)(millis() - _saveAtMs) >= 0) {
        _savePending = false;
        SettingsService::getInstance().saveConfig(false);
    }

    // Arrow auto-repeat while the finger stays on a time/date arrow.
    if (_arrowHeld != 0) {
        if (!TouchManager::getInstance().isPressed()) {
            _arrowHeld = 0;
        } else if ((int32_t)(millis() - _arrowNextRepeatMs) >= 0) {
            if (stepArrow(_arrowHeld)) {
                if (_modal == Modal::Time) {
                    drawTimeModal(M5.Display, true);
                    EPDDriver::getInstance().flushRect(TimePicker::DIGITS_X(), TimePicker::DIGITS_Y(),
                                                       TimePicker::DIGITS_W, TimePicker::DIGITS_H);
                } else if (_modal == Modal::Date) {
                    drawDateModal(M5.Display, true);
                    EPDDriver::getInstance().flushRect(DatePicker::DIGITS_X(), DatePicker::DIGITS_Y(),
                                                       DatePicker::DIGITS_W, DatePicker::DIGITS_H);
                }
                noteInteraction();
            }
            _arrowNextRepeatMs = millis() + 120;
        }
    }

    // Ghosting control: after a burst of small partial updates and a moment of quiet, repaint the
    // content in the 4-level waveform (no flash, unlike a full clear). Skipped while the keyboard is
    // up: the overlay is drawn over the content and the pass would touch it for nothing.
    if (_partialCount >= 30 && _modal == Modal::None && !UIEngine::getInstance().isKeyboardOpen() &&
        !(_page == Page::Firmware && _otaStatus.state == OtaService::State::Installing) &&
        (millis() - _lastInteractionMs) > 1500) {
        _partialCount = 0;
        EPDDriver::getInstance().flushRectGrayscale(0, viewTop(), viewWidth(), viewHeight());
    }
}

bool ViewSettings::scrollPage(int8_t direction) {
#if MONOMESH_HAS_LORA
    if (_modal == Modal::Select && _selTarget == SelectTarget::Region) {
        const int pages = (RADIO_BAND_COUNT + 3) / 4;
        const int next = _regionPage + (direction > 0 ? 1 : -1);
        if (next >= 0 && next < pages) {
            _regionPage = next;
            drawPage(M5.Display);
            drawModal(M5.Display);
            flushContentGrayscale();
        }
        return true;
    }
#endif
    if (_modal != Modal::None || _dragRow >= 0 || _page == Page::Firmware) return false;
    if (direction == 0) return false;
    if (moveDevicePage(direction) || moveSystemPage(direction)) return true;
    const int last = (int)Page::Count - 1;
    int p = (int)_page;
    if (direction > 0) {
        if (p >= last) return true;
        ++p;
    } else {
        if (p <= 0) return true;
        --p;
    }
    const auto target = static_cast<Page>(p);
    const int systemPage = target == Page::System && direction < 0
        ? layoutPagedRows(SYSTEM_ROWS, systemRowCount(), 0) - 1 : 0;
    gotoPage(target, systemPage);
    return true;
}

// Nav bar: tapping SET while this view is on screen and a category is open goes back to the
// category list (same behaviour as the CHAT tab returning to the conversation list).
bool ViewSettings::resetToRoot() {
    if (_page == Page::Root) return false;
    gotoPage(Page::Root);
    return true;
}

// ---------------------------------------------------------------- navigation
bool ViewSettings::moveSystemPage(int direction) {
    if (_page != Page::System) return false;
    const int next = _systemPage + (direction > 0 ? 1 : -1);
    if (next < 0 || next >= layoutPagedRows(SYSTEM_ROWS, systemRowCount(), _systemPage)) return false;
    gotoPage(Page::System, next);
    return true;
}

void ViewSettings::gotoPage(Page page, int systemPage) {
    _keyRow = -1;
    if (page != Page::Wifi && page != Page::Bluetooth) _devices.deleteSprite();
    _page = page;
#if MONOMESH_HAS_LORA
    _clearChatResult = nullptr;
#endif
    if (page == Page::Wifi || page == Page::Bluetooth) _devicePage = 0;
    _modal = Modal::None;
    _dragRow = -1;
    _arrowHeld = 0;
    if (page == Page::System) {
        _systemPage = systemPage;
        _sliderBrightness = clampedFrontlight();
        _sliderVolume = BSP::getInstance().getBuzzerVolume();
    }
    // The engine paints the new page, including its initial keyboard focus.
    UIEngine::getInstance().requestFullRefresh();
    noteInteraction();
}

// Repaint the content area with the 4-level waveform: used when a modal closes (its card and black
// buttons would ghost under a 1-bit partial) without paying a full quality pass.
void ViewSettings::flushContentGrayscale() {
    EPDDriver::getInstance().flushRectGrayscale(0, viewTop(), viewWidth(), viewHeight());
}

void ViewSettings::flushRow(const RowRect& r) {
    EPDDriver::getInstance().flushRect(r.x, r.y, r.w, r.h);
}

void ViewSettings::redrawRow(int rowIndex) {
    if (rowIndex < 0) return;
    drawPage(M5.Display, rowIndex);
    // Look up the row rect (tables are static, so this is a cheap linear walk).
    RowRect rows[SYSTEM_N > MAX_ROWS ? SYSTEM_N : MAX_ROWS];
    int n = pageRows(rows);
    if (rowIndex < n && rows[rowIndex].h > 0) flushRow(rows[rowIndex]);
    noteInteraction();
}

// ---------------------------------------------------------------- draw
void ViewSettings::draw(M5GFX& gfx) {
    drawPage(gfx, -1);
    if (_modal != Modal::None) drawModal(gfx);
}

void ViewSettings::drawPage(M5GFX& gfx, int onlyRow) {
    if (onlyRow < 0) {
        // Clear header + content before painting a whole page. Without this the previous page's rows
        // stayed in the framebuffer wherever the new page has no card (the gaps between rows, below
        // the last one...), and the two screens showed through each other as two overlapping layers.
        gfx.fillRect(0, viewTop(), viewWidth(), viewHeight(), TFT_WHITE);
    }
    switch (_page) {
        case Page::Root: drawRoot(gfx, onlyRow); break;
        case Page::System: drawSystem(gfx, onlyRow); break;
#if MONOMESH_HAS_LORA
        case Page::Radio: drawRadio(gfx, onlyRow); break;
        case Page::Channels: drawChannels(gfx, onlyRow); break;
        case Page::Node: drawNode(gfx, onlyRow); break;
        case Page::Mesh: drawMesh(gfx, onlyRow); break;
#endif
        case Page::DateTime: drawDateTime(gfx, onlyRow); break;
        case Page::Storage: drawStorage(gfx, onlyRow); break;
        case Page::Wifi:
        case Page::Bluetooth: refreshConnectivity(false); break;
        case Page::Firmware: drawFirmware(gfx); break;
        default: break;
    }
    if (_page != Page::Wifi && _page != Page::Bluetooth) drawFocus(gfx);
    if (onlyRow < 0 && SettingsService::getInstance().settingsSaveFailed()) {
        gfx.setTextSize(1);
        gfx.setTextColor(TFT_BLACK, TFT_WHITE);
        gfx.setTextDatum(textdatum_t::middle_right);
        gfx.drawString("SETTINGS SAVE FAILED", CONTENT_X + CONTENT_W, viewTop() + VIEW_HEADER_HEIGHT / 2);
    }
}

void ViewSettings::drawRoot(M5GFX& gfx, int onlyRow) {
    if (onlyRow < 0) header(gfx, "SETTINGS");

#if MONOMESH_HAS_LORA
    const RootIcon icons[] = {RootIcon::System, RootIcon::Radio, RootIcon::Channels, RootIcon::Node,
                               RootIcon::Mesh, RootIcon::Clock, RootIcon::Storage};
#else
    const RootIcon icons[] = {RootIcon::System, RootIcon::Clock, RootIcon::Storage};
#endif

    for (int i = 0; i < ROOT_COUNT; ++i) {
        if (onlyRow >= 0 && onlyRow != i) continue;
        const RowRect r = rootRow(i);
        const int y = r.y;
        card(gfx, r.x, y, r.w, r.h);
        const int cy = y + r.h / 2;
        if (i == int(Page::Wifi) - 1) {
            drawWifiIcon(gfx, r.x + 38, cy, TFT_BLACK);
        } else if (i == int(Page::Bluetooth) - 1) {
            drawBluetoothIcon(gfx, r.x + 38, cy, TFT_BLACK);
        } else {
            rootIcon(gfx, icons[i], r.x + 38, cy, TFT_BLACK, TFT_WHITE);
        }

        // No subtitle any more: the category label alone, uppercase and a touch larger, centred in
        // the shorter card.
        gfx.setTextColor(TFT_BLACK, TFT_WHITE);
        gfx.setTextDatum(textdatum_t::middle_left);
        gfx.setTextSize(2.5f);
        gfx.drawString(ROOT_LABELS[i], r.x + 78, y + r.h / 2);
        chevron(gfx, r.x + r.w - 22, y + r.h / 2);
    }
}

static const char* wifiPanelMessage(const ConnectivityService& connectivity) {
    const auto state = connectivity.wifiState();
    using State = ConnectivityService::WifiState;
    switch (state) {
        case State::Off: return "";
        case State::Idle: return connectivity.networks().empty() ? "Tap Scan to find networks" : "";
        case State::Scanning: return "Scanning...";
        case State::NoNetworks: return "No networks found";
        case State::ScanFailed: return "Scan failed";
        case State::Connecting: return "Connecting...";
        case State::Connected: return "Connected";
        case State::InvalidPassword: return "Invalid password length or key";
        case State::ConnectionFailed: return "Connection failed";
        case State::Wps: return "Press WPS on your router";
        case State::WpsFailed: return "WPS failed";
        case State::Unavailable: return "Wi-Fi error";
    }
    return "";
}

static void formatSsid(const char* ssid, char* label, size_t size) {
    sanitizeDisplayText(ssid, label, size);
    for (char* c = label; *c; ++c) {
        if (*c == '\n') *c = ' ';
    }
}

static int wifiFirstNetworkY(const ConnectivityService& connectivity) {
    return wifiPanelY() + WIFI_PANEL_HEADER_H + (wifiPanelMessage(connectivity)[0] ? WIFI_MESSAGE_H : 0);
}

int ViewSettings::pageRows(RowRect* rows) const {
    int n = 0;
    switch (_page) {
        case Page::System:
            layoutPagedRows(SYSTEM_ROWS, systemRowCount(), _systemPage, rows);
            n = systemRowCount();
            break;
#if MONOMESH_HAS_LORA
        case Page::Radio: n = layoutRows(RADIO_ROWS, RADIO_N, rows); break;
        case Page::Channels: n = layoutRows(CHANNEL_ROWS, CHANNEL_N, rows); break;
        case Page::Node: n = layoutRows(NODE_ROWS, NODE_N, rows); break;
        case Page::Mesh: n = layoutRows(MESH_ROWS, MESH_N, rows); break;
#endif
        case Page::DateTime: n = layoutRows(DATETIME_ROWS, DATETIME_N, rows); break;
        case Page::Storage: n = layoutRows(STORAGE_ROWS, STORAGE_N, rows); break;
        default: break;
    }
    return n;
}

int ViewSettings::keyboardRows(RowRect* rows) const {
    if (_page == Page::Root) {
        for (int i = 0; i < ROOT_COUNT; ++i) {
            rows[i] = rootRow(i);
        }
        return ROOT_COUNT;
    }
    if (_page == Page::Wifi || _page == Page::Bluetooth) {
        auto& service = ConnectivityService::getInstance();
        bool wifi = _page == Page::Wifi;
        rows[0] = standardRow(0);
        rows[1] = standardRow(1);
        if (!(wifi ? service.wifiEnabled() : service.bluetoothEnabled())) return wifi ? 2 : 1;
        for (int i = 2; i < 5; ++i) {
            rows[i].y = wifiActionY();
            rows[i].x = i == 2 ? CONTENT_X : i == 3 ? WIFI_WPS_X() : WIFI_SAVED_X();
            rows[i].w = i == 4 ? WIFI_SAVED_W() : WIFI_ACTION_W();
        }
        int count = wifi ? int(service.networks().size()) : Bluetooth::panel().count;
        int y = wifi ? wifiFirstNetworkY(service) : wifiPanelY() + WIFI_PANEL_HEADER_H + WIFI_MESSAGE_H;
        int size = int(wifiNetworksPerPage());
        int visible = std::max(0, std::min(size, count - int(_devicePage) * size));
        for (int i = 0; i < visible; ++i) {
            rows[5 + i].y = y + i * WIFI_NETWORK_H;
            rows[5 + i].h = WIFI_NETWORK_H;
        }
        return 5 + visible;
    }
    int n = pageRows(rows), visible = 0;
    for (int i = 0; i < n; ++i) if (rows[i].h) rows[visible++] = rows[i];
    return visible;
}

static bool wifiCanCancel(const ConnectivityService& connectivity) {
    using State = ConnectivityService::WifiState;
    const auto state = connectivity.wifiState();
    return state == State::Connecting || state == State::Wps;
}

static void radioButton(lgfx::LGFXBase& gfx, int x, int w, const char* label, bool enabled) {
    const int actionY = wifiActionY();

    card(gfx, x, actionY, w, ROW_H);
    gfx.setTextColor(enabled ? TFT_BLACK : TFT_DARKGRAY, TFT_WHITE);
    gfx.setTextSize(2);
    gfx.setTextDatum(textdatum_t::middle_center);
    gfx.drawString(label, x + w / 2, actionY + ROW_H / 2);
}

static void devicePanel(lgfx::LGFXBase& gfx, const char* label, size_t index, size_t pages, int bottom) {
    const int panelY = wifiPanelY();
    const int headerCenter = panelY + WIFI_PANEL_HEADER_H / 2;
    headerBackground(gfx, panelY, WIFI_PANEL_HEADER_H, CONTENT_X, (viewWidth() - 2 * CONTENT_X));
    gfx.drawRect(CONTENT_X, panelY, (viewWidth() - 2 * CONTENT_X), bottom - panelY, TFT_BLACK);
    gfx.drawFastHLine(CONTENT_X, panelY + WIFI_PANEL_HEADER_H - 1, (viewWidth() - 2 * CONTENT_X), TFT_BLACK);
    gfx.setTextColor(TFT_BLACK);
    gfx.setTextSize(2);
    gfx.setTextDatum(textdatum_t::middle_left);
    if (pages <= 1) {
        gfx.drawString(label, CONTENT_X + 16, headerCenter);
    } else {
        char title[32];
        snprintf(title, sizeof(title), "%s %u/%u", label, unsigned(index + 1), unsigned(pages));
        gfx.drawString(title, CONTENT_X + 16, headerCenter);
        gfx.setTextDatum(textdatum_t::middle_center);
        for (int x : {WIFI_PREV_X(), WIFI_NEXT_X()}) {
            const bool previous = x == WIFI_PREV_X();
            const bool available = previous ? index > 0 : index + 1 < pages;
            card(gfx, x, panelY + 4, WIFI_PAGE_BUTTON_W, WIFI_PANEL_HEADER_H - 8);
            gfx.setTextColor(available ? TFT_BLACK : TFT_DARKGRAY, TFT_WHITE);
            gfx.drawString(previous ? "<" : ">", x + WIFI_PAGE_BUTTON_W / 2, headerCenter);
        }
    }

}

void ViewSettings::drawWifi(lgfx::LGFXBase& gfx) {
    const auto& connectivity = ConnectivityService::getInstance();
    _connectivityRevision = connectivity.revision();
    header(gfx, "WI-FI");
    toggleRow(gfx, standardRow(0), "Wi-Fi", connectivity.wifiEnabled());
    toggleRow(gfx, standardRow(1), "Auto-reconnect", connectivity.autoReconnect());

    const char* message = wifiPanelMessage(connectivity);
    if (!connectivity.wifiEnabled()) {
        if (message[0]) {
            gfx.setTextSize(2);
            gfx.setTextColor(TFT_BLACK);
            gfx.setTextDatum(textdatum_t::middle_left);
            gfx.drawString(message, CONTENT_X + 16, wifiActionY() + ROW_H / 2);
        }
        return;
    }

    const bool ready = !connectivity.busy();
    const bool connected = connectivity.wifiConnected();
    const bool canCancel = wifiCanCancel(connectivity);
    radioButton(gfx, CONTENT_X, WIFI_ACTION_W(), "SCAN", ready);
    radioButton(gfx, WIFI_WPS_X(), WIFI_ACTION_W(), "WPS", ready);
    radioButton(gfx, WIFI_SAVED_X(), WIFI_SAVED_W(),
               canCancel ? "CANCEL" : connected ? "DISCONNECT" : "SAVED NETWORK",
               canCancel || (ready && (connected || connectivity.hasSavedNetwork())));

    const auto& networks = connectivity.networks();
    const size_t pageSize = wifiNetworksPerPage();
    const size_t pages = (networks.size() + pageSize - 1) / pageSize;
    if (_devicePage >= pages) _devicePage = 0;
    const size_t first = _devicePage * pageSize;
    const size_t count = std::min(pageSize, networks.size() - first);
    const int firstY = wifiFirstNetworkY(connectivity);
    const int right = CONTENT_X + (viewWidth() - 2 * CONTENT_X) - 1;
    const int bottom = firstY + count * WIFI_NETWORK_H;
    devicePanel(gfx, "NETWORKS", _devicePage, pages, bottom);
    if (message[0]) {
        char connection[58];
        if (connectivity.wifiState() == ConnectivityService::WifiState::Connected) {
            char ssid[40];
            formatSsid(connectivity.connectedSsid(), ssid, sizeof(ssid));
            snprintf(connection, sizeof(connection), "Connected to %s", ssid);
            message = connection;
        }
        gfx.setTextColor(TFT_BLACK);
        gfx.setTextDatum(textdatum_t::middle_left);
        gfx.setTextSize(2);
        if (gfx.textWidth(message) > (viewWidth() - 2 * CONTENT_X) - 32) gfx.setTextSize(1.5f);
        gfx.drawString(message, CONTENT_X + 16, firstY - WIFI_MESSAGE_H / 2);
    }

    for (size_t i = 0; i < count; ++i) {
        const auto& network = networks[first + i];
        const int rowY = firstY + i * WIFI_NETWORK_H;
        const int cy = rowY + WIFI_NETWORK_H / 2;
        const bool current = connectivity.isConnectedTo(network);
        char ssid[40];
        formatSsid(network.ssid.c_str(), ssid, sizeof(ssid));
        char detail[24];
        snprintf(detail, sizeof(detail), "%s %ld dBm",
                 network.secured ? "PSK" : "Open", (long)network.rssi);

        if (i > 0 || message[0]) gfx.drawFastHLine(CONTENT_X + 1, rowY, (viewWidth() - 2 * CONTENT_X) - 2, TFT_BLACK);
        gfx.setTextSize(2);
        gfx.setTextColor(TFT_BLACK, TFT_WHITE);
        gfx.setTextDatum(textdatum_t::middle_left);
        if (gfx.textWidth(ssid) > 232) gfx.setTextSize(1);
        gfx.drawString(ssid, CONTENT_X + 16, cy);
        gfx.setTextSize(2);
        gfx.setTextDatum(textdatum_t::middle_right);
        gfx.drawString(current ? "Connected" : network.supported ? detail : "Unsupported", right - 39, cy);
        if (ready && network.supported && !current) chevron(gfx, right - 21, cy);
    }
}

void ViewSettings::drawBluetooth(lgfx::LGFXBase& gfx) {
    const auto& connectivity = ConnectivityService::getInstance();
    _connectivityRevision = connectivity.revision();
    header(gfx, "BLUETOOTH");
    toggleRow(gfx, standardRow(0), "Bluetooth LE", connectivity.bluetoothEnabled());
    if (connectivity.bluetoothFailed()) {
        infoRow(gfx, standardRow(1), "Status", "Bluetooth error");
        return;
    }
    if (!connectivity.bluetoothEnabled()) return;
    const auto panel = Bluetooth::panel();
    toggleRow(gfx, standardRow(1), "Auto-reconnect", panel.automatic);
    if (panel.comparing) {
        char code[32];
        snprintf(code, sizeof(code), "Compare code   %06lu", (unsigned long)panel.number);
        infoRow(gfx, standardRow(0), "BLE", code);
        radioButton(gfx, CONTENT_X, WIFI_ACTION_W(), "REJECT", true);
        radioButton(gfx, WIFI_SAVED_X(), WIFI_SAVED_W(), "MATCH", true);
        return;
    }
    const bool ready = !panel.busy && !panel.connected;
    radioButton(gfx, CONTENT_X, WIFI_ACTION_W(), "SCAN", ready);
    radioButton(gfx, WIFI_WPS_X(), WIFI_ACTION_W(), "FORGET", panel.saved && !panel.busy);
    radioButton(gfx, WIFI_SAVED_X(), WIFI_SAVED_W(),
                panel.connected ? "DISCONNECT" : panel.busy ? "CANCEL" : panel.repair ? "PAIR AGAIN" : "RECONNECT",
                panel.busy || panel.saved);

    const size_t pageSize = wifiNetworksPerPage();
    const size_t pages = (panel.count + pageSize - 1) / pageSize;
    if (_devicePage >= pages) _devicePage = 0;
    const size_t first = _devicePage * pageSize;
    const size_t count = std::min(pageSize, panel.count - first);
    const int firstY = wifiPanelY() + WIFI_PANEL_HEADER_H + WIFI_MESSAGE_H;
    const int right = CONTENT_X + (viewWidth() - 2 * CONTENT_X) - 1;
    devicePanel(gfx, "DEVICES", _devicePage, pages, firstY + count * WIFI_NETWORK_H);
    char message[80];
    snprintf(message, sizeof(message), "%s %s", panel.status,
             (panel.connected || (panel.busy && !panel.scanning)) ? panel.peer : "");
    gfx.setTextColor(TFT_BLACK);
    gfx.setTextSize(2);
    gfx.setTextDatum(textdatum_t::middle_left);
    if (gfx.textWidth(message) > (viewWidth() - 2 * CONTENT_X) - 32) gfx.setTextSize(1.5f);
    gfx.drawString(message, CONTENT_X + 16, firstY - WIFI_MESSAGE_H / 2);
    for (size_t i = 0; i < count; ++i) {
        const auto& row = panel.rows[first + i];
        const int y = firstY + i * WIFI_NETWORK_H;
        const int cy = y + WIFI_NETWORK_H / 2;
        gfx.drawFastHLine(CONTENT_X + 1, y, (viewWidth() - 2 * CONTENT_X) - 2, TFT_BLACK);
        int x = CONTENT_X + 16;
        if (row.keyboard) {
            gfx.drawRoundRect(x, cy - 11, 34, 22, 3, TFT_BLACK);
            for (int j = 0; j < 5; ++j)
                for (int k = 0; k < 2; ++k)
                    gfx.fillRect(x + 4 + j * 6, cy - 7 + k * 5, 3, 3, TFT_BLACK);
            gfx.fillRect(x + 8, cy + 4, 18, 3, TFT_BLACK);
            x += 44;
        }
        char address[18], signal[20];
        row.addressText(address);
        snprintf(signal, sizeof(signal), "%d dBm", row.rssi);
        const char* name = row.name[0] ? row.name : address;
        const char* detail = row.connected ? "Connected" : row.saved ? "Saved" :
                             row.connectable ? signal : "Beacon";
        gfx.setTextColor(row.connectable ? TFT_BLACK : TFT_DARKGRAY, TFT_WHITE);
        gfx.setTextSize(2);
        gfx.setTextDatum(textdatum_t::middle_right);
        gfx.drawString(detail, right - 39, cy);
        const int available = right - 50 - x - gfx.textWidth(detail);
        gfx.setTextDatum(textdatum_t::middle_left);
        if (gfx.textWidth(name) > available) gfx.setTextSize(1.5f);
        if (gfx.textWidth(name) > available) gfx.setTextSize(1);
        gfx.drawString(name, x, cy);
        if (ready && row.connectable) chevron(gfx, right - 21, cy);
    }
}

void ViewSettings::drawSystem(M5GFX& gfx, int onlyRow) {
    SettingsService& ms = SettingsService::getInstance();
    RowRect r[SYSTEM_N];
    const int pages = layoutPagedRows(SYSTEM_ROWS, systemRowCount(), _systemPage, r);
    if (_systemPage >= pages) {
        _systemPage = pages - 1;
        layoutPagedRows(SYSTEM_ROWS, systemRowCount(), _systemPage, r);
    }
    if (onlyRow < 0) {
        header(gfx, "SYSTEM");
        drawPageNumber(gfx, _systemPage + 1, pages);
    }
    // While not dragging, follow the live values: the quick menu can change brightness/volume with
    // this page on screen.
    if (_dragRow < 0) {
        _sliderBrightness = clampedFrontlight();
        _sliderVolume = BSP::getInstance().getBuzzerVolume();
    }

    if (r[0].h > 0 && (onlyRow < 0 || onlyRow == 0)) {
        char v[16];
        snprintf(v, sizeof(v), "%u%%", (unsigned)_sliderBrightness);
        sliderRow(gfx, r[0], SYSTEM_ROWS[0].label, v, _sliderBrightness / 5, 20, false);
    }
    if (r[1].h > 0 && (onlyRow < 0 || onlyRow == 1)) {
        sliderRow(gfx, r[1], SYSTEM_ROWS[1].label, volumeLabel(_sliderVolume), _sliderVolume, 3, true);
    }
    if (r[2].h > 0 && (onlyRow < 0 || onlyRow == 2)) {
#if MONOMESH_HAS_LORA
        toggleRow(gfx, r[2], SYSTEM_ROWS[2].label, BSP::getInstance().getLedNotifications());
#else
        actionRow(gfx, r[2], SYSTEM_ROWS[2].label);
#endif
    }
    if (r[3].h > 0 && (onlyRow < 0 || onlyRow == 3)) {
        toggleRow(gfx, r[3], SYSTEM_ROWS[3].label, ms.getMapDarkTheme());
    }
    if (r[4].h > 0 && (onlyRow < 0 || onlyRow == 4)) {
        valueRow(gfx, r[4], SYSTEM_ROWS[4].label, buzzerModeLabel((uint8_t)BSP::getInstance().getBuzzerMode()));
    }
    if (r[5].h > 0 && (onlyRow < 0 || onlyRow == 5)) {
        valueRow(gfx, r[5], SYSTEM_ROWS[5].label, CLOCK_LABELS[clockFaceIndex(ms)]);
    }
    if (r[6].h > 0 && (onlyRow < 0 || onlyRow == 6)) {
        valueRow(gfx, r[6], SYSTEM_ROWS[6].label, powerModeLabel(ms.getPowerBtnAction()));
    }
    if (r[7].h > 0 && (onlyRow < 0 || onlyRow == 7)) {
        toggleRow(gfx, r[7], SYSTEM_ROWS[7].label, ms.showStatusBar());
    }
    if (r[8].h && (onlyRow < 0 || onlyRow == 8)) {
        toggleRow(gfx, r[8], SYSTEM_ROWS[8].label, ms.autoRotate());
    }
    if (r[9].h > 0 && (onlyRow < 0 || onlyRow == 9))
        toggleRow(gfx, r[9], SYSTEM_ROWS[9].label, ms.showNavBar());
    if (r[10].h > 0 && (onlyRow < 0 || onlyRow == 10)) {
        auto child = r[10];
        const int cy = child.y + child.h / 2;
        gfx.drawFastVLine(child.x + 12, child.y - GAP, GAP + child.h / 2, TFT_BLACK);
        gfx.drawFastHLine(child.x + 12, cy, 15, TFT_BLACK);
        gfx.fillCircle(child.x + 26, cy, 2, TFT_BLACK);
        child.x += 36;
        child.w -= 36;
        toggleRow(gfx, child, ms.showNavBar() ? SYSTEM_ROWS[10].label : "App drawer handle",
                  ms.showNavBar() ? ms.hideNavOnKey() : ms.showDrawerHandle());
    }
}

#if MONOMESH_HAS_LORA
void ViewSettings::drawRadio(M5GFX& gfx, int onlyRow) {
    MeshService& ms = MeshService::getInstance();
    if (onlyRow < 0) header(gfx, ms.radioStartFailed() ? "RADIO - SX1262 ERROR" : "RADIO");
    RowRect r[RADIO_N];
    layoutRows(RADIO_ROWS, RADIO_N, r);

    if (onlyRow < 0 || onlyRow == 0) {
        const RadioBand* band = radioBand(ms.getRadioRegion());
        valueRow(gfx, r[0], RADIO_ROWS[0].label, band ? band->name : "Select region");
    }
    if (onlyRow < 0 || onlyRow == 1) {
        valueRow(gfx, r[1], RADIO_ROWS[1].label, ms.getPresetName(ms.getModemPreset()));
    }
    if (onlyRow < 0 || onlyRow == 2) {
        char v[32];
        const unsigned slot = ms.getFrequencySlot();
        const int precision = modemParameters(ms.getModemPreset()).bandwidthKHz == 125 ? 4 : 3;
        if (!ms.isRadioFrequencyValid()) {
            snprintf(v, sizeof(v), "SELECT VALID SLOT");
        } else if (slot > 0) {
            snprintf(v, sizeof(v), "%u / %.*f MHz", slot, precision, (double)ms.getFrequency());
        } else {
            snprintf(v, sizeof(v), "%.*f MHz", precision, (double)ms.getFrequency());
        }
        valueRow(gfx, r[2], RADIO_ROWS[2].label, v);
    }
    if (onlyRow < 0 || onlyRow == 3) {
        char v[16];
        snprintf(v, sizeof(v), "%d dBm", (int)ms.getTxPower());
        stepperRow(gfx, r[3], RADIO_ROWS[3].label, v,
                   ms.getTxPower() > TX_POWERS[0], ms.getTxPower() < TX_POWERS[NUM_TX_POWERS - 1]);
    }
    if (onlyRow < 0 || onlyRow == 4) {
        char v[16];
        snprintf(v, sizeof(v), "%u hop", (unsigned)ms.getHopLimit());
        stepperRow(gfx, r[4], RADIO_ROWS[4].label, v, ms.getHopLimit() > 1, ms.getHopLimit() < 7);
    }
    if (onlyRow < 0 || onlyRow == 5) {
        char v[32];
        const uint8_t pct = ms.getDutyCyclePct();
        if (pct == 0) {
            snprintf(v, sizeof(v), "REGION %u%%", (unsigned)ms.getRegionDutyCyclePct());
        } else if (pct >= 100) {
            snprintf(v, sizeof(v), "REGION %u%%", (unsigned)ms.getEffectiveDutyCyclePct());
        } else {
            snprintf(v, sizeof(v), "%u%%", (unsigned)ms.getEffectiveDutyCyclePct());
        }
        valueRow(gfx, r[5], RADIO_ROWS[5].label, v);
    }
    if (onlyRow < 0 || onlyRow == 6) {
        char v[48];
        const uint8_t limit = ms.getEffectiveDutyCyclePct();
        if (limit == 0 || limit >= 100) {
            snprintf(v, sizeof(v), "%.2f%% (no limit)", (double)ms.getHourlyAirtimePct());
        } else if (ms.isTxLimited()) {
            snprintf(v, sizeof(v), "%.2f%% / %u%%  LIMIT", (double)ms.getHourlyAirtimePct(), (unsigned)limit);
        } else {
            snprintf(v, sizeof(v), "%.2f%% / %u%%", (double)ms.getHourlyAirtimePct(), (unsigned)limit);
        }
        infoRow(gfx, r[6], RADIO_ROWS[6].label, v);
    }
}

void ViewSettings::drawChannels(M5GFX& gfx, int onlyRow) {
    MeshService& ms = MeshService::getInstance();
    if (onlyRow < 0) header(gfx, "CHANNELS");
    RowRect r[CHANNEL_N];
    layoutRows(CHANNEL_ROWS, CHANNEL_N, r);

    if (onlyRow < 0 || onlyRow == 0) {
        char v[20];
        sanitizeDisplayText(ms.getPrimaryChannelName(), v, sizeof(v));
        valueRow(gfx, r[0], CHANNEL_ROWS[0].label, v[0] ? v : "-");
    }
    if (onlyRow < 0 || onlyRow == 1) {
        char v[32];
        if (ms.isPrimaryChannelDefaultPsk()) {
            snprintf(v, sizeof(v), "DEFAULT (%u B)", (unsigned)ms.getPrimaryChannelPskLen());
        } else if (ms.getPrimaryChannelPskLen() == 0) {
            snprintf(v, sizeof(v), "NONE (clear)");
        } else {
            snprintf(v, sizeof(v), "CUSTOM (%u B)", (unsigned)ms.getPrimaryChannelPskLen());
        }
        valueRow(gfx, r[1], CHANNEL_ROWS[1].label, v);
    }
    if (onlyRow < 0 || onlyRow == 2) {
        char v[64];
        if (ms.isLocalChannelHashConfirmed()) {
            snprintf(v, sizeof(v), "0x%02x  confirmed by !%08x", (unsigned)ms.getChannelHash(),
                     (unsigned)ms.getLocalHashConfirmedBy());
        } else {
            snprintf(v, sizeof(v), "0x%02x  never heard", (unsigned)ms.getChannelHash());
        }
        infoRow(gfx, r[2], CHANNEL_ROWS[2].label, v);
    }
    if (onlyRow < 0 || onlyRow == 3) {
        char v[48];
        if (ms.getLearnedHashHits() > 0) {
            snprintf(v, sizeof(v), "0x%02x  %u hits", (unsigned)ms.getLearnedChannelHash(),
                     (unsigned)ms.getLearnedHashHits());
        } else {
            snprintf(v, sizeof(v), "none");
        }
        infoRow(gfx, r[3], CHANNEL_ROWS[3].label, v);
    }
    if (onlyRow < 0 || onlyRow == 4) {
        toggleRow(gfx, r[4], CHANNEL_ROWS[4].label, ms.isPkiEnabled());
    }
    if (onlyRow < 0 || onlyRow == 5) {
        const uint8_t role = (uint8_t)ms.getNodeRole();
        valueRow(gfx, r[5], CHANNEL_ROWS[5].label, ROLE_LABELS[role <= 2 ? role : 0]);
    }
    if (onlyRow < 0 || onlyRow == 6) {
        actionRow(gfx, r[6], CHANNEL_ROWS[6].label);
    }
    if (onlyRow < 0 || onlyRow == 7) {
        char count[12];
        snprintf(count, sizeof(count), "%u / 7", (unsigned)ms.getSecondaryChannels().size());
        valueRow(gfx, r[7], CHANNEL_ROWS[7].label, count);
    }
}

void ViewSettings::drawNode(M5GFX& gfx, int onlyRow) {
    MeshService& ms = MeshService::getInstance();
    if (onlyRow < 0) header(gfx, "NODE");
    RowRect r[NODE_N];
    layoutRows(NODE_ROWS, NODE_N, r);

    if (onlyRow < 0 || onlyRow == 0) {
        // Long/short name and channel name can be recovered from config.json or typed on the
        // keyboard: sanitize them before drawing (control bytes, broken UTF-8).
        char v[40];
        sanitizeDisplayText(ms.getLocalLongName(), v, sizeof(v));
        valueRow(gfx, r[0], NODE_ROWS[0].label, v[0] ? v : "-");
    }
    if (onlyRow < 0 || onlyRow == 1) {
        char v[16];
        sanitizeDisplayText(ms.getLocalShortName(), v, sizeof(v));
        valueRow(gfx, r[1], NODE_ROWS[1].label, v[0] ? v : "-");
    }
    if (onlyRow < 0 || onlyRow == 2) infoRow(gfx, r[2], NODE_ROWS[2].label, ms.getLocalIdStr());
    if (onlyRow < 0 || onlyRow == 3) {
        char v[32];
        snprintf(v, sizeof(v), "0x%08x", (unsigned)ms.getPkiKeyFingerprint());
        infoRow(gfx, r[3], NODE_ROWS[3].label, v);
    }
    if (onlyRow < 0 || onlyRow == 4) {
        const char* st = ms.hasPkiKeys() ? (ms.isPkiEnabled() ? "ACTIVE" : "DISABLED") : "ABSENT";
        infoRow(gfx, r[4], NODE_ROWS[4].label, st);
    }
}

void ViewSettings::drawMesh(M5GFX& gfx, int onlyRow) {
    MeshService& ms = MeshService::getInstance();
    if (onlyRow < 0) header(gfx, "MESH");
    RowRect r[MESH_N];
    layoutRows(MESH_ROWS, MESH_N, r);
    char v[32];

    if (onlyRow < 0 || onlyRow == 0) {
        formatInterval(ms.getNodeInfoIntervalSec(), v, sizeof(v));
        valueRow(gfx, r[0], MESH_ROWS[0].label, v);
    }
    if (onlyRow < 0 || onlyRow == 1) {
        formatInterval(ms.getTelemetryIntervalSec(), v, sizeof(v));
        valueRow(gfx, r[1], MESH_ROWS[1].label, v);
    }
    if (onlyRow < 0 || onlyRow == 2) {
        formatInterval(ms.getPositionIntervalSec(), v, sizeof(v));
        valueRow(gfx, r[2], MESH_ROWS[2].label, v);
    }
    if (onlyRow < 0 || onlyRow == 3) {
        formatInterval(ms.getNeighborInfoIntervalSec(), v, sizeof(v));
        valueRow(gfx, r[3], MESH_ROWS[3].label, v);
    }
    if (onlyRow < 0 || onlyRow == 4) {
        const int m = (int)ms.getRebroadcastMode();
        valueRow(gfx, r[4], MESH_ROWS[4].label, RBC_LABELS[(m >= 0 && m <= 2) ? m : 0]);
    }
    if (onlyRow < 0 || onlyRow == 5) {
        toggleRow(gfx, r[5], MESH_ROWS[5].label, ms.getMeshTimeSync());
    }
    if (onlyRow < 0 || onlyRow == 6) actionRow(gfx, r[6], MESH_ROWS[6].label);
}

#endif
void ViewSettings::drawDateTime(M5GFX& gfx, int onlyRow) {
    SettingsService& ms = SettingsService::getInstance();
    if (onlyRow < 0) header(gfx, "DATE & TIME");
    RowRect r[DATETIME_N];
    layoutRows(DATETIME_ROWS, DATETIME_N, r);

    if (onlyRow < 0 || onlyRow == 0) {
        char v[16];
        snprintf(v, sizeof(v), "UTC%+d", (int)ms.getTimezoneOffset());
        stepperRow(gfx, r[0], DATETIME_ROWS[0].label, v,
                   ms.getTimezoneOffset() > -12, ms.getTimezoneOffset() < 14);
    }
    int hh = 0, mm = 0, ss = 0, yy = 0, mo = 0, dd = 0;
    BSP::getInstance().getLocalDateTime(yy, mo, dd, hh, mm, ss);
    const bool rtcValid = BSP::getInstance().isRtcValid();
    if (onlyRow < 0 || onlyRow == 1) {
        char v[16];
        if (rtcValid) snprintf(v, sizeof(v), "%02d:%02d", hh, mm);
        else snprintf(v, sizeof(v), "--:--");
        valueRow(gfx, r[1], DATETIME_ROWS[1].label, v);
    }
    if (onlyRow < 0 || onlyRow == 2) {
        char v[16];
        if (rtcValid) snprintf(v, sizeof(v), "%02d/%02d/%04d", dd, mo, yy);
        else snprintf(v, sizeof(v), "not set");
        valueRow(gfx, r[2], DATETIME_ROWS[2].label, v);
    }
    if (onlyRow < 0 || onlyRow == 3) {
        infoRow(gfx, r[3], DATETIME_ROWS[3].label, rtcValid ? "VALID" : "NOT SET");
    }
}

void ViewSettings::drawStorage(M5GFX& gfx, int onlyRow) {
#if MONOMESH_HAS_LORA
    MeshService& ms = MeshService::getInstance();
#endif
    if (onlyRow < 0) header(gfx, "STORAGE & INFO");
    RowRect r[STORAGE_N];
    layoutRows(STORAGE_ROWS, STORAGE_N, r);

    if (onlyRow < 0 || onlyRow == 0) {
        char v[40];
        float frac = 0.0f;
        const bool mounted = StorageManager::getInstance().isSdMounted();
        if (mounted) {
            const uint64_t total = StorageManager::getInstance().getSdTotalBytes();
            const uint64_t freeB = StorageManager::getInstance().getSdFreeBytes();
            const uint64_t used = (total >= freeB) ? (total - freeB) : 0;
            frac = (total > 0) ? (float)((double)used / (double)total) : 0.0f;
            snprintf(v, sizeof(v), "%.1f / %.1f GB", (double)used / (1024.0 * 1024.0 * 1024.0),
                     (double)total / (1024.0 * 1024.0 * 1024.0));
        } else {
            snprintf(v, sizeof(v), "NOT MOUNTED");
        }
        sdCardRow(gfx, r[0], v, frac, mounted);
    }
    if (onlyRow < 0 || onlyRow == 1) actionRow(gfx, r[1], STORAGE_ROWS[1].label);
#if MONOMESH_HAS_LORA
    if (onlyRow < 0 || onlyRow == 2)
        actionRow(gfx, r[2], _clearChatResult ? _clearChatResult : STORAGE_ROWS[2].label);
    if (onlyRow < 0 || onlyRow == 3) actionRow(gfx, r[3], STORAGE_ROWS[3].label);
#endif
    if (onlyRow < 0 || onlyRow == REFRESH_ROW) actionRow(gfx, r[REFRESH_ROW], STORAGE_ROWS[REFRESH_ROW].label);
    if (onlyRow < 0 || onlyRow == UPDATE_ROW) {
        char v[48];
        const uint32_t up = millis() / 1000;
        snprintf(v, sizeof(v), "v%s  |  up %luh %02lum", MONOMESH_VERSION, (unsigned long)(up / 3600),
                 (unsigned long)((up % 3600) / 60));
        valueRow(gfx, r[UPDATE_ROW], STORAGE_ROWS[UPDATE_ROW].label, v);
    }
    if (onlyRow < 0 || onlyRow == MEMORY_ROW) {
        char v[48];
        snprintf(v, sizeof(v), "heap %u KB  |  PSRAM %u KB",
                 (unsigned)(ESP.getFreeHeap() / 1024), (unsigned)(ESP.getFreePsram() / 1024));
        infoRow(gfx, r[MEMORY_ROW], STORAGE_ROWS[MEMORY_ROW].label, v);
    }
#if MONOMESH_HAS_LORA
    if (onlyRow < 0 || onlyRow == 7) {
        char v[64];
        snprintf(v, sizeof(v), "RX %u  OK %u  KO %u  TX %u", (unsigned)ms.getRxTotal(),
                 (unsigned)ms.getRxDecoded(), (unsigned)ms.getRxUndecodable(), (unsigned)ms.getTxTotal());
        infoRow(gfx, r[7], STORAGE_ROWS[7].label, v);
    }
    if (onlyRow < 0 || onlyRow == 8) {
        char v[64];
        char rx[24];
        if (ms.getLastRxMillis() == 0) {
            snprintf(rx, sizeof(rx), "none");
        } else {
            snprintf(rx, sizeof(rx), "%us", (unsigned)((millis() - ms.getLastRxMillis()) / 1000));
        }
        char tx[24];
        if (ms.getLastTxMillis() == 0) {
            snprintf(tx, sizeof(tx), "none");
        } else {
            snprintf(tx, sizeof(tx), "%us", (unsigned)((millis() - ms.getLastTxMillis()) / 1000));
        }
        snprintf(v, sizeof(v), "RX %s  |  TX %s  |  relays %u", rx, tx, (unsigned)ms.getOpaqueRelayCount());
        infoRow(gfx, r[8], STORAGE_ROWS[8].label, v);
    }
    if (onlyRow < 0 || onlyRow == 9) {
        char v[48];
        snprintf(v, sizeof(v), "0x%02x %s", (unsigned)ms.getTxChannelHash(),
                 ms.isTxChannelAdapted() ? "(adapted)" : "(local)");
        infoRow(gfx, r[9], STORAGE_ROWS[9].label, v);
    }
#endif
}

namespace {
using OtaState = OtaService::State;
struct FirmwareLayout {
    static constexpr int inset = 20;
    static constexpr int height = 206;
    const int installedW = landscape() ? 304 : viewWidth() - 2 * CONTENT_X;
    const int installedH = landscape() ? height : 124;
    const int x = landscape() ? CONTENT_X + installedW + 16 : CONTENT_X;
    const int y = viewBodyTop() + (landscape() ? 0 : installedH + 12);
    const int w = viewWidth() - CONTENT_X - x;
    const int actionX = x + inset;
    const int actionY = y + height - ROW_H - inset;
    const int actionW = w - 2 * inset;
};

bool firmwareActionVisible(OtaState state) {
    return state == OtaState::Idle || state == OtaState::UpToDate ||
           state == OtaState::Available || state == OtaState::Installed || state == OtaState::Error;
}

void drawFirmwareProgress(M5GFX& gfx, uint8_t progress) {
    const FirmwareLayout r;
    const int cy = r.actionY + ROW_H / 2;
    const int barW = r.actionW - 88;
    gfx.fillRect(r.actionX, r.actionY, r.actionW, ROW_H, TFT_WHITE);
    gfx.drawRect(r.actionX, cy - 10, barW, 20, TFT_BLACK);
    if (progress)
        gfx.fillRect(r.actionX + 3, cy - 7, (barW - 6) * progress / 100, 14, TFT_BLACK);
    char percent[8];
    snprintf(percent, sizeof(percent), "%u%%", unsigned(progress));
    gfx.setTextSize(3);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextDatum(textdatum_t::middle_right);
    gfx.drawString(percent, r.actionX + r.actionW, cy);
}
} // namespace

void ViewSettings::drawFirmware(M5GFX& gfx) {
    _otaStatus = OtaService::getInstance().status();
    header(gfx, "FIRMWARE UPDATE");
    const FirmwareLayout r;
    const int y = viewBodyTop();
    const int cx = CONTENT_X + r.installedW / 2;
    const int cy = y + r.installedH / 2;
    card(gfx, CONTENT_X, y, r.installedW, r.installedH);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextDatum(textdatum_t::middle_center);
    gfx.setTextSize(2);
    gfx.drawString("Installed version", cx, cy - 26);
    gfx.setTextSize(4);
    char version[24];
    snprintf(version, sizeof(version), "v%s", MONOMESH_VERSION);
    if (gfx.textWidth(version) > r.installedW - 32) gfx.setTextSize(2);
    gfx.drawString(version, cx, cy + 18);
    drawFirmwareCard(gfx, _otaStatus);
}

void ViewSettings::drawFirmwareCard(M5GFX& gfx, const OtaService::Status& status) {
    const FirmwareLayout r;
    card(gfx, r.x, r.y, r.w, r.height);
    const char* heading = "Firmware update";
    const char* detail = status.message;
    const char* action = "Check again";
    char release[32];
    switch (status.state) {
        case OtaState::Idle:
            heading = "Check for updates";
            detail = "Requires a Wi-Fi connection.";
            action = "Check now";
            break;
        case OtaState::Checking:
            heading = "Checking for updates";
            detail = "Contacting the update server...";
            break;
        case OtaState::Available:
            snprintf(release, sizeof(release), "New version  v%s", status.version);
            heading = release;
            if (strcmp(detail, "Update available") == 0) detail = "The device will restart.";
            action = "Install update";
            break;
        case OtaState::Installing:
            heading = status.message;
            detail = "Keep the device powered on.";
            break;
        case OtaState::UpToDate:
            heading = "Up to date";
            detail = "No newer version available.";
            break;
        case OtaState::Error:
            heading = "Update failed";
            action = "Try again";
            break;
        case OtaState::Installed:
            heading = "Update installed";
            detail = "New firmware verified.";
            break;
        default:
            heading = status.message;
            detail = "Keep the device powered on.";
            break;
    }
    const bool interactive = firmwareActionVisible(status.state);
    const int center = r.y + (interactive || status.state == OtaState::Installing ? 65 : r.height / 2);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextDatum(textdatum_t::middle_left);
    gfx.setTextSize(3);
    if (gfx.textWidth(heading) > r.actionW) gfx.setTextSize(2);
    gfx.drawString(heading, r.actionX, center - 18);
    gfx.setTextSize(2);
    gfx.drawString(detail, r.actionX, center + 22);
    if (interactive) {
        card(gfx, r.actionX, r.actionY, r.actionW, ROW_H, TFT_BLACK);
        gfx.setTextColor(TFT_WHITE, TFT_BLACK);
        gfx.setTextDatum(textdatum_t::middle_center);
        gfx.setTextSize(2.5f);
        gfx.drawString(action, r.actionX + r.actionW / 2, r.actionY + ROW_H / 2);
        gfx.setTextSize(2);
    } else if (status.state == OtaState::Installing) {
        drawFirmwareProgress(gfx, status.progress);
    }
}

void ViewSettings::updateFirmware() {
    const auto status = OtaService::getInstance().status();
    if (status.revision == _otaStatus.revision) return;
    const FirmwareLayout r;
    auto& epd = EPDDriver::getInstance();
    if (status.state == OtaState::Installing && _otaStatus.state == status.state &&
        strcmp(status.message, _otaStatus.message) == 0) {
        if (status.progress != _otaStatus.progress) {
            drawFirmwareProgress(M5.Display, status.progress);
            epd.flushRect(r.actionX, r.actionY, r.actionW, ROW_H, false);
        }
    } else {
        drawFirmwareCard(M5.Display, status);
        epd.flushRect(r.x, r.y, r.w, r.height, false);
    }
    _otaStatus = status;
}

// ---------------------------------------------------------------- modals (draw)
void ViewSettings::drawModal(M5GFX& gfx) {
    switch (_modal) {
        case Modal::Select: {
            const char* labels[8];
            const int start = _selTarget == SelectTarget::Region ? _regionPage * 4 : 0;
            const int count = _selTarget == SelectTarget::Region ? std::min(4, _selCount - start) : _selCount;
            for (int i = 0; i < count; ++i) labels[i] = _selLabels[start + i];
            selectModal(gfx, _selTitle, labels, count, _selIndex - start);
            if (_selTarget == SelectTarget::Region && _selCount > 4) {
                char pages[16];
                snprintf(pages, sizeof(pages), "[%d/%d]", _regionPage + 1, (_selCount + 3) / 4);
                gfx.setTextSize(1);
                gfx.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
                gfx.setTextDatum(textdatum_t::middle_right);
                gfx.drawString(pages, SEL_X() + SEL_W - 14, SEL_TOP() + 21);
            }
            break;
        }
        case Modal::Time: drawTimeModal(gfx, false); break;
        case Modal::Date: drawDateModal(gfx, false); break;
        case Modal::Confirm: confirmModal(gfx, _confirmTitle, _confirmMsg); break;
#if MONOMESH_HAS_LORA
        case Modal::FrequencySlot: drawSlotPicker(gfx, false); break;
        case Modal::SecondaryList:
        case Modal::SecondaryEdit: drawSecondaryModal(gfx); break;
#endif
        default: break;
    }
}

#if MONOMESH_HAS_LORA
void ViewSettings::drawSlotPicker(M5GFX& gfx, bool valueOnly) {
    const MeshService& ms = MeshService::getInstance();
    const auto region = ms.getRadioRegion();
    const auto preset = ms.getModemPreset();
    const unsigned last = frequencySlotCount(region, preset);
    if (!valueOnly) {
        confirmModal(gfx, "FREQUENCY SLOT", "");
        for (int i = 0; i < SLOT_STEP_COUNT; ++i) {
            const int x = slotButtonX(i);
            card(gfx, x, SLOT_BUTTON_Y(), SLOT_BUTTON_W, SLOT_BUTTON_H, TFT_LIGHTGRAY);
            char text[8];
            snprintf(text, sizeof(text), "%+d", SLOT_STEPS[i]);
            gfx.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
            gfx.setTextDatum(textdatum_t::middle_center);
            gfx.setTextSize(2);
            gfx.drawString(text, x + SLOT_BUTTON_W / 2, SLOT_BUTTON_Y() + SLOT_BUTTON_H / 2);
        }
    }
    char text[32];
    const int precision = modemParameters(preset).bandwidthKHz == 125 ? 4 : 3;
    const double frequency = frequencyForSlot(region, preset, _slotDraft);
    snprintf(text, sizeof(text), "%u / %u   %.*f MHz", (unsigned)_slotDraft, last, precision, frequency);
    gfx.fillRect(CONFIRM_X() + 12, CONFIRM_Y() + 54, CONFIRM_W - 24, 50, TFT_WHITE);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextDatum(textdatum_t::middle_center);
    gfx.setTextSize(2);
    gfx.drawString(text, CONFIRM_X() + CONFIRM_W / 2, CONFIRM_Y() + 80);
}

#endif
void ViewSettings::drawTimeModal(M5GFX& gfx, bool digitsOnly) {
    TimePicker::draw(gfx, _timeH, _timeM, digitsOnly);
}

void ViewSettings::drawDateModal(M5GFX& gfx, bool digitsOnly) {
    DatePicker::draw(gfx, _dateY, _dateM, _dateD, digitsOnly);
}

// ---------------------------------------------------------------- modal logic
void ViewSettings::openSelect(SelectTarget target) {
    auto& ms = SettingsService::getInstance();
#if MONOMESH_HAS_LORA
    auto& radio = MeshService::getInstance();
#endif
    _selTarget = target;
    _selCount = 0;
    _selIndex = 0;
    switch (target) {
        case SelectTarget::BuzzerMode:
            _selTitle = "BUZZER MODE";
            for (int i = 0; i < NUM_BUZZER_MODES; ++i) _selLabels[i] = BUZZER_LABELS[i];
            _selCount = NUM_BUZZER_MODES;
#if MONOMESH_HAS_LORA
            _selIndex = (int)BSP::getInstance().getBuzzerMode();
#else
            _selIndex = BSP::getInstance().getBuzzerMode() == BSP::BuzzerMode::Disabled;
#endif
            break;
        case SelectTarget::ClockFace:
            _selTitle = "CLOCK FACE";
            for (int i = 0; i < NUM_CLOCK_FACES; ++i) _selLabels[i] = CLOCK_LABELS[i];
            _selCount = NUM_CLOCK_FACES;
            _selIndex = clockFaceIndex(ms);
            break;
        case SelectTarget::PowerButton:
            _selTitle = "POWER BUTTON";
            _selCount = sizeof(POWER_BTN_LABELS) / sizeof(POWER_BTN_LABELS[0]);
            for (int i = 0; i < _selCount; ++i) _selLabels[i] = POWER_BTN_LABELS[i];
            _selIndex = ms.getPowerBtnAction();
            break;
#if MONOMESH_HAS_LORA
        case SelectTarget::Region:
            _selTitle = "REGION";
            _selCount = RADIO_BAND_COUNT;
            _selIndex = -1;
            for (int i = 0; i < RADIO_BAND_COUNT; ++i) {
                const auto& band = RADIO_BANDS[i];
                const uint16_t slot = nearestFrequencySlot(band.region, radio.getModemPreset(), band.legacyKHz / 1000.0f);
                snprintf(_regionLabels[i], sizeof(_regionLabels[i]), "%s  %.3f MHz", band.name,
                         (double)frequencyForSlot(band.region, radio.getModemPreset(), slot));
                _selLabels[i] = _regionLabels[i];
                if (RADIO_BANDS[i].region == radio.getRadioRegion()) _selIndex = i;
            }
            _regionPage = _selIndex < 0 ? 0 : _selIndex / 4;
            break;
        case SelectTarget::Preset:
            _selTitle = "MODEM PRESET";
            for (int i = 0; i < NUM_PRESETS; ++i) _selLabels[i] = PRESET_LABELS[i];
            _selCount = NUM_PRESETS;
            _selIndex = (int)radio.getModemPreset();
            break;
        case SelectTarget::DutyCycle:
            _selTitle = "DUTY CYCLE";
            for (int i = 0; i < NUM_DUTY; ++i) _selLabels[i] = DUTY_LABELS[i];
            _selCount = NUM_DUTY;
            _selIndex = dutyIndexFromValue(radio.getDutyCyclePct());
            break;
        case SelectTarget::Role:
            _selTitle = "NODE ROLE";
            for (int i = 0; i < 3; ++i) _selLabels[i] = ROLE_LABELS[i];
            _selCount = 3;
            _selIndex = (int)radio.getNodeRole() <= 2 ? (int)radio.getNodeRole() : 0;
            break;
        case SelectTarget::NodeInfoInt:
            _selTitle = "NODEINFO INTERVAL";
            for (int i = 0; i < NUM_NI; ++i) _selLabels[i] = NI_LABELS[i];
            _selCount = NUM_NI;
            _selIndex = -1;
            for (int i = 0; i < NUM_NI; ++i) if (NI_VALUES[i] == radio.getNodeInfoIntervalSec()) _selIndex = i;
            break;
        case SelectTarget::TelemetryInt:
            _selTitle = "TELEMETRY INTERVAL";
            for (int i = 0; i < NUM_TEL; ++i) _selLabels[i] = TEL_LABELS[i];
            _selCount = NUM_TEL;
            _selIndex = -1;
            for (int i = 0; i < NUM_TEL; ++i) if (TEL_VALUES[i] == radio.getTelemetryIntervalSec()) _selIndex = i;
            break;
        case SelectTarget::PositionInt:
            _selTitle = "POSITION INTERVAL";
            for (int i = 0; i < NUM_POS; ++i) _selLabels[i] = POS_LABELS[i];
            _selCount = NUM_POS;
            _selIndex = -1;
            for (int i = 0; i < NUM_POS; ++i) if (POS_VALUES[i] == radio.getPositionIntervalSec()) _selIndex = i;
            break;
        case SelectTarget::NeighborInt:
            _selTitle = "NEIGHBOR INTERVAL";
            for (int i = 0; i < NUM_NB; ++i) _selLabels[i] = NB_LABELS[i];
            _selCount = NUM_NB;
            _selIndex = -1;
            for (int i = 0; i < NUM_NB; ++i) if (NB_VALUES[i] == radio.getNeighborInfoIntervalSec()) _selIndex = i;
            break;
        case SelectTarget::Rebroadcast:
            _selTitle = "REBROADCAST";
            for (int i = 0; i < 3; ++i) _selLabels[i] = RBC_LABELS[i];
            _selCount = 3;
            _selIndex = (int)radio.getRebroadcastMode() <= 2 ? (int)radio.getRebroadcastMode() : 0;
            break;
#endif
        default:
            return;
    }
    _modal = Modal::Select;
    drawModal(M5.Display);
    EPDDriver::getInstance().flushRect(SEL_X(), SEL_TOP(), SEL_W, selHeight(_selTarget == SelectTarget::Region ? std::min(4, _selCount - _regionPage * 4) : _selCount));
    noteInteraction();
}

void ViewSettings::applySelect(int option) {
    auto& ms = SettingsService::getInstance();
#if MONOMESH_HAS_LORA
    auto& radio = MeshService::getInstance();
#endif
    if (option >= 0 && option < _selCount) _selIndex = option;
    // Never index the value tables with -1: a select opened on a stored value that is not in the
    // list (hand-edited config.json) leaves _selIndex at -1 until an option is tapped.
    if (_selIndex < 0) _selIndex = 0;
    if (_selIndex >= _selCount) _selIndex = _selCount - 1;
    switch (_selTarget) {
        case SelectTarget::BuzzerMode:
#if MONOMESH_HAS_LORA
            BSP::getInstance().setBuzzerMode((BSP::BuzzerMode)_selIndex);
#else
            BSP::getInstance().setBuzzerMode(_selIndex ? BSP::BuzzerMode::Disabled : BSP::BuzzerMode::All);
#endif
            break;
        case SelectTarget::ClockFace:
            ms.setClockAuto(_selIndex == CLOCK_FACE_AUTO);
            if (!ms.getClockAuto()) {
                ms.setClockLandscape((_selIndex & 1) != 0);
                ms.setClockFlip180((_selIndex & 2) != 0);
            }
            break;
        case SelectTarget::PowerButton:
            ms.setPowerBtnAction((uint8_t)_selIndex);
            break;
#if MONOMESH_HAS_LORA
        case SelectTarget::Region:
            radio.setRadioRegion(RADIO_BANDS[_selIndex].region);
            break;
        case SelectTarget::Preset:
            radio.setModemPreset((ModemPreset)_selIndex);
            break;
        case SelectTarget::DutyCycle:
            radio.setDutyCyclePct((uint8_t)DUTY_VALUES[_selIndex]);
            break;
        case SelectTarget::Role:
            radio.setNodeRoleAndPersist((NodeRole)_selIndex);
            break;
        case SelectTarget::NodeInfoInt:
            radio.setNodeInfoIntervalSec(NI_VALUES[_selIndex]);
            break;
        case SelectTarget::TelemetryInt:
            radio.setTelemetryIntervalSec(TEL_VALUES[_selIndex]);
            break;
        case SelectTarget::PositionInt:
            radio.setPositionIntervalSec(POS_VALUES[_selIndex]);
            break;
        case SelectTarget::NeighborInt:
            radio.setNeighborInfoIntervalSec(NB_VALUES[_selIndex]);
            break;
        case SelectTarget::Rebroadcast:
            radio.setRebroadcastMode((RebroadcastMode)_selIndex);
            break;
#endif
        default:
            break;
    }
    markSavePending();
}

void ViewSettings::openConfirm(ConfirmTarget target) {
    _confirmTarget = target;
    switch (target) {
#if MONOMESH_HAS_LORA
        case ConfirmTarget::RestoreSecondary:
            _confirmTitle = "RESTORE FROM SD";
            _confirmMsg = "Replace secondary channels\nwith the SD backup?";
            break;
        case ConfirmTarget::RemoveSecondary:
            _confirmTitle = "REMOVE CHANNEL";
            _confirmMsg = "Remove this secondary channel?";
            break;
        case ConfirmTarget::Regenerate:
            _confirmTitle = "REGENERATE KEYS + ID";
            _confirmMsg = "New keys and a new node ID.\nPeers will see a new node.";
            break;
        case ConfirmTarget::ClearChat:
            _confirmTitle = "CLEAR CHAT";
            _clearChatGeneration = StorageManager::getInstance().getSdMountGeneration();
            _confirmMsg = StorageManager::getInstance().isSdMounted()
                ? "Delete local and SD chat?\nThis cannot be undone."
                : "Delete local chat only?\nNo SD card will be erased.";
            break;
        case ConfirmTarget::ClearNodes:
            _confirmTitle = "CLEAR NODES";
            _confirmMsg = "Forget every discovered node?\nKeys and names are lost.";
            break;
#endif
        case ConfirmTarget::InstallFirmware:
            _confirmTitle = "INSTALL FIRMWARE";
            _confirmMsg = "Install this update?\nThe device will restart.";
            break;
        default:
            return;
    }
    _modal = Modal::Confirm;
    drawModal(M5.Display);
    EPDDriver::getInstance().flushRect(CONFIRM_X(), CONFIRM_Y(), CONFIRM_W, CONFIRM_H);
    noteInteraction();
}

void ViewSettings::applyConfirm() {
#if MONOMESH_HAS_LORA
    MeshService& ms = MeshService::getInstance();
#endif
    const ConfirmTarget target = _confirmTarget;
    _modal = Modal::None;
    _confirmTarget = ConfirmTarget::None;
    switch (target) {
#if MONOMESH_HAS_LORA
        case ConfirmTarget::RestoreSecondary:
            _secondaryError = ms.restoreSecondaryChannels() ? nullptr : "SD BACKUP UNAVAILABLE";
            _modal = Modal::SecondaryList;
            UIEngine::getInstance().requestFullRefresh();
            break;
        case ConfirmTarget::RemoveSecondary:
            ms.removeSecondaryChannel(_secondaryIndex);
            _modal = Modal::SecondaryList;
            UIEngine::getInstance().requestFullRefresh();
            break;
        case ConfirmTarget::Regenerate:
            ms.regenerateIdentity(true);
            break;
        case ConfirmTarget::ClearChat:
            // A card can be inserted or swapped while the modal is open.
            if (StorageManager::getInstance().getSdMountGeneration() != _clearChatGeneration)
                _clearChatResult = "SD changed - tap to retry";
            else
                _clearChatResult = ms.clearChatHistory() ? nullptr : "Clear incomplete - retry";
            break;
        case ConfirmTarget::ClearNodes:
            ms.clearDiscoveredNodes();
            break;
#endif
        case ConfirmTarget::InstallFirmware:
            OtaService::getInstance().install();
            break;
        default:
            break;
    }
    // The modal is gone: repaint the page underneath it and refresh the status bar.
    drawPage(M5.Display);
    flushContentGrayscale();
    UIEngine::getInstance().requestStatusBarRedraw();
    noteInteraction();
}

bool ViewSettings::stepArrow(uint8_t button) {
    if (_modal == Modal::Time) return TimePicker::step(_timeH, _timeM, button);
    if (_modal == Modal::Date) return DatePicker::step(_dateY, _dateM, _dateD, button);
    return false;
}

// ---------------------------------------------------------------- touch
void ViewSettings::onKey(Keyboard::Key key) {
    auto& ui = UIEngine::getInstance();
    const bool enter = key.code == 40 || key.code == 88;
    if (key.code == 41) {
        if (hasModal()) {
            _modal = Modal::None;
            _arrowHeld = 0;
            ui.requestFullRefresh();
        } else resetToRoot();
        return;
    }
    if (_modal == Modal::Select) {
        if (key.code == 81 || key.code == 82) {
            const int old = _selIndex, page = _regionPage;
            _selIndex = std::max(0, std::min(_selCount - 1, _selIndex + (key.code == 81 ? 1 : -1)));
            if (old == _selIndex) return;
            const bool region = _selTarget == SelectTarget::Region;
            if (region) _regionPage = _selIndex / 4;
            if (region && page != _regionPage) {
                M5.Display.setClipRect(SEL_X(), SEL_TOP(), SEL_W, selHeight(4));
                drawPage(M5.Display);
            } else clipSelection(region && old >= 0 ? old % 4 : old, region ? _selIndex % 4 : _selIndex);
            drawModal(M5.Display);
            M5.Display.clearClipRect();
            if (region && page != _regionPage)
                EPDDriver::getInstance().flushRect(SEL_X(), SEL_TOP(), SEL_W, selHeight(4), false);
            else flushSelection(region && old >= 0 ? old % 4 : old, region ? _selIndex % 4 : _selIndex);
        } else if (enter && _selIndex >= 0)
            handleModalTouch(keyboardClick(SEL_X() + SEL_W / 2, selRowY(_selTarget == SelectTarget::Region ? _selIndex % 4 : _selIndex) + SEL_ROW_H() / 2));
        return;
    }
    if (_modal == Modal::Time || _modal == Modal::Date) {
        if (enter) {
            if (_modal == Modal::Time) handleModalTouch(keyboardClick(TimePicker::OK_X() + 10, TimePicker::BTN_Y() + 10));
            else handleModalTouch(keyboardClick(DatePicker::OK_X() + 10, DatePicker::BTN_Y() + 10));
        } else if (key.code >= 79 && key.code <= 82) {
            int button = key.code == 82 ? 1 : key.code == 81 ? 2 : key.code == 79 ? 3 : 4;
            if (key.shift() && button > 2 && _modal == Modal::Date) button += 2;
            if (stepArrow(button)) {
                if (_modal == Modal::Time) {
                    TimePicker::draw(M5.Display, _timeH, _timeM, true);
                    EPDDriver::getInstance().flushRect(TimePicker::DIGITS_X(), TimePicker::DIGITS_Y(),
                                                       TimePicker::DIGITS_W, TimePicker::DIGITS_H, false);
                } else {
                    DatePicker::draw(M5.Display, _dateY, _dateM, _dateD, true);
                    EPDDriver::getInstance().flushRect(DatePicker::DIGITS_X(), DatePicker::DIGITS_Y(),
                                                       DatePicker::DIGITS_W, DatePicker::DIGITS_H, false);
                }
            }
        }
        return;
    }
    if (hasModal()) return;
    if (_page == Page::Firmware) {
        const FirmwareLayout r;
        if (enter && !key.repeated && !key.mods)
            handleFirmwareTouch(keyboardClick(r.actionX + r.actionW / 2, r.actionY + ROW_H / 2));
        return;
    }
    RowRect rows[20];
    const int count = keyboardRows(rows);
    const bool devices = _page == Page::Wifi || _page == Page::Bluetooth;
    if (_keyRow >= count) _keyRow = count - 1;
    const int old = _keyRow;
    if (count && ((key.code == 81 && old == count - 1) ||
                  (key.code == 82 && old == (devices && _devicePage ? 5 : 0)))) {
        const int dir = key.code == 81 ? 1 : -1;
        if (moveSystemPage(dir) || moveDevicePage(dir)) {
            _keyRow = dir == 1 ? (devices ? 5 : 0) : keyboardRows(rows) - 1;
            // System schedules a page redraw, device pages render immediately.
            if (devices) refreshConnectivity();
            return;
        }
    }
    bool horizontal = false;
    if (count && (key.code == 79 || key.code == 80)) {
        const int from = std::max(0, old);
        const bool actions = devices && from >= 2 && from <= 4;
#if MONOMESH_HAS_LORA
        const bool stepper = (_page == Page::Radio && (from == 3 || from == 4)) ||
#else
        const bool stepper =
#endif
                             (_page == Page::DateTime && from == 0);
        if (actions || (landscape() && !(stepper && key.ctrl()) && _page != Page::System && (!devices || from < 2))) {
            int best = 100000;
            for (int i = 0; i < count; ++i) {
                if (devices && (actions ? (i < 2 || i > 4) : i >= 2)) continue;
                int dx = rows[i].x - rows[from].x;
                if (key.code == 79 ? dx <= 0 : dx >= 0) continue;
                int distance = abs(dx) + abs(rows[i].y - rows[from].y) * 10;
                if (distance < best) {
                    best = distance;
                    _keyRow = i;
                }
            }
            if (_keyRow == old) return;
            horizontal = true;
        }
    }
    if (horizontal || moveRow(key, count)) {
        if (devices) {
            if (old != _keyRow) refreshConnectivity();
        } else if (old != _keyRow) {
            for (int i : {old, _keyRow}) {
                if (i < 0 || i >= count) continue;
                auto r = rows[i];
                M5.Display.fillRect(r.x - 10, r.y, 6, r.h, TFT_WHITE);
                markRow(M5.Display, i, r.y, r.h, r.x - 10);
                EPDDriver::getInstance().flushRect(r.x - 10, r.y, 6, r.h, false);
            }
        }
        return;
    }
    if (key.code == 75 || key.code == 78) {
        _keyRow = -1;
        scrollPage(key.code == 75 ? -1 : 1);
        return;
    }
    if (!count) return;
    if (_keyRow < 0) _keyRow = 0;
    if (_keyRow >= count) return;
    auto r = rows[_keyRow];
    int x = r.x + r.w / 2;
    if (key.code == 79 || key.code == 80) {
        const int delta = key.code == 79 ? 1 : -1;
        if (_page == Page::System && _systemPage == 0 && _keyRow < 2) {
            if (_keyRow == 0) {
                _sliderBrightness = std::max(0, std::min(100, int(SettingsService::getInstance().getFrontlight()) + delta * 5));
                SettingsService::getInstance().setFrontlight(_sliderBrightness);
                BSP::getInstance().setFrontlight(_sliderBrightness);
            } else {
                _sliderVolume = std::max(0, std::min(3, int(_sliderVolume) + delta));
                BSP::getInstance().setBuzzerVolume(_sliderVolume);
            }
            SettingsService::getInstance().saveConfig(false);
            redrawRow(_keyRow);
            return;
        }
#if MONOMESH_HAS_LORA
        if (!(_page == Page::Radio && (_keyRow == 3 || _keyRow == 4)) &&
#else
        if (
#endif
            !(_page == Page::DateTime && _keyRow == 0)) return;
        x = (delta > 0 ? stepperPlusX(r) : stepperMinusX(r)) + 10;
    } else if (!enter && key.code != 44) return;
    handleTouch(keyboardClick(x, r.y + r.h / 2));
}

bool ViewSettings::handleTouch(const TouchEvent& ev) {
    // Modals consume everything while they are up.
    if (_modal != Modal::None) return handleModalTouch(ev);
    // A horizontal drag in the middle of the page must not navigate away.
    if (isEdgeBackSwipe(ev) && _page != Page::Root) {
        gotoPage(_page == Page::Firmware ? Page::Storage : Page::Root);
        return true;
    }
    switch (_page) {
        case Page::Root: return handleRootTouch(ev);
        case Page::System: return handleSystemTouch(ev);
#if MONOMESH_HAS_LORA
        case Page::Radio: return handleRadioTouch(ev);
        case Page::Channels: return handleChannelsTouch(ev);
        case Page::Node: return handleNodeTouch(ev);
        case Page::Mesh: return handleMeshTouch(ev);
#endif
        case Page::DateTime: return handleDateTimeTouch(ev);
        case Page::Storage: return handleStorageTouch(ev);
        case Page::Wifi: return handleWifiTouch(ev);
        case Page::Bluetooth: return handleBluetoothTouch(ev);
        case Page::Firmware: return handleFirmwareTouch(ev);
        default: return false;
    }
}

bool ViewSettings::handleRootTouch(const TouchEvent& ev) {
    // Click only: an Up is also emitted for slow/long presses whose finger may have drifted into a
    // different row, and opening the category under the release point would be a misfire.
    if (ev.type != TouchEventType::Click) return false;
    for (int i = 0; i < ROOT_COUNT; ++i) {
        if (inRow(ev, rootRow(i))) {
            gotoPage((Page)((int)Page::System + i));
            return true;
        }
    }
    return false;
}

bool ViewSettings::moveDevicePage(int direction) {
    if (_page != Page::Wifi && _page != Page::Bluetooth) return false;
    const size_t count = _page == Page::Bluetooth ? Bluetooth::panel().count : ConnectivityService::getInstance().networks().size();
    if (direction > 0 && (_devicePage + 1) * wifiNetworksPerPage() < count) {
        ++_devicePage;
    } else if (direction < 0 && _devicePage > 0) {
        --_devicePage;
    } else {
        return false;
    }
    drawPage(M5.Display);
    flushContentGrayscale();
    return true;
}

bool ViewSettings::handleWifiTouch(const TouchEvent& ev) {
    if (ev.type == TouchEventType::SwipeUp) return moveDevicePage(1);
    if (ev.type == TouchEventType::SwipeDown) return moveDevicePage(-1);
    if (ev.type != TouchEventType::Click) return false;
    auto& connectivity = ConnectivityService::getInstance();
    auto hit = [&](int index) {
        const auto row = standardRow(index);
        return inRow(ev, row);
    };
    if (hit(0)) {
        connectivity.setWifiEnabled(!connectivity.wifiRequested());
        return true;
    }
    if (hit(1)) {
        connectivity.setAutoReconnect(!connectivity.autoReconnect());
        return true;
    }
    if (!connectivity.wifiEnabled()) return false;
    if (inRect(ev, WIFI_SAVED_X(), wifiActionY(), WIFI_SAVED_W(), ROW_H)) {
        if (wifiCanCancel(connectivity) || (!connectivity.busy() && connectivity.wifiConnected())) {
            connectivity.disconnect();
        } else if (!connectivity.busy()) {
            connectivity.connectSaved();
        }
        return true;
    }
    if (inRect(ev, CONTENT_X, wifiActionY(), WIFI_ACTION_W(), ROW_H)) {
        if (!connectivity.busy()) {
            _devicePage = 0;
            connectivity.scan();
        }
        return true;
    }
    if (inRect(ev, WIFI_WPS_X(), wifiActionY(), WIFI_ACTION_W(), ROW_H)) {
        if (!connectivity.busy()) connectivity.startWps();
        return true;
    }
    if (inRect(ev, WIFI_PREV_X(), wifiPanelY(), WIFI_PAGE_BUTTON_W, WIFI_PANEL_HEADER_H)) {
        return moveDevicePage(-1);
    }
    if (inRect(ev, WIFI_NEXT_X(), wifiPanelY(), WIFI_PAGE_BUTTON_W, WIFI_PANEL_HEADER_H)) {
        return moveDevicePage(1);
    }
    if (connectivity.busy()) return false;

    const auto& networks = connectivity.networks();
    const size_t pageSize = wifiNetworksPerPage();
    const size_t first = _devicePage * pageSize;
    const int firstY = wifiFirstNetworkY(connectivity);
    for (size_t i = 0; i < pageSize && first + i < networks.size(); ++i) {
        if (!inRect(ev, CONTENT_X, firstY + i * WIFI_NETWORK_H, viewWidth() - 2 * CONTENT_X, WIFI_NETWORK_H)) continue;
        const auto& network = networks[first + i];
        if (!network.supported || connectivity.isConnectedTo(network)) return true;
        if (network.secured) {
            UIEngine::getInstance().openKeyboard("", [network](const std::string& password) {
                ConnectivityService::getInstance().connect(network, password);
            }, true);
        } else {
            connectivity.connect(network, "");
        }
        return true;
    }
    return false;
}

bool ViewSettings::handleBluetoothTouch(const TouchEvent& ev) {
    if (ev.type == TouchEventType::SwipeUp) return moveDevicePage(1);
    if (ev.type == TouchEventType::SwipeDown) return moveDevicePage(-1);
    if (ev.type != TouchEventType::Click) return false;
    auto& connectivity = ConnectivityService::getInstance();
    if (connectivity.bluetoothEnabled()) {
        const auto prompt = Bluetooth::panel();
        if (prompt.comparing) {
            if (_connectivityRevision == connectivity.revision()) {
                if (inRect(ev, CONTENT_X, wifiActionY(), WIFI_ACTION_W(), ROW_H))
                    Bluetooth::confirmPairing(prompt.number, false);
                if (inRect(ev, WIFI_SAVED_X(), wifiActionY(), WIFI_SAVED_W(), ROW_H))
                    Bluetooth::confirmPairing(prompt.number, true);
            }
            return true;
        }
    }
    if (inRow(ev, standardRow(0))) {
        connectivity.setBluetoothEnabled(!connectivity.bluetoothRequested());
        return true;
    }
    if (!connectivity.bluetoothEnabled() || _connectivityRevision != connectivity.revision()) return false;
    const auto panel = Bluetooth::panel();
    const bool ready = !panel.connected && !panel.busy;
    if (inRow(ev, standardRow(1))) {
        Bluetooth::setAutomatic(!panel.automatic);
    } else if (inRect(ev, CONTENT_X, wifiActionY(), WIFI_ACTION_W(), ROW_H)) {
        if (ready) {
            _devicePage = 0;
            Bluetooth::scan();
        }
    } else if (inRect(ev, WIFI_WPS_X(), wifiActionY(), WIFI_ACTION_W(), ROW_H)) {
        if (panel.saved && !panel.busy) Bluetooth::disconnect(true);
    } else if (inRect(ev, WIFI_SAVED_X(), wifiActionY(), WIFI_SAVED_W(), ROW_H)) {
        if (!ready) Bluetooth::disconnect(false);
        else if (panel.saved) Bluetooth::connect(panel.rows[0]);
    } else if (inRect(ev, WIFI_PREV_X(), wifiPanelY(), WIFI_PAGE_BUTTON_W, WIFI_PANEL_HEADER_H)) {
        return moveDevicePage(-1);
    } else if (inRect(ev, WIFI_NEXT_X(), wifiPanelY(), WIFI_PAGE_BUTTON_W, WIFI_PANEL_HEADER_H)) {
        return moveDevicePage(1);
    } else if (ready) {
        const int y = wifiPanelY() + WIFI_PANEL_HEADER_H + WIFI_MESSAGE_H;
        const size_t size = wifiNetworksPerPage();
        for (size_t i = 0; i < size && _devicePage * size + i < size_t(panel.count); ++i) {
            const auto& row = panel.rows[_devicePage * size + i];
            if (row.connectable && inRect(ev, CONTENT_X, y + i * WIFI_NETWORK_H, viewWidth() - 2 * CONTENT_X, WIFI_NETWORK_H))
                Bluetooth::connect(row);
        }
    }
    return true;
}

bool ViewSettings::handleSystemTouch(const TouchEvent& ev) {
    SettingsService& ms = SettingsService::getInstance();
    RowRect r[SYSTEM_N];
    layoutPagedRows(SYSTEM_ROWS, systemRowCount(), _systemPage, r);

    // --- sliders (Down/Move/Up, no Click: the tap that starts the drag must not fire twice) ---
    if (ev.type == TouchEventType::Down) {
        _dragRow = -1;
        if (inRow(ev, r[0])) _dragRow = 0;
        else if (inRow(ev, r[1])) _dragRow = 1;
        if (_dragRow == 0) {
            _sliderBrightness = (uint8_t)(sliderPosFromX(ev.x, 20) * 5);
            ms.setFrontlight(_sliderBrightness);
            BSP::getInstance().setFrontlight(_sliderBrightness);
            redrawRow(0);
            return true;
        }
        if (_dragRow == 1) {
            _sliderVolume = (uint8_t)sliderPosFromX(ev.x, 3);
            BSP::getInstance().setBuzzerVolume(_sliderVolume);
            redrawRow(1);
            return true;
        }
    }
    if (ev.type == TouchEventType::Move && _dragRow >= 0) {
        // The gesture must have started inside the row: a Move that lands here after a gesture begun
        // on the nav/status bar must not hijack the slider (startX/startY are the press point).
        const RowRect& dr = r[_dragRow];
        const bool startedHere = (ev.startX >= CONTENT_X && ev.startX < dr.x + dr.w &&
                                  ev.startY >= dr.y && ev.startY < dr.y + dr.h);
        if (!startedHere) {
            _dragRow = -1;
            return false;
        }
        // The value follows the finger on every sample; only the panel repaint is rate-limited
        // (a flush takes 20-40 ms and repainting on each sample would starve the touch polling).
        bool needsDraw = false;
        if (_dragRow == 0) {
            const uint8_t v = (uint8_t)(sliderPosFromX(ev.x, 20) * 5);
            if (v != _sliderBrightness) {
                _sliderBrightness = v;
                ms.setFrontlight(v);
                BSP::getInstance().setFrontlight(v);
                needsDraw = true;
            }
        } else {
            const uint8_t v = (uint8_t)sliderPosFromX(ev.x, 3);
            if (v != _sliderVolume) {
                _sliderVolume = v;
                BSP::getInstance().setBuzzerVolume(v);
                needsDraw = true;
            }
        }
        const uint32_t now = millis();
        if (needsDraw && (uint32_t)(now - _lastSliderDrawMs) >= 60) {
            _lastSliderDrawMs = now;
            redrawRow(_dragRow);
        }
        return true;
    }
    // Release: TouchManager reports Click for short taps/drags and Swipe* for long ones, so Up alone
    // is not enough - the old code saved and repainted only on Up and the value was never persisted.
    if ((ev.type == TouchEventType::Up || ev.type == TouchEventType::Click ||
         ev.type == TouchEventType::SwipeLeft || ev.type == TouchEventType::SwipeRight ||
         ev.type == TouchEventType::SwipeUp || ev.type == TouchEventType::SwipeDown) &&
        _dragRow >= 0) {
        const int8_t row = _dragRow;
        _dragRow = -1;
        // Re-apply the final finger position: the throttle may have skipped the last sample.
        if (row == 0) {
            const uint8_t v = (uint8_t)(sliderPosFromX(ev.x, 20) * 5);
            _sliderBrightness = v;
            ms.setFrontlight(v);
            BSP::getInstance().setFrontlight(v);
        } else {
            const uint8_t v = (uint8_t)sliderPosFromX(ev.x, 3);
            _sliderVolume = v;
            BSP::getInstance().setBuzzerVolume(v);
            if (v > 0) BSP::getInstance().beep(BSP::NOTIFY_TONE_HZ, 60);
        }
        markSavePending();
        redrawRow(row);
        return true;
    }
    if (ev.type == TouchEventType::SwipeUp) return moveSystemPage(1);
    if (ev.type == TouchEventType::SwipeDown) return moveSystemPage(-1);
    if (ev.type != TouchEventType::Click) return false;

#if MONOMESH_HAS_LORA
    if (inRow(ev, r[2])) { // LED notifications
        BSP::getInstance().setLedNotifications(!BSP::getInstance().getLedNotifications());
        markSavePending();
        redrawRow(2);
        return true;
    }
#else
    if (inRow(ev, r[2])) {
        EPDDriver::getInstance().fullClear();
        UIEngine::getInstance().requestFullRefresh();
        return true;
    }
#endif
    if (inRow(ev, r[3])) { // Map dark theme (containers stay light on disk)
        ms.setMapDarkTheme(!ms.getMapDarkTheme());
        markSavePending();
        redrawRow(3);
        return true;
    }
    if (inRow(ev, r[4])) { openSelect(SelectTarget::BuzzerMode); return true; }
    if (inRow(ev, r[5])) { openSelect(SelectTarget::ClockFace); return true; }
    if (inRow(ev, r[6])) { openSelect(SelectTarget::PowerButton); return true; }
    if (inRow(ev, r[8])) {
        ms.setAutoRotate(!ms.autoRotate());
        markSavePending();
        redrawRow(8);
        return true;
    }
    const bool handleToggle = inRow(ev, r[10]);
    if (inRow(ev, r[7]) || inRow(ev, r[9]) || handleToggle) {
        if (handleToggle && ms.showNavBar()) {
            ms.setHideNavOnKey(!ms.hideNavOnKey());
            if (!Keyboard::connected()) {
                markSavePending();
                redrawRow(10);
                return true;
            }
        } else if (handleToggle) ms.setShowDrawerHandle(!ms.showDrawerHandle());
        else if (inRow(ev, r[7])) ms.setShowStatusBar(!ms.showStatusBar());
        else ms.setShowNavBar(!ms.showNavBar());
        _systemPage = std::min(_systemPage, layoutPagedRows(SYSTEM_ROWS, systemRowCount(), _systemPage) - 1);
        markSavePending();
        UIEngine::getInstance().requestFullRefresh();
        return true;
    }
    return false;
}

#if MONOMESH_HAS_LORA
bool ViewSettings::handleRadioTouch(const TouchEvent& ev) {
    MeshService& ms = MeshService::getInstance();
    RowRect r[RADIO_N];
    layoutRows(RADIO_ROWS, RADIO_N, r);
    if (ev.type != TouchEventType::Click) return false;

    if (inRow(ev, r[0])) { openSelect(SelectTarget::Region); return true; }
    if (inRow(ev, r[1])) { openSelect(SelectTarget::Preset); return true; }
    if (inRow(ev, r[2])) {
        const auto region = ms.getRadioRegion();
        if (region == RadioRegion::Unknown) {
            openSelect(SelectTarget::Region);
            return true;
        }
        _slotDraft = ms.getFrequencySlot();
        if (_slotDraft == 0) _slotDraft = nearestFrequencySlot(region, ms.getModemPreset(), ms.getFrequency());
        _modal = Modal::FrequencySlot;
        drawSlotPicker(M5.Display, false);
        EPDDriver::getInstance().flushRect(CONFIRM_X(), CONFIRM_Y(), CONFIRM_W, CONFIRM_H);
        noteInteraction();
        return true;
    }
    if (inRow(ev, r[3])) {
        const int8_t cur = ms.getTxPower();
        int idx = 0;
        for (int i = 0; i < NUM_TX_POWERS; ++i) if (TX_POWERS[i] == cur) idx = i;
        if (stepperHitMinus(ev, r[3]) && idx > 0) idx--;
        else if (stepperHitPlus(ev, r[3]) && idx < NUM_TX_POWERS - 1) idx++;
        else return true;
        ms.setTxPower(TX_POWERS[idx]);
        markSavePending();
        redrawRow(3);
        return true;
    }
    if (inRow(ev, r[4])) {
        const uint8_t hops = ms.getHopLimit();
        uint8_t next = hops;
        if (stepperHitMinus(ev, r[4])) next = (hops <= 1) ? 1 : (uint8_t)(hops - 1);
        else if (stepperHitPlus(ev, r[4])) next = (hops >= 7) ? 7 : (uint8_t)(hops + 1);
        else return true;
        if (next != hops) {
            ms.setHopLimit(next);
            markSavePending();
            redrawRow(4);
        }
        return true;
    }
    if (inRow(ev, r[5])) { openSelect(SelectTarget::DutyCycle); return true; }
    return inRow(ev, r[6]); // info row: consume, no action
}

bool ViewSettings::handleChannelsTouch(const TouchEvent& ev) {
    MeshService& ms = MeshService::getInstance();
    RowRect r[CHANNEL_N];
    layoutRows(CHANNEL_ROWS, CHANNEL_N, r);
    if (ev.type != TouchEventType::Click) return false;

    if (inRow(ev, r[0])) {
        UIEngine::getInstance().openKeyboard(ms.getPrimaryChannelNameRaw(), [](const std::string& name) {
            MeshService::getInstance().setPrimaryChannelName(name.c_str());
            MeshService::getInstance().saveConfig();
            UIEngine::getInstance().requestFullRefresh();
        });
        return true;
    }
    if (inRow(ev, r[1])) {
        char curHex[80] = "";
        if (!ms.isPrimaryChannelDefaultPsk() && ms.getPrimaryChannelPskLen() > 0) {
            const uint8_t* k = ms.getPrimaryChannelPsk();
            for (uint8_t i = 0; i < ms.getPrimaryChannelPskLen(); ++i) snprintf(curHex + i * 2, 3, "%02x", k[i]);
        }
        UIEngine::getInstance().openKeyboard(curHex, [this](const std::string& hex) {
            uint8_t key[32] = {0};
            uint8_t keyLen = 0;
            bool valid = true;
            if (hex.empty()) {
                const uint8_t defKey[16] = {0xd4,0xf1,0xbb,0x3a,0x20,0x29,0x07,0x59,0xf0,0xbc,0xff,0xab,0xcf,0x4e,0x69,0x01};
                MeshService::getInstance().setPrimaryChannelPsk(defKey, 16);
            } else {
                for (size_t i = 0; i < hex.size(); ++i) {
                    if (!isxdigit((unsigned char)hex[i])) { valid = false; break; }
                }
                if (valid && (hex.size() == 32 || hex.size() == 64)) {
                    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
                        key[keyLen++] = (uint8_t)strtoul(hex.substr(i, 2).c_str(), nullptr, 16);
                    }
                    MeshService::getInstance().setPrimaryChannelPsk(key, keyLen);
                } else {
                    ESP_LOGW(TAG, "Invalid PSK: 32 or 64 hex characters required");
                    // A silent discard looked like a successful save (the row just redrew the old
                    // value): say why nothing changed and that empty input is the factory key.
                    _confirmTarget = ConfirmTarget::None;
                    _confirmTitle = "INVALID PSK";
                    _confirmMsg = "32/64 HEX CHARS REQUIRED\nEMPTY = DEFAULT KEY";
                    _modal = Modal::Confirm;
                }
            }
            MeshService::getInstance().saveConfig();
            UIEngine::getInstance().requestFullRefresh();
        });
        return true;
    }
    if (inRow(ev, r[4])) {
        ms.setPkiEnabled(!ms.isPkiEnabled());
        markSavePending();
        ms.broadcastNodeInfo(false);
        redrawRow(4);
        return true;
    }
    if (inRow(ev, r[5])) { openSelect(SelectTarget::Role); return true; }
    if (inRow(ev, r[6])) { openConfirm(ConfirmTarget::Regenerate); return true; }
    if (inRow(ev, r[7])) {
        _secondaryError = nullptr;
        _modal = Modal::SecondaryList;
        UIEngine::getInstance().requestFullRefresh();
        return true;
    }
    return inRow(ev, r[2]) || inRow(ev, r[3]);
}

bool ViewSettings::handleNodeTouch(const TouchEvent& ev) {
    MeshService& ms = MeshService::getInstance();
    RowRect r[NODE_N];
    layoutRows(NODE_ROWS, NODE_N, r);
    if (ev.type != TouchEventType::Click) return false;

    if (inRow(ev, r[0])) {
        UIEngine::getInstance().openKeyboard(ms.getLocalLongName(), [](const std::string& name) {
            if (!name.empty()) {
                MeshService::getInstance().setLocalName(name.c_str(), MeshService::getInstance().getLocalShortName());
                MeshService::getInstance().saveConfig();
                MeshService::getInstance().broadcastNodeInfo();
            }
            UIEngine::getInstance().requestFullRefresh();
        });
        return true;
    }
    if (inRow(ev, r[1])) {
        UIEngine::getInstance().openKeyboard(ms.getLocalShortName(), [](const std::string& shortName) {
            if (!shortName.empty()) {
                char sBuf[8] = "";
                strncpy(sBuf, shortName.c_str(), 4);
                sBuf[4] = '\0';
                for (int i = 0; sBuf[i]; ++i) sBuf[i] = toupper((unsigned char)sBuf[i]);
                MeshService::getInstance().setLocalName(MeshService::getInstance().getLocalLongName(), sBuf);
                MeshService::getInstance().saveConfig();
                MeshService::getInstance().broadcastNodeInfo();
            }
            UIEngine::getInstance().requestFullRefresh();
        });
        return true;
    }
    return inRow(ev, r[2]) || inRow(ev, r[3]) || inRow(ev, r[4]); // info rows: consume
}

bool ViewSettings::handleMeshTouch(const TouchEvent& ev) {
    MeshService& ms = MeshService::getInstance();
    RowRect r[MESH_N];
    layoutRows(MESH_ROWS, MESH_N, r);
    if (ev.type != TouchEventType::Click) return false;

    if (inRow(ev, r[0])) { openSelect(SelectTarget::NodeInfoInt); return true; }
    if (inRow(ev, r[1])) { openSelect(SelectTarget::TelemetryInt); return true; }
    if (inRow(ev, r[2])) { openSelect(SelectTarget::PositionInt); return true; }
    if (inRow(ev, r[3])) { openSelect(SelectTarget::NeighborInt); return true; }
    if (inRow(ev, r[4])) { openSelect(SelectTarget::Rebroadcast); return true; }
    if (inRow(ev, r[5])) {
        ms.setMeshTimeSync(!ms.getMeshTimeSync());
        markSavePending();
        redrawRow(5);
        return true;
    }
    if (inRow(ev, r[6])) {
        ms.broadcastNodeInfo();
        UIEngine::getInstance().requestStatusBarRedraw();
        BSP::getInstance().click();
        return true;
    }
    return false;
}

#endif
bool ViewSettings::handleDateTimeTouch(const TouchEvent& ev) {
    SettingsService& ms = SettingsService::getInstance();
    RowRect r[DATETIME_N];
    layoutRows(DATETIME_ROWS, DATETIME_N, r);

    if (ev.type == TouchEventType::Click) {
        if (inRow(ev, r[0])) {
            int8_t tz = ms.getTimezoneOffset();
            if (stepperHitMinus(ev, r[0]) && tz > -12) tz--;
            else if (stepperHitPlus(ev, r[0]) && tz < 14) tz++;
            else return true;
            ms.setTimezoneOffset(tz);
            markSavePending();
            redrawRow(0);
            UIEngine::getInstance().requestStatusBarRedraw();
            return true;
        }
        if (inRow(ev, r[1])) { // set time
            int hh = 0, mm = 0, ss = 0, yy = 0, mo = 0, dd = 0;
            BSP::getInstance().getLocalDateTime(yy, mo, dd, hh, mm, ss);
            if (!BSP::getInstance().isRtcValid()) {
                _dateY = 2026; _dateM = 1; _dateD = 1;
                _timeH = 12; _timeM = 0;
            } else {
                _timeH = hh; _timeM = mm;
            }
            _modal = Modal::Time;
            drawModal(M5.Display);
            EPDDriver::getInstance().flushRect(TimePicker::X(), TimePicker::Y(), TimePicker::W, TimePicker::H);
            noteInteraction();
            return true;
        }
        if (inRow(ev, r[2])) { // set date
            int hh = 0, mm = 0, ss = 0, yy = 0, mo = 0, dd = 0;
            BSP::getInstance().getLocalDateTime(yy, mo, dd, hh, mm, ss);
            if (!BSP::getInstance().isRtcValid()) {
                _dateY = 2026; _dateM = 1; _dateD = 1;
            } else {
                _dateY = yy; _dateM = mo; _dateD = dd;
            }
            if (_dateY < 2023) _dateY = 2026;
            if (_dateM < 1 || _dateM > 12) _dateM = 1;
            if (_dateD < 1 || _dateD > daysInMonth(_dateY, _dateM)) _dateD = 1;
            _modal = Modal::Date;
            drawModal(M5.Display);
            EPDDriver::getInstance().flushRect(DatePicker::X(), DatePicker::Y(), DatePicker::W, DatePicker::H);
            noteInteraction();
            return true;
        }
        return inRow(ev, r[3]);
    }
    return false;
}

bool ViewSettings::handleStorageTouch(const TouchEvent& ev) {
    SettingsService& ms = SettingsService::getInstance();
    RowRect r[STORAGE_N];
    layoutRows(STORAGE_ROWS, STORAGE_N, r);
    if (ev.type != TouchEventType::Click) return false;

    if (inRow(ev, r[1])) { // save all
        ms.saveConfig();
        BSP::getInstance().click();
        return true;
    }
#if MONOMESH_HAS_LORA
    if (inRow(ev, r[2])) { openConfirm(ConfirmTarget::ClearChat); return true; }
    if (inRow(ev, r[3])) { openConfirm(ConfirmTarget::ClearNodes); return true; }
#endif
    if (inRow(ev, r[REFRESH_ROW])) { // refresh screen: full quality pass
        EPDDriver::getInstance().fullClear();
        UIEngine::getInstance().requestFullRefresh();
        return true;
    }
    if (inRow(ev, r[UPDATE_ROW])) { gotoPage(Page::Firmware); return true; }
    for (const auto& row : r) if (inRow(ev, row)) return true;
    return false;
}

bool ViewSettings::handleFirmwareTouch(const TouchEvent& ev) {
    if (ev.type != TouchEventType::Click) return false;
    auto& ota = OtaService::getInstance();
    const auto state = ota.status().state;
    const FirmwareLayout r;
    if (state != _otaStatus.state || !firmwareActionVisible(state) ||
        !inRect(ev, r.actionX, r.actionY, r.actionW, ROW_H)) return false;
    if (state == OtaState::Available) openConfirm(ConfirmTarget::InstallFirmware);
    else ota.check();
    return true;
}

#if MONOMESH_HAS_LORA
void ViewSettings::drawSecondaryModal(M5GFX& gfx) {
    const auto& channels = MeshService::getInstance().getSecondaryChannels();
    if (_modal == Modal::SecondaryList) {
        const char* labels[8];
        char names[7][27];
        size_t count = channels.size();
        for (size_t i = 0; i < count; ++i) {
            snprintf(names[i], sizeof(names[i]), "%s%s", channels[i].name,
                     channels[i].enabled ? "" : " (off)");
            labels[i] = names[i];
        }
        if (count < 7) labels[count++] = "Add channel";
        labels[count++] = "Restore from SD";
        selectModal(gfx, _secondaryError ? _secondaryError : "SECONDARY CHANNELS", labels, count, -1);
        return;
    }
    char name[34], key[32];
    snprintf(name, sizeof(name), "Name  %s", _secondaryDraft.name);
    snprintf(key, sizeof(key), "PSK  %u bytes (hex)", (unsigned)_secondaryDraft.pskLen);
    const char* labels[] = {name, key, _secondaryDraft.enabled ? "Enabled" : "Disabled",
                            "Save channel", "Remove channel"};
    const char* title = _secondaryError ? _secondaryError : "SECONDARY CHANNEL";
    selectModal(gfx, title, labels, _secondaryIndex < channels.size() ? 5 : 4, -1);
}

bool ViewSettings::handleSecondaryTouch(const TouchEvent& ev) {
    if (ev.type != TouchEventType::Click) return true;
    auto& mesh = MeshService::getInstance();
    const auto& channels = mesh.getSecondaryChannels();
    auto refresh = [] { UIEngine::getInstance().requestFullRefresh(); };
    if (_modal == Modal::SecondaryList) {
        const int restore = channels.size() + (channels.size() < 7);
        const int row = selectModalHit(ev, restore + 1);
        _secondaryError = nullptr;
        if (row == restore) {
            openConfirm(ConfirmTarget::RestoreSecondary);
            return true;
        }
        if (row < 0) _modal = Modal::None;
        else {
            _secondaryIndex = row;
            _secondaryDraft = (size_t)row < channels.size() ? channels[row] : ChannelConfig{};
            if ((size_t)row == channels.size()) _secondaryDraft.enabled = true;
            _secondaryError = nullptr;
            _modal = Modal::SecondaryEdit;
        }
        refresh();
        return true;
    }
    const int row = selectModalHit(ev, _secondaryIndex < channels.size() ? 5 : 4);
    _secondaryError = nullptr;
    if (row == 0) {
        UIEngine::getInstance().openKeyboard(_secondaryDraft.name, [this](const std::string& value) {
            if (value.empty() || value.size() >= sizeof(_secondaryDraft.name)) {
                _secondaryError = "NAME: 1-15 BYTES";
                return;
            }
            snprintf(_secondaryDraft.name, sizeof(_secondaryDraft.name), "%s", value.c_str());
        });
    } else if (row == 1) {
        char hex[65] = {};
        for (size_t i = 0; i < _secondaryDraft.pskLen; ++i)
            snprintf(hex + i * 2, 3, "%02x", (unsigned)_secondaryDraft.psk[i]);
        UIEngine::getInstance().openKeyboard(hex, [this](const std::string& value) {
            if ((value.size() != 0 && value.size() != 32 && value.size() != 64) ||
                value.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
                _secondaryError = "PSK: 0, 32 OR 64 HEX DIGITS";
                return;
            }
            memset(_secondaryDraft.psk, 0, sizeof(_secondaryDraft.psk));
            _secondaryDraft.pskLen = value.size() / 2;
            for (size_t i = 0; i < _secondaryDraft.pskLen; ++i) {
                const char pair[] = {value[i * 2], value[i * 2 + 1], '\0'};
                _secondaryDraft.psk[i] = strtoul(pair, nullptr, 16);
            }
        });
    } else if (row == 2) {
        _secondaryDraft.enabled = !_secondaryDraft.enabled;
    } else if (row == 3) {
        if (mesh.saveSecondaryChannel(_secondaryIndex, _secondaryDraft)) _modal = Modal::SecondaryList;
        else _secondaryError = "CHOOSE A UNIQUE CHANNEL NAME";
    } else if (row == 4) {
        openConfirm(ConfirmTarget::RemoveSecondary);
    } else {
        _modal = Modal::SecondaryList;
    }
    refresh();
    return true;
}

#endif
bool ViewSettings::handleModalTouch(const TouchEvent& ev) {
#if MONOMESH_HAS_LORA
    if (_modal == Modal::SecondaryList || _modal == Modal::SecondaryEdit) return handleSecondaryTouch(ev);
#endif
    switch (_modal) {
#if MONOMESH_HAS_LORA
        case Modal::FrequencySlot: {
            if (ev.type != TouchEventType::Click) return true;
            auto& ms = MeshService::getInstance();
            if (confirmHitOk(ev) || confirmHitCancel(ev) || !inConfirmCard(ev)) {
                if (confirmHitOk(ev)) {
                    ms.setFrequencySlot(_slotDraft);
                    markSavePending();
                }
                _modal = Modal::None;
                drawPage(M5.Display);
                flushContentGrayscale();
                noteInteraction();
                return true;
            }
            const int last = frequencySlotCount(ms.getRadioRegion(), ms.getModemPreset());
            for (int i = 0; i < SLOT_STEP_COUNT; ++i) {
                if (!inRect(ev, slotButtonX(i), SLOT_BUTTON_Y(), SLOT_BUTTON_W, SLOT_BUTTON_H)) continue;
                const int next = std::max(1, std::min(last, _slotDraft + SLOT_STEPS[i]));
                if (next != _slotDraft) {
                    _slotDraft = next;
                    drawSlotPicker(M5.Display, true);
                    EPDDriver::getInstance().flushRect(CONFIRM_X() + 12, CONFIRM_Y() + 54, CONFIRM_W - 24, 50);
                    noteInteraction();
                }
                break;
            }
            return true;
        }
#endif
        case Modal::Select: {
            if (_selTarget == SelectTarget::Region && (ev.type == TouchEventType::SwipeUp || ev.type == TouchEventType::SwipeDown)) {
                scrollPage(ev.type == TouchEventType::SwipeUp ? 1 : -1);
                return true;
            }
            if (ev.type != TouchEventType::Click) return true;
            const int start = _selTarget == SelectTarget::Region ? _regionPage * 4 : 0;
            const int count = _selTarget == SelectTarget::Region ? std::min(4, _selCount - start) : _selCount;
            const int hit = selectModalHit(ev, count);
            if (hit >= 0) {
                applySelect(hit + start);
                _modal = Modal::None;
                drawPage(M5.Display);
                flushContentGrayscale();
                noteInteraction();
            } else {
                // Tap outside the card closes it (the chosen value stays).
                _modal = Modal::None;
                drawPage(M5.Display);
                flushContentGrayscale();
                noteInteraction();
            }
            return true;
        }
        case Modal::Confirm: {
            if (ev.type != TouchEventType::Click) return true;
            if (confirmHitOk(ev)) {
                applyConfirm();
            } else if (confirmHitCancel(ev) || !inConfirmCard(ev)) {
                _modal = Modal::None;
                drawPage(M5.Display);
                flushContentGrayscale();
                noteInteraction();
            }
            return true;
        }
        case Modal::Time: {
            if (ev.type == TouchEventType::Down) {
                // Up/down arrows: hours and minutes.
                const int hit = TimePicker::arrowHit(ev);
                if (hit != 0) {
                    _arrowHeld = (uint8_t)hit;
                    _arrowNextRepeatMs = millis() + 450;
                    if (stepArrow(_arrowHeld)) {
                        drawTimeModal(M5.Display, true);
                        EPDDriver::getInstance().flushRect(TimePicker::DIGITS_X(), TimePicker::DIGITS_Y(),
                                                           TimePicker::DIGITS_W, TimePicker::DIGITS_H);
                        noteInteraction();
                    }
                    return true;
                }
                return true; // swallows taps on the card outside the controls
            }
            if (ev.type == TouchEventType::Up) {
                _arrowHeld = 0;
                return true;
            }
            if (ev.type != TouchEventType::Click) return true;
            // OK / Cancel
            if (TimePicker::hitCancel(ev)) {
                _modal = Modal::None;
                drawPage(M5.Display);
                flushContentGrayscale();
                noteInteraction();
                return true;
            }
            if (TimePicker::hitOk(ev)) {
                int hh = 0, mm = 0, ss = 0, yy = 0, mo = 0, dd = 0;
                BSP::getInstance().getLocalDateTime(yy, mo, dd, hh, mm, ss);
                if (!BSP::getInstance().isRtcValid()) {
                    yy = _dateY; mo = _dateM; dd = _dateD;
                    if (yy < 2023) { yy = 2026; mo = 1; dd = 1; }
                }
                BSP::getInstance().setLocalDateTime(yy, mo, dd, _timeH, _timeM, 0);
                SettingsService::getInstance().saveConfig(false);
                _modal = Modal::None;
                drawPage(M5.Display);
                flushContentGrayscale();
                UIEngine::getInstance().requestStatusBarRedraw();
                noteInteraction();
                return true;
            }
            return true;
        }
        case Modal::Date: {
            if (ev.type == TouchEventType::Down) {
                const int hit = DatePicker::arrowHit(ev);
                if (hit != 0) {
                    _arrowHeld = (uint8_t)hit;
                    _arrowNextRepeatMs = millis() + 450;
                    if (stepArrow(_arrowHeld)) {
                        drawDateModal(M5.Display, true);
                        EPDDriver::getInstance().flushRect(DatePicker::DIGITS_X(), DatePicker::DIGITS_Y(),
                                                           DatePicker::DIGITS_W, DatePicker::DIGITS_H);
                        noteInteraction();
                    }
                    return true;
                }
                return true;
            }
            if (ev.type == TouchEventType::Up) {
                _arrowHeld = 0;
                return true;
            }
            if (ev.type != TouchEventType::Click) return true;
            if (DatePicker::hitCancel(ev)) {
                _modal = Modal::None;
                drawPage(M5.Display);
                flushContentGrayscale();
                noteInteraction();
                return true;
            }
            if (DatePicker::hitOk(ev)) {
                int hh = 0, mm = 0, ss = 0, yy = 0, mo = 0, dd = 0;
                BSP::getInstance().getLocalDateTime(yy, mo, dd, hh, mm, ss);
                if (!BSP::getInstance().isRtcValid()) { hh = _timeH; mm = _timeM; }
                BSP::getInstance().setLocalDateTime(_dateY, _dateM, _dateD, hh, mm, 0);
                SettingsService::getInstance().saveConfig(false);
                _modal = Modal::None;
                drawPage(M5.Display);
                flushContentGrayscale();
                UIEngine::getInstance().requestStatusBarRedraw();
                noteInteraction();
                return true;
            }
            return true;
        }
        default:
            return true;
    }
}

} // namespace MonoMesh
