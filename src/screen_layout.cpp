// Main screen layouts and screenshots. See screen_layout.h and docs/LAYOUTS.md.
//
// A layout never builds the screen: create_screen_main() does that, as before. At boot layoutBegin() notes
// where every element is (the built-in "standard" layout), and applying a layout puts every element back
// there first and then moves what the layout names. So a layout only has to list what it changes, and
// taking a setting out of a layout takes it back to the built-in one.
//
// Only position, size, font, image scale and visibility are set here. Colours and showing and hiding
// stay with the screen code (tick_screen_main() and friends), which never moves anything, so the two
// don't fight. "visible": false sets the element's opacity to 0, which the screen code never touches.
#include "screen_layout.h"

#include <LittleFS.h>
#include <Preferences.h>
#include <atomic>
#include <mutex>
#include "esp_heap_caps.h"
#include "lvgl.h"
#include "ui/actions.h"
#include "ui/fonts.h"
#include "ui/screens.h"

namespace {

const char *LAYOUT_FILE = "/layout.json";
const size_t MAX_LAYOUT_FILE = 8192;
const int COORD_LIMIT = 1000;
const size_t MAX_WARNINGS = 24;

// Layout documents go in PSRAM: internal RAM is the scarce kind on this board.
struct PsramAllocator : ArduinoJson::Allocator {
    void *allocate(size_t size) override { return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
    void deallocate(void *ptr) override { heap_caps_free(ptr); }
    void *reallocate(void *ptr, size_t size) override {
        return heap_caps_realloc(ptr, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
} psramAllocator;

struct FontName { const char *name; const lv_font_t *font; bool fullAscii; };
// alarmclock_112 and _128 hold only . / digits : A-Z c u (the frequency, bogey counter and mode letter).
const FontName FONTS[] = {
    {"alarmclock_32", &ui_font_alarmclock_32, true},
    {"alarmclock_36", &ui_font_alarmclock_36, true},
    {"alarmclock_48", &ui_font_alarmclock_48, true},
    {"alarmclock_96", &ui_font_alarmclock_96, true},
    {"alarmclock_112", &ui_font_alarmclock_112, false},
    {"alarmclock_128", &ui_font_alarmclock_128, false},
    {"noto_speed_32", &ui_font_noto_speed_32, true},
    {"noto_speed_36", &ui_font_noto_speed_36, true},
    {"montserrat_12", &lv_font_montserrat_12, true},
    {"montserrat_14", &lv_font_montserrat_14, true},
    {"montserrat_16", &lv_font_montserrat_16, true},
    {"montserrat_24", &lv_font_montserrat_24, true},
    {"montserrat_32", &lv_font_montserrat_32, true},
    {"montserrat_36", &lv_font_montserrat_36, true},
};

struct AlignName { const char *name; lv_align_t align; };
const AlignName ALIGNS[] = {
    {"top_left", LV_ALIGN_TOP_LEFT},       {"top_mid", LV_ALIGN_TOP_MID},
    {"top_right", LV_ALIGN_TOP_RIGHT},     {"left_mid", LV_ALIGN_LEFT_MID},
    {"center", LV_ALIGN_CENTER},           {"right_mid", LV_ALIGN_RIGHT_MID},
    {"bottom_left", LV_ALIGN_BOTTOM_LEFT}, {"bottom_mid", LV_ALIGN_BOTTOM_MID},
    {"bottom_right", LV_ALIGN_BOTTOM_RIGHT},
};

// What an element is decides which settings it takes: every element takes x, y, align and visible;
// a panel (a container or a plain box) also takes w and h, a label takes font, an image takes scale.
enum Kind : uint8_t { PANEL, LABEL, IMAGE };

struct Box {
    lv_coord_t x = 0, y = 0, w = LV_SIZE_CONTENT, h = LV_SIZE_CONTENT;
    lv_align_t align = LV_ALIGN_TOP_LEFT;
    const lv_font_t *font = nullptr;
    uint16_t zoom = LV_IMG_ZOOM_NONE;
    bool visible = true;
};

struct Element {
    const char *name;
    lv_obj_t **obj;
    lv_obj_t **twin;  // moved and styled with obj (the black overlay drawn over the mode letter)
    Kind kind;
    Box saved;
};

// x and y are relative to the element's container: bandInfo holds the bogey counter and band labels,
// arrows the three big arrows, alertTable its rows, signalBars the bars.
Element ELEMENTS[] = {
    {"frequency", &objects.prioalertfreq, nullptr, LABEL},
    {"statusIcons", &objects.status_icon_container, nullptr, PANEL},
    {"photoType", &objects.photo_type, nullptr, LABEL},
    {"photoIcon", &objects.photo_image, nullptr, IMAGE},
    {"modeName", &objects.mode_type, nullptr, LABEL},
    {"modeLetter", &objects.default_mode, &objects.overlay_mode, LABEL},
    {"customFreqDot", &objects.custom_freq_en, nullptr, LABEL},
    {"alertTable", &objects.alert_table, nullptr, PANEL},
    {"signalBars", &objects.prio_bar_container, nullptr, PANEL},
    {"arrows", &objects.arrow_container, nullptr, PANEL},
    {"arrowFront", &objects.front_arrow, nullptr, IMAGE},
    {"arrowSide", &objects.side_arrow, nullptr, IMAGE},
    {"arrowRear", &objects.rear_arrow, nullptr, IMAGE},
    {"bandInfo", &objects.alert_info_container, nullptr, PANEL},
    {"bogeyCount", &objects.bogey_count, nullptr, LABEL},
    {"bandKa", &objects.band_ka, nullptr, LABEL},
    {"bandK", &objects.band_k, nullptr, LABEL},
    {"bandX", &objects.band_x, nullptr, LABEL},
};

// Repeated items: item i is at (x + i * dx, y + i * dy). Bar 0 is the weakest (the bottom one by default).
struct Series {
    const char *element;  // the element whose settings hold this series
    const char *key;
    lv_obj_t **items;
    int count;
    Kind kind;
    Box saved;
    lv_coord_t dx = 0, dy = 0;
};

Series SERIES[] = {
    {"signalBars", "bars", signal_bars, MAX_BARS, PANEL},
    {"alertTable", "rows", alert_rows, MAX_ALERT_ROWS, LABEL},
    {"alertTable", "rowArrows", alert_directions, MAX_ALERT_ROWS, IMAGE},
};

// The status icons sit in a row (right to left) in statusIcons, which also takes:
// "gap" (space between icons, negative overlaps them) and "iconScale" (percent).
lv_obj_t **const STATUS_ICONS[] = {
    &objects.bt_logo, &objects.bt_proxy_logo, &objects.wifi_logo, &objects.wifi_local_logo,
    &objects.wifi_localConnected, &objects.nav_logo_enabled, &objects.nav_logo_disabled, &objects.mute_logo,
};
lv_coord_t savedIconGap = 0;
lv_coord_t screenW = 0, screenH = 0;  // noted at boot: the web task doesn't touch LVGL
uint16_t savedIconZoom = LV_IMG_ZOOM_NONE;

struct Preset { const char *id; const char *name; const char *json; };
// Checked with screenshots in display test mode (alerts with and without the table, photo radar).
const Preset PRESETS[] = {
    {"standard", "Standard", "{}"},
    // Bars, bogey counter and bands on the right, the alert table on the left.
    {"mirrored", "Mirrored",
     R"({"version":1,"name":"Mirrored","elements":{"alertTable":{"x":10},"signalBars":{"x":438},)"
     R"("bandInfo":{"x":508},"arrows":{"x":24}}})"},
    // No alert table: the arrows in the middle, the bars mirrored to the right of them.
    {"clean", "Clean (no alert table)",
     R"({"version":1,"name":"Clean","elements":{"alertTable":{"visible":false},"arrows":{"x":0},)"
     R"("signalBars":{"x":438}}})"},
};

std::atomic<bool> captured{false};
std::atomic<bool> applyRequested{false};

// ---- reading a layout ----

// Collects what a layout can't use. Applying and checking walk a layout the same way, so the page's
// warnings are exactly what applying it skips.
struct Walk {
    bool apply;
    JsonArray warnings;  // may be null (applying at boot)
    size_t count = 0;

    void warn(const String &path, const char *problem) {
        count++;
        if (!warnings.isNull() && warnings.size() < MAX_WARNINGS) warnings.add(path + ": " + problem);
        else if (warnings.isNull()) Serial.printf("[layout] %s: %s\n", path.c_str(), problem);
    }
};

bool readCoord(JsonVariantConst v, lv_coord_t &out, const String &path, Walk &walk) {
    if (v.is<int>() && abs(v.as<int>()) <= COORD_LIMIT) { out = v.as<int>(); return true; }
    walk.warn(path, "expected a whole number from -1000 to 1000");
    return false;
}

bool readSize(JsonVariantConst v, lv_coord_t &out, const String &path, Walk &walk) {
    if (v.is<const char *>() && strcmp(v.as<const char *>(), "content") == 0) { out = LV_SIZE_CONTENT; return true; }
    if (v.is<int>() && v.as<int>() >= 0 && v.as<int>() <= COORD_LIMIT) { out = v.as<int>(); return true; }
    walk.warn(path, "expected a whole number from 0 to 1000, or \"content\"");
    return false;
}

const FontName *fontByName(const char *name) {
    if (!name) return nullptr;
    for (const FontName &f : FONTS) if (strcmp(f.name, name) == 0) return &f;
    return nullptr;
}

const char *fontName(const lv_font_t *font) {
    for (const FontName &f : FONTS) if (f.font == font) return f.name;
    return nullptr;
}

const char *alignName(lv_align_t align) {
    for (const AlignName &a : ALIGNS) if (a.align == align) return a.name;
    return "top_left";
}

bool readFont(JsonVariantConst v, const lv_font_t *&out, const String &path, Walk &walk) {
    const FontName *f = fontByName(v.as<const char *>());
    if (f) { out = f->font; return true; }
    walk.warn(path, "unknown font (see the font list on the Layout page)");
    return false;
}

bool readScale(JsonVariantConst v, uint16_t &zoom, const String &path, Walk &walk) {
    if (v.is<int>() && v.as<int>() >= 10 && v.as<int>() <= 400) {
        zoom = (uint16_t)((v.as<int>() * LV_IMG_ZOOM_NONE + 50) / 100);
        return true;
    }
    walk.warn(path, "expected a percentage from 10 to 400");
    return false;
}

bool readAlign(JsonVariantConst v, lv_align_t &out, const String &path, Walk &walk) {
    const char *name = v.as<const char *>();
    if (name) for (const AlignName &a : ALIGNS) if (strcmp(a.name, name) == 0) { out = a.align; return true; }
    walk.warn(path, "expected top_left, top_mid, top_right, left_mid, center, right_mid, bottom_left, bottom_mid or bottom_right");
    return false;
}

// One setting of an element or series. Returns false if the key isn't one this kind takes.
bool readBoxKey(const char *key, JsonVariantConst v, Kind kind, bool series, Box &box, const String &path, Walk &walk) {
    if (!strcmp(key, "x")) readCoord(v, box.x, path, walk);
    else if (!strcmp(key, "y")) readCoord(v, box.y, path, walk);
    else if (!series && !strcmp(key, "align")) readAlign(v, box.align, path, walk);
    else if (!series && !strcmp(key, "visible")) {
        if (v.is<bool>()) box.visible = v.as<bool>();
        else walk.warn(path, "expected true or false");
    }
    else if (kind == PANEL && !strcmp(key, "w")) readSize(v, box.w, path, walk);
    else if (kind == PANEL && !strcmp(key, "h")) readSize(v, box.h, path, walk);
    else if (kind == LABEL && !strcmp(key, "font")) readFont(v, box.font, path, walk);
    else if (kind == IMAGE && !strcmp(key, "scale")) readScale(v, box.zoom, path, walk);
    else return false;
    return true;
}

void applyBox(lv_obj_t *obj, const Box &box, Kind kind, bool series) {
    if (!obj) return;
    lv_obj_align(obj, box.align, box.x, box.y);
    if (kind == PANEL) lv_obj_set_size(obj, box.w, box.h);
    if (kind == LABEL && box.font) lv_obj_set_style_text_font(obj, box.font, LV_PART_MAIN | LV_STATE_DEFAULT);
    if (kind == IMAGE) lv_img_set_zoom(obj, box.zoom);
    if (series) return;
    if (box.visible) lv_obj_remove_local_style_prop(obj, LV_STYLE_OPA, LV_PART_MAIN | LV_STATE_DEFAULT);
    else lv_obj_set_style_opa(obj, LV_OPA_TRANSP, LV_PART_MAIN | LV_STATE_DEFAULT);
}

Box captureBox(lv_obj_t *obj, Kind kind) {
    Box box;
    if (!obj) return box;
    box.x = lv_obj_get_style_x(obj, LV_PART_MAIN);
    box.y = lv_obj_get_style_y(obj, LV_PART_MAIN);
    box.w = lv_obj_get_style_width(obj, LV_PART_MAIN);
    box.h = lv_obj_get_style_height(obj, LV_PART_MAIN);
    box.align = lv_obj_get_style_align(obj, LV_PART_MAIN);
    if (box.align == LV_ALIGN_DEFAULT) box.align = LV_ALIGN_TOP_LEFT;
    if (kind == LABEL) box.font = lv_obj_get_style_text_font(obj, LV_PART_MAIN);
    if (kind == IMAGE) box.zoom = lv_img_get_zoom(obj);
    return box;
}

// Walks a whole layout. With walk.apply set it moves the screen; without, it only checks.
void walkLayout(JsonObjectConst layout, Walk &walk) {
    JsonObjectConst elements = layout["elements"];

    // Names the layout uses that aren't elements.
    for (JsonPairConst kv : elements) {
        bool known = false;
        for (const Element &e : ELEMENTS) if (strcmp(e.name, kv.key().c_str()) == 0) { known = true; break; }
        if (!known) walk.warn(kv.key().c_str(), "unknown element");
        else if (!kv.value().is<JsonObjectConst>()) walk.warn(kv.key().c_str(), "expected an object");
    }

    for (Element &e : ELEMENTS) {
        Box box = e.saved;
        JsonObjectConst spec = elements[e.name];
        lv_coord_t gap = savedIconGap;
        uint16_t iconZoom = savedIconZoom;
        bool isStatus = strcmp(e.name, "statusIcons") == 0;

        for (JsonPairConst kv : spec) {
            const char *key = kv.key().c_str();
            String path = String(e.name) + "." + key;
            if (readBoxKey(key, kv.value(), e.kind, false, box, path, walk)) continue;
            if (isStatus && !strcmp(key, "gap")) { readCoord(kv.value(), gap, path, walk); continue; }
            if (isStatus && !strcmp(key, "iconScale")) { readScale(kv.value(), iconZoom, path, walk); continue; }
            bool isSeries = false;
            for (const Series &s : SERIES) if (!strcmp(s.element, e.name) && !strcmp(s.key, key)) isSeries = true;
            if (!isSeries) walk.warn(path, "not a setting of this element");
        }

        if (walk.apply) {
            applyBox(*e.obj, box, e.kind, false);
            if (e.twin) applyBox(*e.twin, box, e.kind, false);
            if (isStatus) {
                lv_obj_set_style_pad_column(*e.obj, gap, LV_PART_MAIN | LV_STATE_DEFAULT);
                for (lv_obj_t **icon : STATUS_ICONS) if (*icon) lv_img_set_zoom(*icon, iconZoom);
            }
        }
    }

    for (Series &s : SERIES) {
        Box box = s.saved;
        lv_coord_t dx = s.dx, dy = s.dy;
        JsonObjectConst spec = elements[s.element][s.key];
        if (!elements[s.element][s.key].isNull() && spec.isNull())
            walk.warn(String(s.element) + "." + s.key, "expected an object");
        for (JsonPairConst kv : spec) {
            const char *key = kv.key().c_str();
            String path = String(s.element) + "." + s.key + "." + key;
            if (readBoxKey(key, kv.value(), s.kind, true, box, path, walk)) continue;
            if (!strcmp(key, "dx")) readCoord(kv.value(), dx, path, walk);
            else if (!strcmp(key, "dy")) readCoord(kv.value(), dy, path, walk);
            else walk.warn(path, "not a setting of this series");
        }
        if (walk.apply) {
            for (int i = 0; i < s.count; i++) {
                Box item = box;
                item.x = box.x + i * dx;
                item.y = box.y + i * dy;
                applyBox(s.items[i], item, s.kind, true);
            }
        }
    }
}

const Preset *presetById(const String &id) {
    for (const Preset &p : PRESETS) if (id == p.id) return &p;
    return nullptr;
}

// The checks that make a layout unusable as a whole.
bool layoutShapeOk(JsonVariantConst layout, String &error) {
    if (!layout.is<JsonObjectConst>()) { error = "a layout is a JSON object"; return false; }
    JsonVariantConst version = layout["version"];
    if (!version.isNull() && version.as<int>() != 1) { error = "\"version\" must be 1"; return false; }
    JsonVariantConst elements = layout["elements"];
    if (!elements.isNull() && !elements.is<JsonObjectConst>()) { error = "\"elements\" must be an object"; return false; }
    return true;
}

void applyActiveLayout() {
    String id = layoutActive();
    JsonDocument doc(&psramAllocator);
    DeserializationError err;
    if (id == "custom") {
        File f = LittleFS.open(LAYOUT_FILE, "r");
        if (!f || f.size() > MAX_LAYOUT_FILE) {
            Serial.println("[layout] custom layout missing or too big, using standard");
            err = deserializeJson(doc, "{}");
        } else {
            err = deserializeJson(doc, f);
        }
        if (f) f.close();
    } else {
        const Preset *p = presetById(id);
        err = deserializeJson(doc, p ? p->json : "{}");
    }

    String shapeError;
    if (err || !layoutShapeOk(doc.as<JsonVariantConst>(), shapeError)) {
        Serial.printf("[layout] %s layout not usable (%s), using standard\n", id.c_str(),
                      err ? err.c_str() : shapeError.c_str());
        doc.clear();
        doc.to<JsonObject>();
    }

    Walk walk{true, JsonArray()};
    unsigned long start = millis();
    walkLayout(doc.as<JsonObjectConst>(), walk);
    lv_obj_invalidate(objects.main);
    Serial.printf("[layout] applied %s (%u skipped) in %lu ms\n", id.c_str(), (unsigned)walk.count, millis() - start);
}

}  // namespace

// ---- layouts: public ----

void layoutBegin() {
    for (Element &e : ELEMENTS) e.saved = captureBox(*e.obj, e.kind);
    for (Series &s : SERIES) {
        s.saved = captureBox(s.items[0], s.kind);
        if (s.count > 1 && s.items[1]) {
            s.dx = lv_obj_get_style_x(s.items[1], LV_PART_MAIN) - s.saved.x;
            s.dy = lv_obj_get_style_y(s.items[1], LV_PART_MAIN) - s.saved.y;
        }
    }
    lv_obj_update_layout(objects.main);
    screenW = lv_obj_get_width(objects.main);
    screenH = lv_obj_get_height(objects.main);
    savedIconGap = lv_obj_get_style_pad_column(objects.status_icon_container, LV_PART_MAIN);
    savedIconZoom = objects.bt_logo ? lv_img_get_zoom(objects.bt_logo) : LV_IMG_ZOOM_NONE;
    captured = true;
    applyActiveLayout();
}

void layoutPoll() {
    if (captured && applyRequested.exchange(false)) applyActiveLayout();
}

void layoutRequestApply() { applyRequested = true; }

String layoutActive() {
    Preferences p;
    p.begin("settings", true);
    String id = p.getString("layout", "standard");
    p.end();
    if (id != "custom" && !presetById(id)) id = "standard";
    return id;
}

bool layoutIsPreset(const String &id) { return presetById(id) != nullptr; }

bool layoutHasCustom() { return LittleFS.exists(LAYOUT_FILE); }

bool layoutSetActive(const String &id) {
    if (id != "custom" && !presetById(id)) return false;
    Preferences p;
    p.begin("settings", false);
    p.putString("layout", id);
    p.end();
    return true;
}

bool layoutSaveCustom(JsonVariantConst layout) {
    File f = LittleFS.open(LAYOUT_FILE, "w");
    if (!f) return false;
    size_t written = serializeJsonPretty(layout, f);
    f.close();
    return written > 0;
}

bool layoutValidate(JsonVariantConst layout, JsonArray errors, JsonArray warnings) {
    String error;
    if (!layoutShapeOk(layout, error)) { errors.add(error); return false; }
    if (measureJson(layout) > MAX_LAYOUT_FILE) { errors.add("a layout can be at most 8 KB"); return false; }
    for (JsonPairConst kv : layout.as<JsonObjectConst>()) {
        const char *key = kv.key().c_str();
        if (strcmp(key, "version") && strcmp(key, "name") && strcmp(key, "elements"))
            warnings.add(String(key) + ": unknown key (a layout has version, name and elements)");
    }
    Walk walk{false, warnings};
    walkLayout(layout.as<JsonObjectConst>(), walk);
    if (walk.count > MAX_WARNINGS) warnings.add(String(walk.count - MAX_WARNINGS) + " more");
    return true;
}

void layoutDescribe(JsonObject out) {
    out["active"] = layoutActive();

    JsonArray presets = out["presets"].to<JsonArray>();
    for (const Preset &p : PRESETS) {
        JsonObject o = presets.add<JsonObject>();
        o["id"] = p.id;
        o["name"] = p.name;
        JsonDocument doc;
        deserializeJson(doc, p.json);
        o["layout"] = doc;
    }

    File f = LittleFS.open(LAYOUT_FILE, "r");
    if (f && f.size() <= MAX_LAYOUT_FILE) {
        JsonDocument doc;
        if (!deserializeJson(doc, f)) out["custom"] = doc;
    }
    if (f) f.close();
    if (out["custom"].isNull()) out["custom"] = nullptr;

    JsonArray fonts = out["fonts"].to<JsonArray>();
    for (const FontName &font : FONTS) {
        JsonObject o = fonts.add<JsonObject>();
        o["name"] = font.name;
        o["lineHeight"] = font.font->line_height;
        o["fullAscii"] = font.fullAscii;
    }

    // The built-in positions, written out as a layout: the starting point for your own.
    if (!captured) return;
    out["screen"]["w"] = screenW;
    out["screen"]["h"] = screenH;
    JsonObject standard = out["standard"].to<JsonObject>();
    standard["version"] = 1;
    standard["name"] = "Standard";
    JsonObject elements = standard["elements"].to<JsonObject>();
    auto writeBox = [](JsonObject o, const Box &b, Kind kind, bool series) {
        o["x"] = b.x;
        o["y"] = b.y;
        if (!series) o["align"] = alignName(b.align);
        if (kind == PANEL) {
            if (b.w == LV_SIZE_CONTENT) o["w"] = "content"; else o["w"] = b.w;
            if (b.h == LV_SIZE_CONTENT) o["h"] = "content"; else o["h"] = b.h;
        }
        if (kind == LABEL && fontName(b.font)) o["font"] = fontName(b.font);
        if (kind == IMAGE) o["scale"] = (b.zoom * 100 + LV_IMG_ZOOM_NONE / 2) / LV_IMG_ZOOM_NONE;
        if (!series) o["visible"] = b.visible;
    };
    for (const Element &e : ELEMENTS) {
        JsonObject o = elements[e.name].to<JsonObject>();
        writeBox(o, e.saved, e.kind, false);
        if (!strcmp(e.name, "statusIcons")) {
            o["gap"] = savedIconGap;
            o["iconScale"] = (savedIconZoom * 100 + LV_IMG_ZOOM_NONE / 2) / LV_IMG_ZOOM_NONE;
        }
    }
    for (const Series &s : SERIES) {
        JsonObject o = elements[s.element][s.key].to<JsonObject>();
        writeBox(o, s.saved, s.kind, true);
        o["dx"] = s.dx;
        o["dy"] = s.dy;
    }
}

// ---- screenshots ----
//
// Format: "V1SS", width and height (uint16 little endian), flags (bit 0: the two bytes of each pixel are
// swapped, LV_COLOR_16_SWAP), one spare byte, then RGB565 pixels row by row in packets. A packet starts
// with a control byte c: c < 128 means c + 1 pixels follow as they are; c >= 128 means the one pixel that
// follows is repeated (c & 0x7F) + 2 times. The screen is mostly black, so 540 KB of pixels comes to a few
// tens of KB.

namespace {
std::mutex shotMutex;
std::atomic<int> shotState{SCREENSHOT_NONE};
uint8_t *shotData = nullptr;
size_t shotLength = 0;
int shotReaders = 0;

size_t encodeScreenshot(const uint16_t *px, uint16_t w, uint16_t h, uint8_t *out) {
    size_t o = 0;
    memcpy(out, "V1SS", 4); o += 4;
    out[o++] = w & 0xFF; out[o++] = w >> 8;
    out[o++] = h & 0xFF; out[o++] = h >> 8;
    out[o++] = LV_COLOR_16_SWAP ? 1 : 0;
    out[o++] = 0;
    const size_t n = (size_t)w * h;
    size_t i = 0;
    while (i < n) {
        size_t run = 1;
        while (i + run < n && run < 129 && px[i + run] == px[i]) run++;
        if (run >= 2) {
            out[o++] = 0x80 | (uint8_t)(run - 2);
            memcpy(out + o, &px[i], 2); o += 2;
            i += run;
            continue;
        }
        size_t start = i, len = 0;
        while (i < n && len < 128) {
            if (i + 1 < n && px[i + 1] == px[i]) break;
            i++;
            len++;
        }
        out[o++] = (uint8_t)(len - 1);
        memcpy(out + o, &px[start], len * 2); o += len * 2;
    }
    return o;
}
}  // namespace

void screenshotRequest() {
    int expected = shotState.load();
    if (expected != SCREENSHOT_PENDING) shotState = SCREENSHOT_PENDING;
}

void screenshotPoll() {
    if (shotState.load() != SCREENSHOT_PENDING) return;
    uint8_t *old = nullptr;
    {
        std::lock_guard<std::mutex> lock(shotMutex);
        if (shotReaders > 0) return;  // a page is still downloading the last one: try again next loop
        old = shotData;
        shotData = nullptr;
        shotLength = 0;
    }
    heap_caps_free(old);

    unsigned long start = millis();
    lv_img_dsc_t *snap = lv_snapshot_take(lv_scr_act(), LV_IMG_CF_TRUE_COLOR);
    if (!snap) {
        Serial.println("[screenshot] no memory for the snapshot");
        shotState = SCREENSHOT_FAILED;
        return;
    }
    const uint16_t w = snap->header.w, h = snap->header.h;
    const size_t worst = 10 + (size_t)w * h * 2 + ((size_t)w * h + 127) / 128;
    uint8_t *buf = (uint8_t *)heap_caps_malloc(worst, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t len = 0;
    if (buf) {
        len = encodeScreenshot((const uint16_t *)snap->data, w, h, buf);
        uint8_t *fit = (uint8_t *)heap_caps_realloc(buf, len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (fit) buf = fit;
    }
    lv_snapshot_free(snap);
    if (!buf) {
        Serial.println("[screenshot] no memory to encode it");
        shotState = SCREENSHOT_FAILED;
        return;
    }
    {
        std::lock_guard<std::mutex> lock(shotMutex);
        shotData = buf;
        shotLength = len;
    }
    shotState = SCREENSHOT_READY;
    Serial.printf("[screenshot] %ux%u, %u bytes, %lu ms\n", w, h, (unsigned)len, millis() - start);
}

ScreenshotState screenshotState() { return (ScreenshotState)shotState.load(); }

bool screenshotAcquire(const uint8_t **data, size_t *length) {
    std::lock_guard<std::mutex> lock(shotMutex);
    if (shotState.load() != SCREENSHOT_READY || !shotData) return false;
    shotReaders++;
    *data = shotData;
    *length = shotLength;
    return true;
}

void screenshotRelease() {
    std::lock_guard<std::mutex> lock(shotMutex);
    if (shotReaders > 0) shotReaders--;
}
