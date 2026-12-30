#include "../settings_service.h"
#include "view_map.h"
#include "view_base.h" // sanitizeDisplayText(): mesh names and container strings are untrusted
#if MONOMESH_HAS_LORA
#include "../mesh_service.h"
#endif
#include "../ui_engine.h"
#include "../storage_manager.h"
#include "../bsp_papermono.h"
#include "../epd_driver.h"
#include <SD_MMC.h>
#include <esp_heap_caps.h>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <cstdarg>
#include <algorithm>

namespace MonoMesh {

namespace {
constexpr double DEG2RAD = 0.017453292519943295;
constexpr double RAD2DEG = 57.29577951308232;
constexpr double TILE_SIZE = 256.0;
// A legacy PNG is a few KB; a packed tile is at most 16 KB (2 bit/pixel).
constexpr size_t TILE_MAX_BYTES = 64 * 1024;
constexpr size_t TILE_HEAP_FALLBACK_MAX = 32 * 1024;

// File::name() can return the full path depending on the core: keep only the last component
const char* baseName(const char* path) {
    if (!path) return "";
    const char* slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

// True when the directory exists and holds at least one regular file
bool dirHasFile(const char* dirPath) {
    File d = SD_MMC.open(dirPath);
    if (!d || !d.isDirectory()) {
        if (d) d.close();
        return false;
    }
    bool found = false;
    while (File e = d.openNextFile()) {
        if (!e.isDirectory()) {
            found = true;
            e.close();
            break;
        }
        e.close();
    }
    d.close();
    return found;
}

// Distance in km on a small scale (equirectangular: plenty for the info card)
double distanceKm(double lat1, double lon1, double lat2, double lon2) {
    const double dLat = (lat2 - lat1) * 111.320;
    const double dLon = (lon2 - lon1) * 111.320 * cos(lat1 * DEG2RAD);
    return sqrt(dLat * dLat + dLon * dLon);
}

// A PNG read from the card is untrusted input: validate the signature and the IHDR size before
// handing it to the M5GFX decoder. pngle sizes its scanline buffer from the declared width and a
// wrapped/absurd dimension can keep the decoder busy for minutes on a few hundred bytes of IDAT.
// Real map tiles are 256x256, so anything above 1024 is refused.
bool pngHeaderOk(const uint8_t* data, size_t len) {
    static const uint8_t kSig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (!data || len < 33 || memcmp(data, kSig, 8) != 0 || memcmp(data + 12, "IHDR", 4) != 0) return false;
    const uint32_t w = ((uint32_t)data[16] << 24) | ((uint32_t)data[17] << 16) | ((uint32_t)data[18] << 8) | data[19];
    const uint32_t h = ((uint32_t)data[20] << 24) | ((uint32_t)data[21] << 16) | ((uint32_t)data[22] << 8) | data[23];
    return w > 0 && h > 0 && w <= 1024 && h <= 1024;
}

void tileToLatLon(double tx, double ty, int z, double& lat, double& lon) {
    const double n = pow(2.0, z);
    lon = tx / n * 360.0 - 180.0;
    const double latRad = atan(sinh(M_PI * (1.0 - 2.0 * ty / n)));
    lat = latRad * RAD2DEG;
}

// Packed-bit expansion tables. The four grey levels are the values the SSD1677
// maps to exactly one level each (no extra dithering on the device), so a 2 bit
// tile reproduces the anti-aliased labels of the old 8-bit PNGs.  The dark
// theme flips the palette here, and only here: containers are always stored in
// the light style (FLAG_DARK is ignored by MapPack).
const uint8_t* expandTable1(bool dark) {
    static uint8_t light[256][8];
    static uint8_t darkTable[256][8];
    static bool ready = false;
    if (!ready) {
        for (int v = 0; v < 256; ++v) {
            for (int k = 0; k < 8; ++k) {
                const uint8_t on = (v & (0x80 >> k)) ? 255 : 0;
                light[v][k] = on;
                darkTable[v][k] = 255 - on;
            }
        }
        ready = true;
    }
    return dark ? &darkTable[0][0] : &light[0][0];
}

const uint8_t* expandTable2(bool dark) {
    static const uint8_t levels[4] = {0, 96, 160, 255};
    static uint8_t light[256][4];
    static uint8_t darkTable[256][4];
    static bool ready = false;
    if (!ready) {
        for (int v = 0; v < 256; ++v) {
            for (int k = 0; k < 4; ++k) {
                const uint8_t idx = (v >> (6 - 2 * k)) & 3;
                light[v][k] = levels[idx];
                darkTable[v][k] = levels[3 - idx];
            }
        }
        ready = true;
    }
    return dark ? &darkTable[0][0] : &light[0][0];
}
} // namespace

ViewMap::ViewMap() {
    StorageManager::getInstance().setSdReleaseHook(&ViewMap::sdReleaseHook, this);
}

uint32_t ViewMap::s_focusNodeNum = 0;
int ViewMap::s_focusZoom = 0;

void ViewMap::focusNodeOnMap(uint32_t nodeNum, int zoom) {
    s_focusNodeNum = nodeNum;
    s_focusZoom = zoom;
    UIEngine::getInstance().setView(2); // the request is applied in onEnter()
}

void ViewMap::sdReleaseHook(void* self) {
    if (self) static_cast<ViewMap*>(self)->releaseSdHandles();
}

void ViewMap::releaseSdHandles() {
    // Called before SD_MMC.end(): drop the container handle and everything read from
    // that card. The next update() notices the card state change and reopens it.
    _pack.close();
    _usePack = false;
    _basemap.close();
    _useBasemap = false;
    // The vector container holds an SD_MMC File too: leaving it open across
    // SD_MMC.end() kept a dangling handle until the next openRegion().
    _vector.close();
    _useVector = false;
    mm_label_cache_reset(&_labelCache);
    _canvasPushed = false;
    invalidateTileCache();
    // Force the next update() through the "card changed" path, which re-scans and
    // reopens the container once the card is mounted again after the wake.
    _sdWasMounted = false;
}

ViewMap::~ViewMap() {
    StorageManager::getInstance().clearSdReleaseHook(this);
    releaseCanvas();
    _pack.close();
    _basemap.close();
    _vector.close();
    if (_vecScratch) {
        free(_vecScratch);
        _vecScratch = nullptr;
    }
    for (auto& slot : _tileCache) {
        if (slot.data) free(slot.data);
        slot.data = nullptr;
        slot.len = 0;
    }
}

// ---------------------------------------------------------------- lifecycle

bool ViewMap::ensureCanvas() {
    const int height = cardY() - mapTop();
    if (_canvasReady && _canvas.width() == viewWidth() && canvasHeight() == height) return true;
    releaseCanvas();
    _canvas.setPsram(true);
    // Greyscale, not RGB332: the tile blitter writes 8-bit grey values straight
    // into the buffer and the panel expects exactly those values.
    _canvas.setColorDepth(lgfx::grayscale_8bit);
    if (!_canvas.createSprite(viewWidth(), height)) {
        ESP_LOGE("ViewMap", "map canvas not allocated in PSRAM (%d KB)", (viewWidth() * height) / 1024);
        return false;
    }
    _canvas.fillSprite(TFT_WHITE);
    _canvas.setTextWrap(false);
    _canvasReady = true;
    ESP_LOGI("ViewMap", "map canvas %dx%d in PSRAM (%d KB)", viewWidth(), height, (viewWidth() * height) / 1024);
    return true;
}

void ViewMap::releaseCanvas() {
    if (_canvasReady) {
        _canvas.deleteSprite();
        _canvasReady = false;
    }
    _canvasPushed = false;
}

void ViewMap::toast(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char raw[sizeof(_toast)];
    vsnprintf(raw, sizeof(raw), fmt, ap);
    va_end(ap);
    // Container names come from the card and can carry control bytes: sanitize before drawing.
    char clean[sizeof(_toast)];
    sanitizeDisplayText(raw, clean, sizeof(clean));
    for (char* q = clean; *q != '\0'; ++q) {
        if (*q == '\n') *q = ' ';
    }
    snprintf(_toast, sizeof(_toast), "%s", clean);
    _toastUntilMs = millis() + 2500;
}

void ViewMap::onEnter() {
    ensureCanvas();
    openBasemap();

    const auto& storage = StorageManager::getInstance();
    const bool sd = storage.isSdMounted();
    const uint32_t generation = storage.getSdMountGeneration();
    if (!_viewInitialised || sd != _sdWasMounted || generation != _sdMountGeneration) {
        _sdWasMounted = sd;
        _sdMountGeneration = generation;
        scanRegions();
        if (!_regions.empty()) {
            if (_regionIndex >= _regions.size()) _regionIndex = 0;
            if (!openRegion(_regionIndex, false)) scanZooms();   // broken container: PNG fallback
        } else {
            _vector.close();
            _useVector = false;
            _pack.close();
            _usePack = false;
            scanZooms();
        }
        invalidateTileCache(); // the card changed: cached tiles may belong to another card
    } else if (_zooms.empty()) {
        scanRegions();
        if (!_regions.empty() && !_usePack) openRegion(_regionIndex, false);
        if (!_usePack) scanZooms();
    }

    if (!_viewInitialised) {
        _viewInitialised = true;
        restoreSavedView();             // no-op (false) on the very first boot
        ensureZoomAvailable();          // snap the zoom to a level that really exists
        // "Find my maps": never sit on an empty area if the card holds a map. Our own position wins,
        // then the area the map actually covers.
        if (!pickZoomWithTile()) {
            if (!centerOnNode() || !pickZoomWithTile()) {
                if (_usePack || _useVector) {
                    if (centerOnPack()) pickZoomWithTile();
                } else if (centerOnAvailableTiles()) {
                    pickZoomWithTile();
                }
            }
        }
        saveView(true);
    } else {
        ensureZoomAvailable();
        // The card may have been swapped, or the saved view may point at an uncovered area: re-centre
        // on the area we actually hold instead of showing white until the user taps the header button.
        if (!_zooms.empty() && !pickZoomWithTile()) {
            const bool recentred = (_usePack || _useVector) ? centerOnPack() : centerOnAvailableTiles();
            if (recentred) {
                pickZoomWithTile();
                saveView(true); // keep the new centre, so the next entry does not have to re-scan
            }
        }
    }

    _dirtyFast = false;
    _needsSettle = false; // the full redraw that follows onEnter() already paints in grayscale
    _lastMoveMs = 0;
    _pendingDx = _pendingDy = 0;

    applyPendingFocus();
}

// "VIEW ON MAP" from the node list: centre on that node, at the requested zoom when the card really
// has that level here (otherwise the closest one that does).
void ViewMap::applyPendingFocus() {
#if MONOMESH_HAS_LORA
    if (s_focusNodeNum == 0) return;
    const MeshNode* n = MeshService::getInstance().findNode(s_focusNodeNum);
    // The node coordinates come from the mesh and its zoom from another view: both must be sane
    // before they reach the Mercator math below.
    if (n && n->hasPosition && (n->lat != 0.0 || n->lon != 0.0) && validMapCenter(n->lat, n->lon)) {
        _centerLat = n->lat;
        _centerLon = n->lon;
        _selectedNodeNum = n->nodeNum;
        if (s_focusZoom >= ZOOM_MIN && s_focusZoom <= ZOOM_MAX) {
            _zoomLevel = s_focusZoom;
            if (_usePack) _pack.selectZoom(_zoomLevel);
            ensureZoomAvailable();
            pickZoomWithTile();
        }
        invalidateTileCache();
        saveView(true);
        requestFastRedraw(ZOOM_SETTLE_MS); // also covers the case of a focus request while already here
    } else {
        ESP_LOGW("ViewMap", "VIEW ON MAP: !%08x without coordinates", (unsigned)s_focusNodeNum);
    }
    s_focusNodeNum = 0;
    s_focusZoom = 0;
#endif
}

void ViewMap::update() {
    applyPendingFocus();
    // SD hot-plug: rescan the maps and drop the cached tiles when the state changes
    const auto& storage = StorageManager::getInstance();
    const bool sd = storage.isSdMounted();
    const uint32_t generation = storage.getSdMountGeneration();
    if (sd != _sdWasMounted || generation != _sdMountGeneration) {
        _sdWasMounted = sd;
        _sdMountGeneration = generation;
        scanRegions();
        if (!_regions.empty()) {
            if (_regionIndex >= _regions.size()) _regionIndex = 0;
            if (!openRegion(_regionIndex, false)) scanZooms();  // broken container: PNG fallback
        } else {
            _vector.close();
            _useVector = false;
            _pack.close();
            _usePack = false;
            scanZooms();
        }
        invalidateTileCache();
        ensureZoomAvailable();
        openBasemap();
        _dirtyFast = true;
    }

    if (_toastUntilMs && (int32_t)(millis() - _toastUntilMs) >= 0) {
        _toastUntilMs = 0;
        _toast[0] = '\0';
        _dirtyFast = true;
    }

    if (_dirtyFast) {
        renderFull(false); // 1-bit, no flash: the map follows the finger
        _dirtyFast = false;
    }

    // One grayscale pass after the user stopped: 4 sharp levels again. The delay is 1 s after a pan
    // and a little longer after a button zoom, so stepping 15 -> 12 does not trigger a refresh (and
    // its flash) between two clicks.
    if (_needsSettle && (uint32_t)(millis() - _lastMoveMs) >= _settleMs) {
        settleGrayscale();
        _needsSettle = false;
        saveView(false);
    }
}

// The fast pass pushed the composed canvas into the panel buffer; the settle
// pass only needs the 4-level waveform on that same buffer.  Re-running the
// whole composition (vector layers + labels) for a scene that did not change
// was doubling the cost of every pan and every zoom step.  If something did
// change the canvas since the push, fall back to the full grayscale render.
void ViewMap::settleGrayscale() {
    if (!_canvasReady) return;
    if (!_canvasPushed) {
        renderFull(true);
        return;
    }
    // The info card is outside the canvas and carries live radio metrics: it
    // used to be refreshed by the settle recompose, so refresh it here too.
    drawInfoCard(M5.Display);
    EPDDriver::getInstance().flushRectGrayscale(0, viewTop(), viewWidth(), viewHeight());
}

void ViewMap::requestFastRedraw(uint32_t settleMs) {
    _dirtyFast = true;
    _needsSettle = true;
    _lastMoveMs = millis();
    _settleMs = settleMs ? settleMs : SETTLE_MS;
}

// ---------------------------------------------------------------- canvas

void ViewMap::publishRect(int canvasY0, int canvasY1, bool grayscale) {
    if (!_canvasReady) return;
    canvasY0 = std::max(0, canvasY0);
    canvasY1 = std::min(canvasHeight(), canvasY1);
    if (canvasY0 >= canvasY1) return;
    const uint8_t* buf = (const uint8_t*)_canvas.getBuffer() + (size_t)canvasY0 * viewWidth();
    const int screenY = mapTop() + canvasY0;
    const int height = canvasY1 - canvasY0;
    M5.Display.pushImage(0, screenY, viewWidth(), height, (const lgfx::grayscale_t*)buf);
    _canvasPushed = true;
    drawFixedOverlays(M5.Display);   // screen-fixed UI stays put across pans
    if (grayscale) {
        EPDDriver::getInstance().flushRectGrayscale(0, screenY, viewWidth(), height);
    } else {
        // countPartial=false: dragging must never trigger an anti-ghosting full clear mid-gesture
        EPDDriver::getInstance().flushRect(0, screenY, viewWidth(), height, false);
    }
}

void ViewMap::scrollCanvas(int dx, int dy) {
    if (!_canvasReady || (dx == 0 && dy == 0)) return;
    uint8_t* buf = (uint8_t*)_canvas.getBuffer();
    const int height = canvasHeight();
    if (dy > 0) {
        memmove(buf + (size_t)dy * viewWidth(), buf, (size_t)(height - dy) * viewWidth());
        memset(buf, 0xFF, (size_t)dy * viewWidth());
    } else if (dy < 0) {
        const int ady = -dy;
        memmove(buf, buf + (size_t)ady * viewWidth(), (size_t)(height - ady) * viewWidth());
        memset(buf + (size_t)(height - ady) * viewWidth(), 0xFF, (size_t)ady * viewWidth());
    }
    if (dx != 0) {
        for (int y = 0; y < height; ++y) {
            uint8_t* row = buf + (size_t)y * viewWidth();
            if (dx > 0) {
                memmove(row + dx, row, (size_t)(viewWidth() - dx));
                memset(row, 0xFF, (size_t)dx);
            } else {
                const int adx = -dx;
                memmove(row, row + adx, (size_t)(viewWidth() - adx));
                memset(row + (viewWidth() - adx), 0xFF, (size_t)adx);
            }
        }
    }
}

void ViewMap::renderFull(bool grayscale) {
    if (!ensureCanvas()) return;
    drawHeader(M5.Display);
    composeScene(0, 0, viewWidth(), canvasHeight());
    M5.Display.pushImage(0, mapTop(), viewWidth(), canvasHeight(), (const lgfx::grayscale_t*)_canvas.getBuffer());
    _canvasPushed = true;
    drawFixedOverlays(M5.Display);
    drawInfoCard(M5.Display); // below the map area, outside the canvas
    // The header carries the zoom level, so it is repainted together with the map and both go out in
    // the same panel update across the view area.
    if (grayscale) {
        EPDDriver::getInstance().flushRectGrayscale(0, viewTop(), viewWidth(), viewHeight());
    } else {
        EPDDriver::getInstance().flushRect(0, viewTop(), viewWidth(), viewHeight(), false);
    }
    _needsSettle = false;
}

// ---------------------------------------------------------------- region

void ViewMap::scanRegions() {
    _regions.clear();
    if (!StorageManager::getInstance().isSdMounted()) return;
    MapPack::listRegions(_regions);
    if (!_regions.empty()) {
        ESP_LOGI("ViewMap", "%u .mmap containers in /maps", (unsigned)_regions.size());
    }
}

bool ViewMap::openRegion(size_t index, bool announce) {
    if (index >= _regions.size()) return false;
    _regionIndex = index;
    mm_label_cache_reset(&_labelCache); // another container: no stale labels

    // Vector container (.mmap v2) first: rendered on device by libmapcore. A
    // raster v1 container falls through to MapPack unchanged.
    _vector.close();
    _useVector = false;
    if (_vector.open(_regions[index].c_str())) {
        _zooms.clear();
        for (int z = _vector.zmin(); z <= _vector.zmax(); ++z) {
            if (z >= ZOOM_MIN && z <= ZOOM_MAX) _zooms.push_back(z);
        }
        if (!_zooms.empty()) {
            _useVector = true;
            _usePack = false;
            invalidateTileCache();
            if (announce) {
                toast("Map: %s (Z %d-%d)", _vector.name(), _zooms.front(), _zooms.back());
            }
            ESP_LOGI("ViewMap", "active vector container: %s", _regions[index].c_str());
            return true;
        }
        ESP_LOGW("ViewMap", "%s: no usable zoom range", _regions[index].c_str());
        _vector.close();
    }

    if (_pack.open(_regions[index].c_str()) && _pack.tilePx() == TILE_PX) {
        _zooms.clear();
        for (size_t i = 0; i < _pack.zoomCount(); ++i) {
            const MapPack::ZoomInfo* zi = _pack.zoomAt(i);
            if (!zi) continue;
            // The zoom byte comes straight from the file: keep only the levels this view can
            // shift safely, a bogus value would make "1 << _zoomLevel" undefined in composeScene().
            if (zi->z < ZOOM_MIN || zi->z > ZOOM_MAX) {
                ESP_LOGW("ViewMap", "%s: zoom level %u out of range, skipped",
                         _regions[index].c_str(), (unsigned)zi->z);
                continue;
            }
            _zooms.push_back(zi->z);
        }
        std::sort(_zooms.begin(), _zooms.end());
        _zooms.erase(std::unique(_zooms.begin(), _zooms.end()), _zooms.end());
        if (!_zooms.empty()) {
            _usePack = true;
            invalidateTileCache();
            if (announce) {
                toast("Map: %s (Z %d-%d)", _pack.name().c_str(), _zooms.front(), _zooms.back());
            }
            ESP_LOGI("ViewMap", "active container: %s", _regions[index].c_str());
            return true;
        }
        // No usable level (crafted/corrupt container): fall through to the same handling as an
        // unreadable file, instead of leaving the view on a container it cannot draw.
        ESP_LOGW("ViewMap", "%s: no usable zoom level", _regions[index].c_str());
        _pack.close();
    }
    if (_pack.isOpen()) {
        // Tile size other than the one this view draws: refuse instead of
        // scrambling the map (the generator always writes 256 unless asked).
        if (announce) toast("Tile %dpx not supported: %s", (int)_pack.tilePx(), baseName(_regions[index].c_str()));
        _pack.close();
    } else if (announce) {
        toast("Unreadable map: %s", baseName(_regions[index].c_str()));
    }
    _usePack = false;
    _zooms.clear();
    return false;
}

bool ViewMap::centerOnPack() {
    if (_useVector) {
        // Vector container: centre on the covered bbox at a mid zoom.
        const mm_vmap* m = _vector.map();
        // untrusted header: clamp before the degrees reach the Mercator math
        double lat = ((double)m->bbox_e7[0] + m->bbox_e7[2]) / 2.0 / 1e7;
        double lon = ((double)m->bbox_e7[1] + m->bbox_e7[3]) / 2.0 / 1e7;
        _centerLat = std::max(-85.0, std::min(85.0, lat));
        _centerLon = std::max(-180.0, std::min(180.0, lon));
        _zoomLevel = _zooms.empty() ? _vector.zmin() : _zooms[_zooms.size() / 2];
        _selectedNodeNum = 0;
        ESP_LOGI("ViewMap", "centred on vector container: %.5f, %.5f (Z%d)", _centerLat,
                 _centerLon, _zoomLevel);
        return true;
    }
    if (!_usePack) return false;
    const int z = _zooms.empty() ? _pack.firstZoom() : _zooms.front();
    if (!_pack.selectZoom(z)) return false;
    int tx = 0, ty = 0;
    if (!_pack.selectedCentre(tx, ty)) return false;
    tileToLatLon(tx + 0.5, ty + 0.5, z, _centerLat, _centerLon);
    _zoomLevel = z;
    _selectedNodeNum = 0;
    ESP_LOGI("ViewMap", "centred on container: %.5f, %.5f (Z%d)", _centerLat, _centerLon, z);
    return true;
}

// ---------------------------------------------------------------- tiles

std::string ViewMap::tilePath(int z, int x, int y, bool legacyRoot) const {
    char path[80];
    // "/tiles/..." is the real path: SD_MMC.begin("/sdcard") makes the FS API prepend the mount
    // point, so passing "/sdcard/tiles/..." would resolve to /sdcard/sdcard/tiles/... and never
    // exist (every tile lookup paid a failing stat before finding the working path).
    snprintf(path, sizeof(path), legacyRoot ? "/sdcard/tiles/%d/%d/%d.png" : "/tiles/%d/%d/%d.png", z, x, y);
    return std::string(path);
}

int ViewMap::acquireTileSlot(int z, int x, int y) {
    for (int i = 0; i < TILE_SLOTS; ++i) {
        TileSlot& s = _tileCache[i];
        if (s.state == SLOT_EMPTY || s.z != z || s.x != x || s.y != y) continue;
        s.lastUse = ++_tileUseCounter;
        if (s.state != SLOT_MISSING) return (int)i;
        // Cached miss: keep it while it is fresh (a tile that is really not on the card must not be
        // probed on every frame), but re-check it after a while so a transient SD error - the card
        // was just mounted or busy - does not leave that tile blank for the whole session.
        if ((uint32_t)(millis() - s.missMs) < MISS_RETRY_MS) return -1;
        if (loadSlot(i, z, x, y)) return (int)i;
        s.missMs = millis();
        return -1;
    }
    int victim = 0;
    for (int i = 1; i < TILE_SLOTS; ++i) {
        if (_tileCache[i].lastUse < _tileCache[victim].lastUse) victim = i;
    }
    TileSlot& slot = _tileCache[victim];
    if (slot.data) {
        free(slot.data);
        slot.data = nullptr;
        slot.len = 0;
    }
    slot.z = z;
    slot.x = x;
    slot.y = y;
    slot.lastUse = ++_tileUseCounter;
    slot.state = SLOT_EMPTY;
    if (!loadSlot(victim, z, x, y)) {
        slot.state = SLOT_MISSING; // negative cache: do not hammer the SD for a tile that is not there
        slot.missMs = millis();
        return -1;
    }
    return victim;
}

bool ViewMap::loadSlot(int slot, int z, int x, int y) {
    if (!StorageManager::getInstance().isSdMounted()) return false;
    TileSlot& s = _tileCache[slot];
    if (s.data) {
        free(s.data);
        s.data = nullptr;
        s.len = 0;
    }

    if (_usePack) {
        const bool zoomReady = (_pack.selectedZoom() == z) || _pack.selectZoom(z);
        if (zoomReady) {
            const size_t bytes = _pack.packedTileBytes();
            uint32_t offset = 0;
            uint16_t length = 0, flags = 0;
            if (_pack.tileAt(x, y, offset, length, flags)) {
                s.fromBasemap = false;
                if ((flags & 1) || length == 0) {                        // empty tile: no payload
                    // The slot keeps the *content* colour (mono_map.py TILE_FLAG_BLANK_BLACK is a
                    // solid black tile, e.g. a lake); blitSlot inverts it when the dark theme is on.
                    s.state = (flags & 2) ? SLOT_BLANK_BLACK : SLOT_BLANK_WHITE;
                    return true;
                }
                uint8_t* buf = (uint8_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (!buf) buf = (uint8_t*)malloc(bytes);
                if (!buf) return false;
                size_t got = 0;
                if (!_pack.readTile(x, y, buf, bytes, got)) {
                    free(buf);
                    return false;
                }
                s.data = buf;
                s.len = got;
                s.state = SLOT_PACKED;
                ++_statTileReads;
                return true;
            }
        }
        // The region has no such tile (or no such zoom): a parent level of the
        // same container, then the global basemap, then the hatch. Tiles present
        // but blank returned above and never reach this fallback.
        if (loadOverzoom(slot, _pack, true, z, x, y, kOverzoomLevels)) return true;
        if (_useBasemap && loadOverzoom(slot, _basemap, false, z, x, y, kOverzoomLevels)) {
            return true;
        }
        s.state = SLOT_HATCH;
        return true;
    }

    // ---- legacy: /tiles/z/x/y.png ----
    std::string path = tilePath(z, x, y, false);
    if (!SD_MMC.exists(path.c_str())) {
        path = tilePath(z, x, y, true);
        if (!SD_MMC.exists(path.c_str())) return false;
    }
    File f = SD_MMC.open(path.c_str(), FILE_READ);
    if (!f) return false;
    const size_t size = f.size();
    if (size == 0 || size > TILE_MAX_BYTES) {
        f.close();
        return false;
    }
    // Read the whole image first: decoding straight from the stream let a slow/failed SD read
    // produce half a tile on screen, which is what left white bands in the middle of the map.
    uint8_t* buf = (uint8_t*)heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf && size <= TILE_HEAP_FALLBACK_MAX) buf = (uint8_t*)malloc(size);
    if (!buf) {
        f.close();
        return false;
    }
    size_t got = 0;
    while (got < size) {
        const int n = f.read(buf + got, size - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    f.close();
    if (got != size || !pngHeaderOk(buf, size)) {
        free(buf);
        return false;
    }
    s.data = buf;
    s.len = size;
    s.state = SLOT_PNG;
    ++_statTileReads;
    return true;
}

// The global basemap is optional and lives next to the regions in /maps.
void ViewMap::openBasemap() {
    if (_useBasemap && _basemap.isOpen()) return;
    _basemap.close();
    _useBasemap = false;
    if (!StorageManager::getInstance().isSdMounted()) return;
    // The FS API prepends the mount point; the "/sdcard/..." form covers cards
    // with a real nested folder (the same fallback the legacy tile tree uses).
    const char* paths[2] = {"/maps/basemap.mmap", "/sdcard/maps/basemap.mmap"};
    for (const char* path : paths) {
        if (SD_MMC.exists(path) && _basemap.open(path)) {
            _useBasemap = true;
            ESP_LOGI("ViewMap", "basemap: %s (%u zoom, %d..%d)", path,
                     (unsigned)_basemap.zoomCount(), _basemap.firstZoom(), _basemap.lastZoom());
            return;
        }
    }
}

// One parent level after the other, up to `maxLevels`: the packed parent bits
// are copied into the child slot and blitSlot scales them nearest-neighbour.
// The primary container is queried without selecting the parent zoom, so a
// coverage edge does not reload the index once per tile.
bool ViewMap::loadOverzoom(int slot, MapPack& pack, bool primary, int z, int x, int y,
                           int maxLevels) {
    TileSlot& s = _tileCache[slot];
    // The basemap has native tiles at its own levels: k=0 must be tried there
    // (for the region, k=0 is the caller's own tileAt()).
    const int kFirst = primary ? 1 : 0;
    for (int k = kFirst; k <= maxLevels && z - k >= ZOOM_MIN; ++k) {
        const int pz = z - k;
        const int px = x >> k, py = y >> k;
        uint32_t offset = 0;
        uint16_t length = 0, flags = 0;
        const bool present = primary
            ? tileAtZoomCached(pz, px, py, offset, length, flags)
            : (pack.selectZoom(pz) && pack.tileAt(px, py, offset, length, flags));
        if (!present) continue;
        if ((flags & 1) || length == 0) {
            // A blank parent overzooms to a solid child of the same colour; a
            // blank basemap tile keeps the base style (see blitSlot).
            s.state = (flags & 2) ? SLOT_BLANK_BLACK : SLOT_BLANK_WHITE;
            s.fromBasemap = !primary;
            return true;
        }
        const uint8_t bits = primary ? _pack.zoomBits(pz) : pack.selectedBits();
        const int srcPx = pack.tilePx();
        if (bits < 1 || srcPx <= 0) continue;
        const size_t bytes = (size_t)srcPx * srcPx * bits / 8;
        uint8_t* buf = (uint8_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!buf) buf = (uint8_t*)malloc(bytes);
        if (!buf) return false;
        size_t got = 0;
        const bool ok = primary ? _pack.readTileZoom(pz, px, py, buf, bytes, got)
                                : pack.readTile(px, py, buf, bytes, got);
        if (!ok) {
            free(buf);
            continue;
        }
        s.data = buf;
        s.len = got;
        s.state = SLOT_OVERZOOM;
        s.overzoom = (uint8_t)k;
        s.srcBits = bits;
        s.srcPx = (uint16_t)srcPx;
        s.fromBasemap = !primary;
        return true;
    }
    return false;
}

void ViewMap::blitSlot(int slot, int canvasX, int canvasY) {
    if (!_canvasReady) return;
    const TileSlot& s = _tileCache[slot];
    const bool dark = SettingsService::getInstance().getMapDarkTheme();
    switch (s.state) {
        case SLOT_PACKED: {
            const int bits = _pack.selectedBits();
            const int srcW = _pack.tilePx();
            const int srcRowBytes = srcW * bits / 8;
            const int dx0 = std::max(0, canvasX), dx1 = std::min(viewWidth(), canvasX + srcW);
            const int dy0 = std::max(0, canvasY), dy1 = std::min(canvasHeight(), canvasY + srcW);
            if (dx0 >= dx1 || dy0 >= dy1) return;
            uint8_t* buf = (uint8_t*)_canvas.getBuffer();
            if (bits == 1) {
                const uint8_t* lut = expandTable1(dark);
                for (int y = dy0; y < dy1; ++y) {
                    const uint8_t* src = s.data + (size_t)(y - canvasY) * srcRowBytes;
                    uint8_t* dst = buf + (size_t)y * viewWidth() + dx0;
                    int p = dx0 - canvasX;
                    const int n = dx1 - dx0;
                    int i = 0;
                    while (i < n && (p & 7)) { dst[i++] = lut[(src[p >> 3] << 3) + (p & 7)]; ++p; }
                    while (i + 8 <= n) { memcpy(dst + i, lut + ((size_t)src[p >> 3] << 3), 8); i += 8; p += 8; }
                    while (i < n) { dst[i++] = lut[(src[p >> 3] << 3) + (p & 7)]; ++p; }
                }
            } else {
                const uint8_t* lut = expandTable2(dark);
                for (int y = dy0; y < dy1; ++y) {
                    const uint8_t* src = s.data + (size_t)(y - canvasY) * srcRowBytes;
                    uint8_t* dst = buf + (size_t)y * viewWidth() + dx0;
                    int p = dx0 - canvasX;
                    const int n = dx1 - dx0;
                    int i = 0;
                    while (i < n && (p & 3)) { dst[i++] = lut[((size_t)src[p >> 2] << 2) + (p & 3)]; ++p; }
                    while (i + 4 <= n) { memcpy(dst + i, lut + ((size_t)src[p >> 2] << 2), 4); i += 4; p += 4; }
                    while (i < n) { dst[i++] = lut[((size_t)src[p >> 2] << 2) + (p & 3)]; ++p; }
                }
            }
            break;
        }
        case SLOT_OVERZOOM: {
            // Nearest-neighbour 2^k upscale of the parent tile, showing only the
            // quadrant this child covers.
            const int scale = 1 << s.overzoom;
            const int srcPx = s.srcPx ? s.srcPx : TILE_PX;
            const int srcRowBytes = srcPx * s.srcBits / 8;
            const int dx0 = std::max(0, canvasX), dx1 = std::min(viewWidth(), canvasX + TILE_PX);
            const int dy0 = std::max(0, canvasY), dy1 = std::min(canvasHeight(), canvasY + TILE_PX);
            if (dx0 >= dx1 || dy0 >= dy1 || !s.data) return;
            uint8_t* buf = (uint8_t*)_canvas.getBuffer();
            const int qx = (s.x & (scale - 1)) * (srcPx / scale);
            const int qy = (s.y & (scale - 1)) * (srcPx / scale);
            if (s.fromBasemap && s.srcBits == 1) {
                // Base style: black content stays solid, white content becomes a
                // 25% dot pattern phase-locked to the screen (no seams between
                // tiles); the dark theme flips ink and background together.
                const uint8_t ink = dark ? 255 : 0;
                const uint8_t bg = dark ? 0 : 255;
                for (int y = dy0; y < dy1; ++y) {
                    const int sy = qy + (y - canvasY) / scale;
                    const uint8_t* src = s.data + (size_t)sy * srcRowBytes;
                    uint8_t* dst = buf + (size_t)y * viewWidth();
                    const bool dot_row = (y & 1) == 0;
                    for (int x = dx0; x < dx1; ++x) {
                        const int sx = qx + (x - canvasX) / scale;
                        const bool white = (src[sx >> 3] >> (7 - (sx & 7))) & 1;
                        dst[x] = (white && !(dot_row && (x & 1) == 0)) ? bg : ink;
                    }
                }
            } else if (s.srcBits == 1) {
                const uint8_t* lut = expandTable1(dark);
                for (int y = dy0; y < dy1; ++y) {
                    const int sy = qy + (y - canvasY) / scale;
                    const uint8_t* src = s.data + (size_t)sy * srcRowBytes;
                    uint8_t* dst = buf + (size_t)y * viewWidth();
                    for (int x = dx0; x < dx1; ++x) {
                        const int sx = qx + (x - canvasX) / scale;
                        dst[x] = lut[((size_t)src[sx >> 3] << 3) + (sx & 7)];
                    }
                }
            } else {
                const uint8_t* lut = expandTable2(dark);
                for (int y = dy0; y < dy1; ++y) {
                    const int sy = qy + (y - canvasY) / scale;
                    const uint8_t* src = s.data + (size_t)sy * srcRowBytes;
                    uint8_t* dst = buf + (size_t)y * viewWidth();
                    for (int x = dx0; x < dx1; ++x) {
                        const int sx = qx + (x - canvasX) / scale;
                        dst[x] = lut[((size_t)src[sx >> 2] << 2) + (sx & 3)];
                    }
                }
            }
            break;
        }
        case SLOT_HATCH: {
            // "No data here": a diagonal 1-bit pattern, so an uncovered area is
            // never confused with a tile that is legitimately empty (white).
            const uint16_t bg = dark ? TFT_BLACK : TFT_WHITE;
            const uint16_t ink = dark ? TFT_WHITE : TFT_BLACK;
            _canvas.fillRect(canvasX, canvasY, TILE_PX, TILE_PX, bg);
            for (int i = -TILE_PX; i < TILE_PX; i += 8) {
                _canvas.drawLine(canvasX + i, canvasY, canvasX + i + TILE_PX, canvasY + TILE_PX, ink);
            }
            break;
        }
        case SLOT_PNG:
            if (!_canvas.drawPng(s.data, (uint32_t)s.len, canvasX, canvasY)) {
                _canvas.fillRect(canvasX, canvasY, TILE_PX, TILE_PX, TFT_WHITE);
            }
            break;
        case SLOT_BLANK_WHITE:
            if (s.fromBasemap) {
                // All-land basemap tile: the same 25% base pattern, screen-aligned.
                const uint8_t ink = dark ? 255 : 0;
                const uint8_t bg = dark ? 0 : 255;
                const int bx0 = std::max(0, canvasX), bx1 = std::min(viewWidth(), canvasX + TILE_PX);
                const int by0 = std::max(0, canvasY), by1 = std::min(canvasHeight(), canvasY + TILE_PX);
                if (bx0 >= bx1 || by0 >= by1) return;
                uint8_t* buf = (uint8_t*)_canvas.getBuffer();
                for (int y = by0; y < by1; ++y) {
                    uint8_t* dst = buf + (size_t)y * viewWidth();
                    const bool dot_row = (y & 1) == 0;
                    for (int x = bx0; x < bx1; ++x) {
                        dst[x] = (dot_row && (x & 1) == 0) ? ink : bg;
                    }
                }
                break;
            }
            // The slot holds the content colour; the dark theme inverts the panel.
            _canvas.fillRect(canvasX, canvasY, TILE_PX, TILE_PX, dark ? TFT_BLACK : TFT_WHITE);
            break;
        case SLOT_BLANK_BLACK:
            _canvas.fillRect(canvasX, canvasY, TILE_PX, TILE_PX, dark ? TFT_WHITE : TFT_BLACK);
            break;
        default:
            break;
    }
}

void ViewMap::clearParentHits() {
    for (auto& hit : _parentHits) {
        hit.z = -1;
        hit.present = false;
    }
    _parentHitNext = 0;
}

bool ViewMap::tileAtZoomCached(int z, int x, int y, uint32_t& offset, uint16_t& length,
                               uint16_t& flags) {
    for (const auto& hit : _parentHits) {
        if (hit.z == z && hit.x == x && hit.y == y) {
            offset = hit.offset;
            length = hit.length;
            flags = hit.flags;
            return hit.present;
        }
    }
    const bool present = _pack.tileAtZoom(z, x, y, offset, length, flags);
    ParentHit& hit = _parentHits[_parentHitNext];
    _parentHitNext = (uint8_t)((_parentHitNext + 1) %
                               (sizeof(_parentHits) / sizeof(_parentHits[0])));
    hit.z = z;
    hit.x = x;
    hit.y = y;
    hit.present = present;
    hit.offset = present ? offset : 0;
    hit.length = present ? length : 0;
    hit.flags = present ? flags : 0;
    return present;
}

void ViewMap::invalidateTileCache() {
    for (auto& slot : _tileCache) {
        if (slot.data) free(slot.data);
        slot.data = nullptr;
        slot.len = 0;
        slot.state = SLOT_EMPTY;
        slot.z = -1;
        slot.lastUse = 0;
    }
    _tileUseCounter = 0;
    clearParentHits();   // parent lookups belong to the container just dropped
}

void ViewMap::scanZooms() {
    if (_usePack) return; // the container is the source of truth for the zoom levels
    _zooms.clear();
    if (!StorageManager::getInstance().isSdMounted()) return;

    const char* roots[2] = {"/tiles", "/sdcard/tiles"};
    for (const char* root : roots) {
        File dir = SD_MMC.open(root);
        if (!dir || !dir.isDirectory()) {
            if (dir) dir.close();
            continue;
        }
        while (File zEntry = dir.openNextFile()) {
            if (zEntry.isDirectory()) {
                int z = 0;
                if (parseInt(baseName(zEntry.name()), z) && z >= ZOOM_MIN && z <= ZOOM_MAX) {
                    // Only count levels that really contain tiles (<z>/<x>/<y>.png): a stale empty
                    // directory must not become a zoom step.
                    char zPath[64];
                    snprintf(zPath, sizeof(zPath), "%s/%d", root, z);
                    File zd = SD_MMC.open(zPath);
                    bool ok = false;
                    if (zd && zd.isDirectory()) {
                        int inspected = 0;
                        while (File xe = zd.openNextFile()) {
                            if (xe.isDirectory() && ++inspected <= 4) {
                                char xPath[80];
                                snprintf(xPath, sizeof(xPath), "%s/%s", zPath, baseName(xe.name()));
                                if (dirHasFile(xPath)) ok = true;
                            }
                            xe.close();
                            if (ok || inspected > 4) break;
                        }
                    }
                    if (zd) zd.close();
                    if (ok) _zooms.push_back(z);
                }
            }
            zEntry.close();
        }
        dir.close();
        if (!_zooms.empty()) break; // prefer /tiles (mount point is /sdcard), fall back to the legacy root
    }

    std::sort(_zooms.begin(), _zooms.end());
    _zooms.erase(std::unique(_zooms.begin(), _zooms.end()), _zooms.end());
    if (!_zooms.empty()) {
        ESP_LOGI("ViewMap", "Tile zoom levels on SD: %d..%d (%u levels)", _zooms.front(), _zooms.back(),
                 (unsigned)_zooms.size());
    } else {
        ESP_LOGW("ViewMap", "No map tiles found on the SD card (/maps/*.mmap or /tiles/z/x/y.png)");
    }
}

bool ViewMap::ensureZoomAvailable() {
    if (_zooms.empty()) return false;
    if (std::find(_zooms.begin(), _zooms.end(), _zoomLevel) != _zooms.end()) {
        if (_usePack) _pack.selectZoom(_zoomLevel);
        return true;
    }
    _zoomLevel = _zooms[_zooms.size() / 2]; // middle level: usable detail, wide enough to orient
    if (_usePack) _pack.selectZoom(_zoomLevel);
    return true;
}

bool ViewMap::centerOnAvailableTiles() {
    if (_usePack || _useVector) return centerOnPack();
    if (_zooms.empty()) return false;

    // Lowest level = widest coverage and by far the fewest tiles, so it can be scanned in full.
    const int z = _zooms.front();
    char zPath[64];
    snprintf(zPath, sizeof(zPath), "/tiles/%d", z);
    if (!SD_MMC.exists(zPath)) snprintf(zPath, sizeof(zPath), "/sdcard/tiles/%d", z);

    const int maxTile = 1 << z;
    const int sampleCap = 4096; // safety bound: a huge collection must not stall the tap
    int samples = 0;
    int firstX = 0, firstY = 0;
    int minX = 0, maxX = 0, minY = 0, maxY = 0;
    bool hasFirst = false;

    File zd = SD_MMC.open(zPath);
    if (zd && zd.isDirectory()) {
        while (File xe = zd.openNextFile()) {
            int x = 0;
            const bool isXDir = xe.isDirectory() && parseInt(baseName(xe.name()), x) && x >= 0 && x < maxTile;
            xe.close();
            if (!isXDir || samples >= sampleCap) continue;

            char xPath[96];
            snprintf(xPath, sizeof(xPath), "%s/%d", zPath, x);
            File xd = SD_MMC.open(xPath);
            if (!xd || !xd.isDirectory()) {
                if (xd) xd.close();
                continue;
            }
            while (File ye = xd.openNextFile()) {
                int y = 0;
                const bool isTile = !ye.isDirectory() &&
                                    parseTileFileName(baseName(ye.name()), y) && y >= 0 && y < maxTile;
                ye.close();
                if (!isTile) continue;
                if (!hasFirst) {
                    hasFirst = true;
                    firstX = minX = maxX = x;
                    firstY = minY = maxY = y;
                } else {
                    if (x < minX) minX = x;
                    if (x > maxX) maxX = x;
                    if (y < minY) minY = y;
                    if (y > maxY) maxY = y;
                }
                if (++samples >= sampleCap) break;
            }
            xd.close();
        }
    }
    if (zd) zd.close();
    if (samples == 0) return false;

    double tx = (minX + maxX + 1) / 2.0;
    double ty = (minY + maxY + 1) / 2.0;
    const int chkX = (int)floor(tx);
    const int chkY = (int)floor(ty);
    if (chkX < 0 || chkY < 0 || chkX >= maxTile || chkY >= maxTile ||
        (!SD_MMC.exists(tilePath(z, chkX, chkY, false).c_str()) &&
         !SD_MMC.exists(tilePath(z, chkX, chkY, true).c_str()))) {
        tx = firstX + 0.5;
        ty = firstY + 0.5;
    }

    tileToLatLon(tx, ty, z, _centerLat, _centerLon);
    _selectedNodeNum = 0;
    ESP_LOGI("ViewMap", "Centred on the tile area: %.5f, %.5f (Z%d, %d samples)",
             _centerLat, _centerLon, z, samples);
    return true;
}

bool ViewMap::restoreSavedView() {
    int32_t latE7 = 0, lonE7 = 0;
    uint8_t zoom = 13;
    if (!StorageManager::getInstance().loadMapView(latE7, lonE7, zoom)) return false;
    // NVS is untrusted too: a corrupt or hand-edited entry must not reach the Mercator math, and
    // an out-of-range zoom would make "1 << _zoomLevel" undefined in composeScene().
    const double lat = (double)latE7 / 1e7;
    const double lon = (double)lonE7 / 1e7;
    if (!validMapCenter(lat, lon)) {
        ESP_LOGW("ViewMap", "saved centre out of range (%d, %d): ignored", (int)latE7, (int)lonE7);
        return false;
    }
    if (zoom < ZOOM_MIN || zoom > ZOOM_MAX) {
        ESP_LOGW("ViewMap", "saved zoom %u out of range: using %d", (unsigned)zoom, 13);
        zoom = 13;
    }
    _centerLat = lat;
    _centerLon = lon;
    _zoomLevel = zoom;
    return true;
}

void ViewMap::saveView(bool force) {
    const uint32_t now = millis();
    if (!force && _lastSaveMs != 0 && (uint32_t)(now - _lastSaveMs) < 30000UL) return;
    _lastSaveMs = now;
    StorageManager::getInstance().saveMapView((int32_t)lround(_centerLat * 1e7),
                                              (int32_t)lround(_centerLon * 1e7),
                                              (uint8_t)_zoomLevel);
}

bool ViewMap::centerOnNode() {
#if MONOMESH_HAS_LORA
    const auto& nodes = MeshService::getInstance().getNodes();
    const uint32_t local = MeshService::getInstance().getLocalNodeNum();
    for (const auto& n : nodes) {
        if (n.nodeNum == local && n.hasPosition && (n.lat != 0.0 || n.lon != 0.0) && validMapCenter(n.lat, n.lon)) {
            _centerLat = n.lat;
            _centerLon = n.lon;
            _selectedNodeNum = n.nodeNum;
            return true;
        }
    }
    return false;
#else
    return false;
#endif
}

// ---------------------------------------------------------------- geo

double ViewMap::metersPerPixel() const {
    const double latRad = _centerLat * DEG2RAD;
    return 156543.03392 * cos(latRad) / pow(2.0, (double)_zoomLevel);
}

void ViewMap::latLonToTile(double lat, double lon, int z, double& tx, double& ty) {
    const double n = pow(2.0, z);
    const double latRad = lat * DEG2RAD;
    tx = (lon + 180.0) / 360.0 * n;
    ty = (1.0 - log(tan(latRad) + 1.0 / cos(latRad)) / M_PI) / 2.0 * n;
}

void ViewMap::tileToLatLon(double tx, double ty, int z, double& lat, double& lon) {
    const double n = pow(2.0, z);
    lon = tx / n * 360.0 - 180.0;
    const double latRad = atan(sinh(M_PI * (1.0 - 2.0 * ty / n)));
    lat = latRad * RAD2DEG;
}

bool ViewMap::validMapCenter(double lat, double lon) {
    // Web Mercator is only defined up to ±85.05112877; inside that range cos(lat) stays large
    // enough that metersPerPixel() and the marker offsets never run into the int conversions.
    // The comparisons are false for NaN (and infinity), so a bogus position - a mesh peer can
    // deliver any int32 as lat/lon and NVS is not trusted either - is rejected before the maths.
    return lat >= -85.05112877 && lat <= 85.05112877 && lon >= -180.0 && lon <= 180.0;
}

bool ViewMap::parseInt(const char* s, int& out) {
    if (!s || !*s) return false;
    int value = 0;
    for (const char* p = s; *p; ++p) {
        if (*p < '0' || *p > '9') return false;
        value = value * 10 + (*p - '0');
        if (value > 1000000) return false;
    }
    out = value;
    return true;
}

// Tile files are named "<y>.png": parse the digits and ignore the extension.
bool ViewMap::parseTileFileName(const char* name, int& out) {
    if (!name || !*name) return false;
    int value = 0;
    const char* p = name;
    for (; *p >= '0' && *p <= '9'; ++p) {
        value = value * 10 + (*p - '0');
        if (value > 1000000) return false;
    }
    if (p == name) return false;                       // no digits at all
    if (strncasecmp(p, ".png", 4) != 0) return false;  // not a tile file
    out = value;
    return true;
}

bool ViewMap::tileExistsAt(int z, double lat, double lon) {
    if (z < ZOOM_MIN || z > ZOOM_MAX) return false;
    if (_useVector) {
        // Vector bands cover the container bbox at every served zoom: the zoom
        // snap only needs the level to be in the band range.
        const mm_vmap* map = _vector.map();
        return z >= _vector.zmin() && z <= _vector.zmax() &&
               lat * 1e7 >= map->bbox_e7[0] && lat * 1e7 <= map->bbox_e7[2] &&
               lon * 1e7 >= map->bbox_e7[1] && lon * 1e7 <= map->bbox_e7[3];
    }
    double tx = 0, ty = 0;
    latLonToTile(lat, lon, z, tx, ty);
    const int xi = (int)floor(tx);
    const int yi = (int)floor(ty);
    if (xi < 0 || yi < 0 || xi >= (1 << z) || yi >= (1 << z)) return false;
    if (_usePack) {
        const MapPack::ZoomInfo* info = _pack.findZoom(z);
        if (!info) return false;
        if ((uint32_t)xi < info->x0 || (uint32_t)xi >= info->x0 + info->nx) return false;
        if ((uint32_t)yi < info->y0 || (uint32_t)yi >= info->y0 + info->ny) return false;
        if (_pack.selectedZoom() == z) {
            uint32_t off = 0;
            uint16_t len = 0, flags = 0;
            return _pack.tileAt(xi, yi, off, len, flags);
        }
        return true; // inside the covered grid: good enough to pick the level
    }
    return SD_MMC.exists(tilePath(z, xi, yi, false).c_str()) ||
           SD_MMC.exists(tilePath(z, xi, yi, true).c_str());
}

// Snap to the available zoom closest to the wanted one that really covers the current centre.
bool ViewMap::pickZoomWithTile() {
    if (_zooms.empty()) return false;
    if (tileExistsAt(_zoomLevel, _centerLat, _centerLon)) return true;
    int best = _zoomLevel, bestDist = 1000;
    bool found = false;
    for (int z : _zooms) {
        if (!tileExistsAt(z, _centerLat, _centerLon)) continue;
        const int dist = abs(z - _zoomLevel);
        if (dist < bestDist) {
            bestDist = dist;
            best = z;
            found = true;
        }
    }
    if (found) {
        _zoomLevel = best;
        if (_usePack) _pack.selectZoom(_zoomLevel);
    }
    return found;
}

// BtnA (direction < 0) zooms in, BtnB zooms out. A step is only taken towards a level that covers
// the current centre: a level can exist on the card (another region, another download) and still be
// empty here, which used to leave the user on a white screen.
bool ViewMap::scrollPage(int8_t direction) {
    if (direction == 0 || _zooms.empty()) return false;
    int next = _zoomLevel;
    if (direction < 0) {
        for (int z : _zooms) {
            if (z > _zoomLevel && tileExistsAt(z, _centerLat, _centerLon)) { next = z; break; }
        }
    } else {
        for (int i = (int)_zooms.size() - 1; i >= 0; --i) {
            if (_zooms[i] < _zoomLevel && tileExistsAt(_zooms[i], _centerLat, _centerLon)) {
                next = _zooms[i];
                break;
            }
        }
    }
    if (next == _zoomLevel) return false; // no neighbour with a tile here: nothing to do
    _zoomLevel = next;
    if (_usePack) _pack.selectZoom(_zoomLevel);
    invalidateTileCache(); // another level: the cached tiles are for the previous one

    // Anteprima immediata: 1-bit, nessun flash. Si vede subito la mappa al nuovo zoom invece di
    // aspettare il debounce; il passaggio a 4 livelli (piu' lungo) resta programmato sotto.
    renderFull(false);

    // Debounce: non ridisegnare l'intera mappa a ogni click (es. z15 -> z12).
    // Attendi 1s di inattivita' prima di eseguire il refresh a 4 livelli di grigio.
    // renderFull(false) azzera _needsSettle, quindi il settle va riarmato dopo di lui.
    _dirtyFast = false;
    _needsSettle = true;
    _lastMoveMs = millis();
    _settleMs = ZOOM_SETTLE_MS;
    saveView(false);
    return true;
}

void ViewMap::panBy(int dx, int dy) {
    if ((dx == 0 && dy == 0) || !_canvasReady || _canvas.width() != viewWidth()) return;
    const uint32_t tPan = millis();
    const bool logPan = (uint32_t)(tPan - _lastPanLogMs) > 500;
    const uint32_t readsBefore = _statTileReads;
    const int height = canvasHeight();
    // A very fast flick can report a delta bigger than the viewport: clamp it so the
    // canvas shift stays a valid (if partial) translation.
    dx = std::max(-(viewWidth() - 1), std::min(viewWidth() - 1, dx));
    dy = std::max(1 - height, std::min(height - 1, dy));
    const double latRad = _centerLat * DEG2RAD;
    const double mpp = metersPerPixel();
    const double dEastMeters = -dx * mpp;
    const double dNorthMeters = dy * mpp;
    _centerLon += dEastMeters / (111320.0 * cos(latRad));
    _centerLat += dNorthMeters / 110540.0;
    if (_centerLat > 85.0) _centerLat = 85.0;
    if (_centerLat < -85.0) _centerLat = -85.0;
    while (_centerLon >= 180.0) _centerLon -= 360.0;
    while (_centerLon < -180.0) _centerLon += 360.0;

    // The map moves with the finger: shift what is already composed, then repaint
    // only the strips the shift uncovered. Repainting the bands is enough for the
    // *canvas* (the rest already holds the shifted image), but the panel cannot be
    // treated the same way: see the publish below.
    scrollCanvas(dx, dy);

    const int aw = abs(dx), ah = abs(dy);
    if (aw > 0) {
        const int x0 = dx > 0 ? 0 : viewWidth() - aw;
        const int x1 = dx > 0 ? aw : viewWidth();
        composeScene(x0, 0, x1, height);
    }
    if (ah > 0) {
        const int y0 = dy > 0 ? 0 : height - ah;
        const int y1 = dy > 0 ? ah : height;
        composeScene(0, y0, viewWidth(), y1);
    }
    const uint32_t composeMs = millis() - tPan;
    // The whole viewport must be republished. The e-paper keeps the image it was
    // given, it does not scroll its own glass: after a pan every pixel of the map
    // sits somewhere else, so updating only the newly exposed strip would leave the
    // old map in place next to a strip of new content (that is exactly the noise that
    // appeared while dragging). Partial publishes stay valid for UI updates where the
    // untouched part really does not change.
    publishRect(0, height, false);
    const uint32_t totalMs = millis() - tPan;
    _lastMoveMs = millis();
    _needsSettle = true;
    _settleMs = SETTLE_MS; // a pan settles after 1 s (a button zoom keeps its longer debounce)
    if (logPan) {
        _lastPanLogMs = millis();
        ESP_LOGI("ViewMap", "pan %d,%d: compose %u ms, publish %u ms, %u tiles read, %u ms total",
                 dx, dy, (unsigned)composeMs, (unsigned)(totalMs - composeMs),
                 (unsigned)(_statTileReads - readsBefore), (unsigned)totalMs);
    }
}

// Screen-fixed UI: scale bar, action buttons and the toast.  These are drawn
// on the display after every canvas push, so they never scroll with the map
// and a strip repaint does not have to recompose them (the old bug and the
// three extra vector walks per pan).  Coordinates are display coordinates.
void ViewMap::drawFixedOverlays(M5GFX& gfx) {
    drawScaleBar(gfx);
    drawActionButtons(gfx);
    if (_toastUntilMs && (int32_t)(millis() - _toastUntilMs) < 0) {
        gfx.setTextDatum(textdatum_t::top_left);
        gfx.setTextSize(1);
        gfx.fillRect(6, mapTop() + 6, 320, 18, TFT_WHITE);
        gfx.drawRect(6, mapTop() + 6, 320, 18, TFT_BLACK);
        gfx.setTextColor(TFT_BLACK, TFT_WHITE);
        gfx.drawString(_toast, 12, mapTop() + 9);
    }
}

// ---------------------------------------------------------------- composition

void ViewMap::composeScene(int x0, int y0, int x1, int y1) {
    if (!_canvasReady) return;
    // Any composition invalidates the "panel buffer matches the canvas"
    // assumption until the caller pushes the result (see _canvasPushed).
    _canvasPushed = false;
    x0 = std::max(0, x0);
    y0 = std::max(0, y0);
    x1 = std::min(viewWidth(), x1);
    y1 = std::min(canvasHeight(), y1);
    if (x0 >= x1 || y0 >= y1) return;
    const bool full = (x0 == 0 && y0 == 0 && x1 == viewWidth() && y1 == canvasHeight());
    // Last-resort guard: a zoom outside the Mercator range (corrupt NVS/container) would make the
    // tile index arithmetic ("1 << _zoomLevel") undefined. The entry points validate it already.
    if (_zoomLevel < ZOOM_MIN || _zoomLevel > ZOOM_MAX) return;
    const uint32_t tCompose = millis();
    const uint32_t readsBefore = _statTileReads;

    _canvas.setClipRect(x0, y0, x1 - x0, y1 - y0);
    _canvas.fillRect(x0, y0, x1 - x0, y1 - y0, TFT_WHITE);
    // Grid first, tiles on top: the grid only shows through where the card has no tile at this
    // zoom, so a partially covered area reads as "no map here" instead of a blank white band.
    drawGrid(false);

    const double latRad = _centerLat * DEG2RAD;
    const double mpp = metersPerPixel();
    const int maxTile = 1 << _zoomLevel;
    double tileX = 0, tileY = 0;
    latLonToTile(_centerLat, _centerLon, _zoomLevel, tileX, tileY);

    // Tile range that really covers the viewport.
    const int tx0 = (int)floor(tileX - (double)mapCenterX() / TILE_SIZE);
    const int tx1 = (int)floor(tileX + (double)(viewWidth() - mapCenterX()) / TILE_SIZE);
    const int centerY = canvasCenterY();
    const int ty0 = (int)floor(tileY - (double)centerY / TILE_SIZE);
    const int ty1 = (int)floor(tileY + (double)(canvasHeight() - 1 - centerY) / TILE_SIZE);

    int drawn = 0;
    if (_useVector) {
        // Vector bands: the shared rasteriser draws layers + labels straight
        // into the clip rect (strip repaints after a pan are cheap by design).
        double south, west, north, east;
        tileToLatLon(tileX + (x0 - mapCenterX()) / TILE_SIZE,
                     tileY + (y1 - canvasHeight() / 2.0) / TILE_SIZE, _zoomLevel, south, west);
        tileToLatLon(tileX + (x1 - mapCenterX()) / TILE_SIZE,
                     tileY + (y0 - canvasHeight() / 2.0) / TILE_SIZE, _zoomLevel, north, east);
        const auto* map = _vector.map();
        if (north * 1e7 >= map->bbox_e7[0] && south * 1e7 <= map->bbox_e7[2] &&
            east * 1e7 >= map->bbox_e7[1] && west * 1e7 <= map->bbox_e7[3]) {
            drawn = composeVectorScene(x0, y0, x1, y1) ? 1 : 0;
        }
    } else {
    for (int ty = ty0; ty <= ty1; ++ty) {
        if (ty < 0 || ty >= maxTile) continue;
        for (int tx = tx0; tx <= tx1; ++tx) {
            if (tx < 0 || tx >= maxTile) continue;
            const int sx = mapCenterX() + (int)lround((tx - tileX) * TILE_SIZE);
            const int sy = centerY + (int)lround((ty - tileY) * TILE_SIZE);
            if (sx >= viewWidth() || sy >= canvasHeight() || sx + TILE_PX <= 0 || sy + TILE_PX <= 0) continue;
            const int slot = acquireTileSlot(_zoomLevel, tx, ty);
            if (slot < 0) continue;
            blitSlot(slot, sx, sy);
            ++drawn;
        }
    }
    }

    // The scale bar and the action buttons are screen fixed and live on the
    // display (drawFixedOverlays), not in this scrollable canvas.
#if MONOMESH_HAS_LORA
    drawNodes(latRad, mpp);
    drawWaypoints(latRad, mpp);
#endif

    // Hint when there is really nothing to show. Only painted on a full compose: a
    // strip repaint must not re-draw a message that belongs to a different area.
    if (full && drawn == 0) {
        char hint[80];
        if (!StorageManager::getInstance().isSdMounted()) {
            snprintf(hint, sizeof(hint), "Insert the MicroSD with /maps or /tiles");
        } else if (_zooms.empty()) {
            snprintf(hint, sizeof(hint), "No map on SD: /maps/*.mmap");
        } else {
            if (_regions.size() > 1) {
                snprintf(hint, sizeof(hint), "No map here (Z %d..%d): long-press the top bar to change map",
                         _zooms.front(), _zooms.back());
            } else {
                snprintf(hint, sizeof(hint), "No map here (Z %d..%d)", _zooms.front(), _zooms.back());
            }
        }
        _canvas.setTextColor(TFT_BLACK, TFT_WHITE);
        _canvas.setTextDatum(textdatum_t::top_center);
        _canvas.setTextSize(1);
        _canvas.drawString(hint, mapCenterX(), 6);
    }
    _canvas.clearClipRect();
    if (full) {
        ESP_LOGI("ViewMap", "composition: %d tiles, %u read from SD, %u ms (cache %u)",
                 drawn, (unsigned)(_statTileReads - readsBefore),
                 (unsigned)(millis() - tCompose), (unsigned)_statTileReads);
    }
}

// ---------------------------------------------------------------- vector

bool ViewMap::composeVectorScene(int x0, int y0, int x1, int y1) {
    if (!_canvasReady || !_useVector || !_vector.isOpen()) return false;
    const uint32_t t0 = millis();
    const uint32_t readsBefore = _vector.chunkReads();
    const size_t payloadBefore = _vector.payloadBytes();

    // Fill/label workspace: the rasteriser keeps its edge lists here (heap, not
    // the 16 KB loop stack) - see the arena row of budget D6.
    static constexpr size_t kScratchBytes = 64 * 1024;
    if (!_vecScratch) {
        _vecScratch = (uint8_t*)heap_caps_malloc(kScratchBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!_vecScratch) {
            ESP_LOGE("ViewMap", "vector scratch not allocated");
            return false;
        }
    }

    mm_canvas canvas;
    canvas.pixels = (uint8_t*)_canvas.getBuffer();
    canvas.width = viewWidth();
    canvas.height = canvasHeight();
    canvas.stride = viewWidth();
    // The clip rect is the repaint region: a full compose covers the entire canvas and a
    // pan strip is one narrow band (plan D5)
    canvas.clip.x0 = (int32_t)x0 * MM_FP_ONE;
    canvas.clip.y0 = (int32_t)y0 * MM_FP_ONE;
    // clip bounds are closed and go through mm_px(): [x0, x1) means the last
    // pixel column is x1-1, so the 24.8 upper bound must stay below x1
    canvas.clip.x1 = (int32_t)x1 * MM_FP_ONE - 256;
    canvas.clip.y1 = (int32_t)y1 * MM_FP_ONE - 256;
    canvas.scratch = _vecScratch;
    canvas.scratch_len = kScratchBytes;

    // Map layers only in the clip rect; the theme inversion goes through the
    // same fg/bg inversion the LUT applies to raster tiles.
    const bool dark = SettingsService::getInstance().getMapDarkTheme();
    mm_theme theme;
    theme.fg = dark ? 255 : 0;
    theme.bg = dark ? 0 : 255;

    // Fill the repaint region with the background first (mm_render draws the
    // layers on top; anything not covered stays background).
    _canvas.fillRect(x0, y0, x1 - x0, y1 - y0, dark ? TFT_BLACK : TFT_WHITE);

    mm_view view;
    const double n2 = pow(2.0, _zoomLevel);
    view.z = _zoomLevel;
    view.cx = (_centerLon + 180.0) / 360.0 * n2 * TILE_SIZE;
    view.cy = (1.0 - asinh(tan(_centerLat * DEG2RAD)) / M_PI) / 2.0 * n2 * TILE_SIZE;
    view.width = viewWidth();
    view.height = canvasHeight();

    // Full frames rebuild the label layout; a pan strip only redraws the cached
    // set shifted (plan D5 hysteresis: no label pop mid-gesture).
    const bool fullFrame = (x0 == 0 && y0 == 0 && x1 == viewWidth() && y1 == canvasHeight());
    const uint32_t rebuildsBefore = _labelCache.rebuilds;
    const uint32_t fillsBefore = _vector.windowFills();
    if (mm_render_view_cached_ex(_vector.map(), _vector.chunks(), &view, &canvas, &theme,
                                 &_labelCache, fullFrame ? 1 : 0) != 0) {
        ESP_LOGW("ViewMap", "vector render failed");
        return false;
    }

    // Diagnostics (plan Fase 3.5): frame time, SD traffic and memory headroom
    // are the numbers the device collaudo checks against the D6 budget.
    if (fullFrame) {
        const uint32_t heapFree = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        ESP_LOGI("ViewMap",
                 "vector frame: %u ms, %u chunk reads (%u B), %u win fills, labels %s (%u), "
                 "pinned L %u KB, preload %u KB, PSRAM free %u KB",
                 (unsigned)(millis() - t0), (unsigned)(_vector.chunkReads() - readsBefore),
                 (unsigned)(_vector.payloadBytes() - payloadBefore),
                 (unsigned)(_vector.windowFills() - fillsBefore),
                 (_labelCache.rebuilds != rebuildsBefore) ? "rebuilt" : "cached",
                 (unsigned)(_labelCache.rebuilds - rebuildsBefore),
                 (unsigned)(_vector.pinnedBytes() / 1024),
                 (unsigned)(_vector.preloadBytes() / 1024), (unsigned)(heapFree / 1024));
    }
    return true;
}

// ---------------------------------------------------------------- touch

bool ViewMap::handleTouch(const TouchEvent& ev) {
    // Taps on the controls (header button, FABs, info card) - only when the finger did not drag
    if (ev.type == TouchEventType::Click || ev.type == TouchEventType::Up) {
        const int16_t dx = ev.x - ev.startX;
        const int16_t dy = ev.y - ev.startY;
        const bool isTap = (abs(dx) < 25 && abs(dy) < 25);

        if (isTap && ev.startY >= viewTop() && ev.startY < mapTop()) {
            if (ev.durationMs >= 600) {
                // Long press: switch region (only meaningful when the card holds several .mmap files)
                if (_regions.size() > 1) {
                    openRegion((_regionIndex + 1) % _regions.size(), true);
                    centerOnPack();
                } else if (_usePack) {
                    centerOnPack();
                    toast("%s", _pack.name().c_str());
                } else {
                    toast("No other map");
                }
                ensureZoomAvailable();
                pickZoomWithTile();
                invalidateTileCache();
                requestFastRedraw();
                return true;
            }
            return true;
        }

        if (isTap && ev.startX >= fabX() && ev.startX <= fabX() + FAB_W) {
            if (ev.startY >= locationButtonY() && ev.startY <= locationButtonY() + FAB_H) {
                // "My location": where I am, or - if unknown - where the maps are
                if (!centerOnNode()) centerOnAvailableTiles();
                ensureZoomAvailable();
                pickZoomWithTile();
                requestFastRedraw();
                saveView(true);
                return true;
            }
#if MONOMESH_HAS_LORA
            if (ev.startY >= pinButtonY() && ev.startY <= pinButtonY() + FAB_H) {
                MeshService::getInstance().updateLocalPosition(_centerLat, _centerLon, 0);
                MeshService::getInstance().broadcastPosition();
                MeshService::getInstance().saveConfig();
                BSP::getInstance().click();
                requestFastRedraw();
                saveView(true);
                return true;
            }
#endif
        }

#if MONOMESH_HAS_LORA
        if (isTap && ev.startY >= cardY() && ev.startY <= cardY() + CARD_H) {
            const auto& nodes = MeshService::getInstance().getNodes();
            if (!nodes.empty()) {
                size_t idx = 0;
                for (size_t i = 0; i < nodes.size(); ++i) {
                    if (nodes[i].nodeNum == _selectedNodeNum) {
                        idx = (i + 1) % nodes.size();
                        break;
                    }
                }
                _selectedNodeNum = nodes[idx].nodeNum;
                if (nodes[idx].hasPosition && validMapCenter(nodes[idx].lat, nodes[idx].lon)) {
                    _centerLat = nodes[idx].lat;
                    _centerLon = nodes[idx].lon;
                }
                requestFastRedraw();
                saveView(false);
                return true;
            }
        }
#endif
    }

    // Drag: incremental panning while the finger moves (both axes, no more 80 px jumps).
    // Publishes are coalesced: one panel update every MIN_PUBLISH_MS (or PUBLISH_STEP_PX of
    // movement), because the e-paper refresh - not the composition - is the limit.
    if (ev.type == TouchEventType::Down) {
        _dragging = true;
        _dragX = ev.x;
        _dragY = ev.y;
        _pendingDx = _pendingDy = 0;
        return false;
    }
    if (ev.type == TouchEventType::Move) {
        if (!_dragging) {
            _dragging = true;
            _dragX = ev.startX;
            _dragY = ev.startY;
        }
        const int dx = ev.x - _dragX;
        const int dy = ev.y - _dragY;
        if (dx != 0 || dy != 0) {
            _dragX = ev.x;
            _dragY = ev.y;
            _pendingDx += dx;
            _pendingDy += dy;
            const bool bigStep = abs(_pendingDx) >= PUBLISH_STEP_PX || abs(_pendingDy) >= PUBLISH_STEP_PX;
            const bool timeUp = (uint32_t)(millis() - _lastPublishMs) >= MIN_PUBLISH_MS;
            if (bigStep || timeUp) {
                const int pdx = _pendingDx, pdy = _pendingDy;
                _pendingDx = _pendingDy = 0;
                _lastPublishMs = millis();
                panBy(pdx, pdy);
            }
        }
        return true;
    }

    // Release: a flick that produced no Move events still pans once by the whole delta
    if (ev.type == TouchEventType::Up || ev.type == TouchEventType::SwipeLeft || ev.type == TouchEventType::SwipeRight ||
        ev.type == TouchEventType::SwipeUp || ev.type == TouchEventType::SwipeDown) {
        int dx = ev.x - ev.startX;
        int dy = ev.y - ev.startY;
        const bool wasDragging = _dragging;
        _dragging = false;
        if (_pendingDx != 0 || _pendingDy != 0) {
            dx = _pendingDx;
            dy = _pendingDy;
            _pendingDx = _pendingDy = 0;
            panBy(dx, dy);
            return true;
        }
        if (!wasDragging && (abs(dx) >= 15 || abs(dy) >= 15)) {
            // Fast flick that never produced Move events: pan once by the whole delta. panBy() also
            // (re)arms the settling pass, which is what ends the 1-bit phase.
            panBy(dx, dy);
        }
        return (abs(dx) >= 15 || abs(dy) >= 15);
    }

    return false;
}

void ViewMap::draw(M5GFX& gfx) {
    if (!ensureCanvas()) return;
    drawHeader(gfx);
    composeScene(0, 0, viewWidth(), canvasHeight());
    // Put the composed map into the panel frame buffer: the full-screen refresh that
    // follows draw() sends it together with the rest of the UI.
    M5.Display.pushImage(0, mapTop(), viewWidth(), canvasHeight(), (const lgfx::grayscale_t*)_canvas.getBuffer());
    _canvasPushed = true;
    // Screen-fixed UI is drawn on the display after the push, never in the
    // scrollable canvas (see drawFixedOverlays).
    drawFixedOverlays(M5.Display);
    drawInfoCard(gfx);
    _dirtyFast = false;
    _needsSettle = false;
}

// ---------------------------------------------------------------- drawing

void ViewMap::drawHeader(M5GFX& gfx) {
    // Dot-screen bar (black text) like the other view headers.
    const int top = viewTop();
    drawAppHeaderBackground(gfx, top);

    gfx.setTextColor(TFT_BLACK);
    gfx.setTextDatum(textdatum_t::middle_left);
    gfx.setTextSize(2);
    char title[32];
    snprintf(title, sizeof(title), "MAPS  Z:%d", _zoomLevel);
    gfx.drawString(title, 18, top + VIEW_HEADER_HEIGHT / 2);

    // Centre coordinates in the same font/size as the zoom label
    char coords[40];
    snprintf(coords, sizeof(coords), "%.4f, %.4f", _centerLat, _centerLon);
    gfx.setTextDatum(textdatum_t::middle_right);
    gfx.drawString(coords, viewWidth() - 14, top + VIEW_HEADER_HEIGHT / 2);
}

void ViewMap::drawGrid(bool withCrosshair) {
    const int bottom = canvasHeight() - 1;
    for (int x = 40; x < viewWidth(); x += 80) _canvas.drawFastVLine(x, 1, bottom, TFT_LIGHTGRAY);
    for (int y = 22; y < bottom; y += 80) _canvas.drawFastHLine(0, y, viewWidth(), TFT_LIGHTGRAY);

    if (!withCrosshair) return;
    _canvas.drawFastHLine(mapCenterX() - 15, canvasCenterY(), 31, TFT_BLACK);
    _canvas.drawFastVLine(mapCenterX(), canvasCenterY() - 15, 31, TFT_BLACK);
    _canvas.drawCircle(mapCenterX(), canvasCenterY(), 8, TFT_BLACK);
}

void ViewMap::drawScaleBar(lgfx::LGFXBase& gfx) {
    const double scaleMeters = metersPerPixel() * 100.0;
    char scaleStr[24];
    if (scaleMeters >= 1000.0) snprintf(scaleStr, sizeof(scaleStr), "%.1f km", scaleMeters / 1000.0);
    else snprintf(scaleStr, sizeof(scaleStr), "%.0f m", scaleMeters);

    const int y = cardY() - 15; // display coordinates
    gfx.drawFastHLine(20, y, 100, TFT_BLACK);
    gfx.drawFastVLine(20, y - 6, 13, TFT_BLACK);
    gfx.drawFastVLine(120, y - 6, 13, TFT_BLACK);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextDatum(textdatum_t::bottom_center);
    gfx.setTextSize(1);
    gfx.drawString(scaleStr, 70, y - 6);
}

#if MONOMESH_HAS_LORA
void ViewMap::drawNodes(double latRad, double mpp) {
    const auto& nodes = MeshService::getInstance().getNodes();
    const uint32_t local = MeshService::getInstance().getLocalNodeNum();

    for (const auto& n : nodes) {
        if (!n.hasPosition || (n.lat == 0.0 && n.lon == 0.0)) continue;
        const double dEastMeters = (n.lon - _centerLon) * 111320.0 * cos(latRad);
        const double dNorthMeters = (n.lat - _centerLat) * 110540.0;
        const int px = mapCenterX() + (int)lround(dEastMeters / mpp);
        const int py = canvasCenterY() - (int)lround(dNorthMeters / mpp);
        if (px < -20 || px > 500 || py < -20 || py >= canvasHeight() + 20) continue;

        const bool isSelected = (_selectedNodeNum == n.nodeNum);
        _canvas.setTextColor(TFT_BLACK, TFT_WHITE);
        _canvas.setTextDatum(textdatum_t::top_center);
        _canvas.setTextSize(1);

        if (n.nodeNum == local) {
            if (isSelected) {
                _canvas.drawCircle(px, py, 16, TFT_BLACK);
                _canvas.drawCircle(px, py, 17, TFT_BLACK);
            }
            drawMyLocationIcon(_canvas, px, py);
            _canvas.drawString("YOU", px, py + 14);
        } else {
            if (isSelected) {
                _canvas.drawCircle(px, py, 14, TFT_BLACK);
                _canvas.drawCircle(px, py, 15, TFT_BLACK);
            }
            _canvas.fillCircle(px, py, 8, TFT_DARKGRAY);
            _canvas.fillCircle(px, py, 4, TFT_WHITE);
            char label[20];
            sanitizeDisplayText(n.shortName, label, sizeof(label));
            if (label[0] == '\0') snprintf(label, sizeof(label), "--");
            _canvas.drawString(label, px, py + 10);
        }
    }
}

void ViewMap::drawWaypoints(double latRad, double mpp) {
    const uint32_t nowUnix = BSP::getInstance().getRtcUnix();
    for (const auto& wp : MeshService::getInstance().getWaypoints()) {
        if (wp.expire != 0 && nowUnix > 1700000000UL && wp.expire < nowUnix) continue; // expired

        const double dEastMeters = (wp.lon - _centerLon) * 111320.0 * cos(latRad);
        const double dNorthMeters = (wp.lat - _centerLat) * 110540.0;
        const int px = mapCenterX() + (int)lround(dEastMeters / mpp);
        const int py = canvasCenterY() - (int)lround(dNorthMeters / mpp);
        if (px < 0 || px > viewWidth() || py < 0 || py >= canvasHeight()) continue;

        _canvas.fillRect(px - 6, py - 6, 12, 12, TFT_BLACK);
        _canvas.fillRect(px - 3, py - 3, 6, 6, TFT_WHITE);
        if (wp.name[0] != '\0') {
            _canvas.setTextColor(TFT_BLACK, TFT_WHITE);
            _canvas.setTextDatum(textdatum_t::top_center);
            _canvas.setTextSize(1);
            char wlabel[16];
            sanitizeDisplayText(wp.name, wlabel, sizeof(wlabel));
            if (wlabel[0] == '\0') snprintf(wlabel, sizeof(wlabel), "?");
            _canvas.drawString(wlabel, px, py + 8);
        }
    }
}

#endif
void ViewMap::drawMyLocationIcon(lgfx::LGFXBase& gfx, int cx, int cy) {
    // ~25% bigger than before: the icons were hard to read on the e-paper
    gfx.drawCircle(cx, cy, 13, TFT_BLACK);
    gfx.drawCircle(cx, cy, 14, TFT_BLACK);
    gfx.fillCircle(cx, cy, 4, TFT_BLACK);
    gfx.drawFastVLine(cx, cy - 20, 6, TFT_BLACK);
    gfx.drawFastVLine(cx, cy + 15, 6, TFT_BLACK);
    gfx.drawFastHLine(cx - 20, cy, 6, TFT_BLACK);
    gfx.drawFastHLine(cx + 15, cy, 6, TFT_BLACK);
}

void ViewMap::drawMapPin(lgfx::LGFXBase& gfx, int cx, int cy, bool solid) {
    const int topY = cy - 6;
    if (solid) {
        gfx.fillCircle(cx, topY, 12, TFT_BLACK);
        gfx.fillTriangle(cx - 12, topY + 1, cx + 12, topY + 1, cx, cy + 17, TFT_BLACK);
        gfx.fillCircle(cx, topY, 5, TFT_WHITE);
    } else {
        gfx.drawCircle(cx, topY, 12, TFT_BLACK);
        gfx.drawCircle(cx, topY, 11, TFT_BLACK);
        gfx.drawLine(cx - 11, topY + 2, cx, cy + 17, TFT_BLACK);
        gfx.drawLine(cx - 10, topY + 2, cx, cy + 16, TFT_BLACK);
        gfx.drawLine(cx + 11, topY + 2, cx, cy + 17, TFT_BLACK);
        gfx.drawLine(cx + 10, topY + 2, cx, cy + 16, TFT_BLACK);
        gfx.drawCircle(cx, topY, 4, TFT_BLACK);
    }
}

void ViewMap::drawActionButtons(lgfx::LGFXBase& gfx) {
#if MONOMESH_HAS_LORA
    const auto& nodes = MeshService::getInstance().getNodes();
    const uint32_t local = MeshService::getInstance().getLocalNodeNum();
    bool localPosSet = false;
    for (const auto& n : nodes) {
        if (n.nodeNum == local && n.hasPosition && (n.lat != 0.0 || n.lon != 0.0)) {
            localPosSet = true;
            break;
        }
    }
#endif
    const int yLoc = locationButtonY();   // display coordinates
#if MONOMESH_HAS_LORA
    const int yPin = pinButtonY();
#endif

    // My location (crosshair) / set position here (pin)
    gfx.fillRoundRect(fabX(), yLoc, FAB_W, FAB_H, 8, TFT_WHITE);
    gfx.drawRoundRect(fabX(), yLoc, FAB_W, FAB_H, 8, TFT_BLACK);
    gfx.drawRoundRect(fabX() + 1, yLoc + 1, FAB_W - 2, FAB_H - 2, 7, TFT_BLACK);
    drawMyLocationIcon(gfx, fabX() + FAB_W / 2, yLoc + FAB_H / 2);

#if MONOMESH_HAS_LORA
    gfx.fillRoundRect(fabX(), yPin, FAB_W, FAB_H, 8, TFT_WHITE);
    gfx.drawRoundRect(fabX(), yPin, FAB_W, FAB_H, 8, TFT_BLACK);
    gfx.drawRoundRect(fabX() + 1, yPin + 1, FAB_W - 2, FAB_H - 2, 7, TFT_BLACK);
    drawMapPin(gfx, fabX() + FAB_W / 2, yPin + FAB_H / 2, localPosSet);
#endif
}

// Draws a string clipped to maxW px at the current text size, with "..." when it does not fit:
// line1 with a 31-char long name is wider than the info card and was cut only by the screen edge.
// The text is sanitized first (mesh names and SD metadata can carry control bytes/broken UTF-8).
static void drawStringEllipsized(M5GFX& gfx, const char* text, int x, int y, int maxW) {
    char clean[128];
    sanitizeDisplayText(text, clean, sizeof(clean));
    if (gfx.textWidth(clean) <= maxW) {
        gfx.drawString(clean, x, y);
        return;
    }
    size_t len = strlen(clean);
    const int dotsW = gfx.textWidth("...");
    while (len > 0 && gfx.textWidth(clean) + dotsW > maxW) clean[--len] = '\0';
    while (len > 0 && clean[len - 1] == ' ') clean[--len] = '\0';
    snprintf(clean + len, sizeof(clean) - len, "...");
    gfx.drawString(clean, x, y);
}

void ViewMap::drawInfoCard(M5GFX& gfx) {
#if MONOMESH_HAS_LORA
    const auto& nodes = MeshService::getInstance().getNodes();
    const MeshNode* sel = MeshService::getInstance().findNode(_selectedNodeNum);
    if (!sel && !nodes.empty()) sel = &nodes[0];
#endif

    gfx.drawRoundRect(10, cardY(), viewWidth() - 20, CARD_H, 6, TFT_BLACK);
    gfx.fillRoundRect(12, cardY() + 2, viewWidth() - 24, CARD_H - 4, 4, TFT_WHITE);
    gfx.setTextColor(TFT_BLACK, TFT_WHITE);
    gfx.setTextDatum(textdatum_t::middle_left);
    gfx.setTextSize(1);

#if MONOMESH_HAS_LORA
    if (!sel) {
        char packName[64];
        sanitizeDisplayText(_usePack ? _pack.name().c_str() : "No mesh node selected", packName, sizeof(packName));
        gfx.drawString(packName[0] ? packName : "No mesh node selected",
                       22, cardY() + CARD_H / 2);
        return;
    }

    char line1[96];
    snprintf(line1, sizeof(line1), "Node: %s (%s) | SNR: %.1f dB | RSSI: %.0f dBm",
             sel->shortName, sel->longName, sel->snr, sel->rssi);
#else
    char line1[96];
    snprintf(line1, sizeof(line1), "Center: %.5f, %.5f", _centerLat, _centerLon);
#endif
    drawStringEllipsized(gfx, line1, 22, cardY() + 20, viewWidth() - 40);

    // Second line: map credits instead of the node coordinates (asked for explicitly). The .mmap
    // container carries its own attribution; the PNG tree is the OSM "Toner" style.
    char line2[96];
    if (_usePack && !_pack.attribution().empty()) {
        char attr[96];
        sanitizeDisplayText(_pack.attribution().c_str(), attr, sizeof(attr));
        snprintf(line2, sizeof(line2), "%.90s", attr);
    } else {
        snprintf(line2, sizeof(line2), "Map data (c) OpenStreetMap contributors | Toner style (Stamen)");
    }
    gfx.drawString(line2, 22, cardY() + 42);
}

void ViewMap::onKey(Keyboard::Key key) {
    if (_dragging) return;
    auto text = key.italian();
    if (text == "+" || text == "-") scrollPage(text == "+" ? -1 : 1);
    else if (key.code == 79 || key.code == 80) panBy(key.code == 79 ? -64 : 64, 0);
    else if (key.code == 81 || key.code == 82) panBy(0, key.code == 81 ? -64 : 64);
    else ViewBase::onKey(key);
}

} // namespace MonoMesh
