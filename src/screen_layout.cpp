// Main screen layouts, previews and screenshots. See screen_layout.h and docs/LAYOUTS.md.
//
// A layout never builds the screen: create_screen_main() does that, as before. At boot layoutBegin() notes
// where every element is (the built-in "standard" layout), and applying a layout puts every element back
// there first and then moves what the layout names. So a layout only has to list what it changes, and
// taking a setting out of a layout takes it back to the built-in one.
//
// Portrait: the screen is built for 600 x 450. When the display is portrait (450 x 600) the screen is
// resized to it, the built-in portrait arrangement (PORTRAIT_BASE) goes on top of Standard, and then the
// layout's own "portrait" section. A layout's "elements" are for landscape only.
//
// Only position, size, font, image scale and visibility are set here. Colours and showing and hiding
// stay with the screen code (tick_screen_main() and friends), which never moves anything, so the two
// don't fight. "visible": false sets the element's opacity to 0, which the screen code never touches.
//
// Previews: a second copy of the main screen, built on first use and never shown, holds a made-up alert.
// A layout is applied to it and it is snapshotted, so a layout can be seen before it's used, in either
// orientation, without touching the display or the alert logic (logs, lockouts).
#include "screen_layout.h"

#include <LittleFS.h>
#include <Preferences.h>
#include <atomic>
#include <mutex>
#include <string>
#include "esp_heap_caps.h"
#include "lvgl.h"
#include "ui/actions.h"
#include "ui/blinking.h"
#include "ui/fonts.h"
#include "ui/images.h"
#include "ui/screens.h"

extern "C" bool get_var_colorBars();  // utils.cpp: the Color Bars setting

namespace {

const char *LAYOUT_FILE = "/layout.json";
const size_t MAX_LAYOUT_FILE = 8192;
const int COORD_LIMIT = 1000;
const size_t MAX_WARNINGS = 24;
const lv_coord_t LANDSCAPE_W = 600, LANDSCAPE_H = 450;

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

// The objects a layout acts on: the live main screen, or the preview copy.
struct Target {
    objects_t *o;
    lv_obj_t **bars, **rows, **rowArrows;
};

typedef lv_obj_t *objects_t::*Member;

struct Element {
    const char *name;
    Member obj;
    Member twin;  // moved and styled with obj (the black overlay drawn over the mode letter)
    Kind kind;
    Box saved;
};

// x and y are relative to the element's container: bandInfo holds the bogey counter and band labels,
// arrows the three big arrows, alertTable its rows, signalBars the bars.
Element ELEMENTS[] = {
    {"frequency", &objects_t::prioalertfreq, nullptr, LABEL},
    {"statusIcons", &objects_t::status_icon_container, nullptr, PANEL},
    {"photoType", &objects_t::photo_type, nullptr, LABEL},
    {"photoIcon", &objects_t::photo_image, nullptr, IMAGE},
    {"modeName", &objects_t::mode_type, nullptr, LABEL},
    {"modeLetter", &objects_t::default_mode, &objects_t::overlay_mode, LABEL},
    {"customFreqDot", &objects_t::custom_freq_en, nullptr, LABEL},
    {"alertTable", &objects_t::alert_table, nullptr, PANEL},
    {"signalBars", &objects_t::prio_bar_container, nullptr, PANEL},
    {"arrows", &objects_t::arrow_container, nullptr, PANEL},
    {"arrowFront", &objects_t::front_arrow, nullptr, IMAGE},
    {"arrowSide", &objects_t::side_arrow, nullptr, IMAGE},
    {"arrowRear", &objects_t::rear_arrow, nullptr, IMAGE},
    {"bandInfo", &objects_t::alert_info_container, nullptr, PANEL},
    {"bogeyCount", &objects_t::bogey_count, nullptr, LABEL},
    {"bandKa", &objects_t::band_ka, nullptr, LABEL},
    {"bandK", &objects_t::band_k, nullptr, LABEL},
    {"bandX", &objects_t::band_x, nullptr, LABEL},
};

// Repeated items: item i is at (x + i * dx, y + i * dy). Bar 0 is the weakest (the bottom one by default).
enum SeriesId : uint8_t { BARS, ROWS, ROW_ARROWS };
struct Series {
    const char *element;  // the element whose settings hold this series
    const char *key;
    SeriesId id;
    int count;
    Kind kind;
    Box saved;
    lv_coord_t dx = 0, dy = 0;
};

Series SERIES[] = {
    {"signalBars", "bars", BARS, MAX_BARS, PANEL},
    {"alertTable", "rows", ROWS, MAX_ALERT_ROWS, LABEL},
    {"alertTable", "rowArrows", ROW_ARROWS, MAX_ALERT_ROWS, IMAGE},
};

lv_obj_t **seriesItems(const Target &t, SeriesId id) {
    return id == BARS ? t.bars : id == ROWS ? t.rows : t.rowArrows;
}

// The status icons sit in a row (right to left) in statusIcons, which also takes:
// "gap" (space between icons, negative overlaps them) and "iconScale" (percent).
const Member STATUS_ICONS[] = {
    &objects_t::bt_logo, &objects_t::bt_proxy_logo, &objects_t::wifi_logo, &objects_t::wifi_local_logo,
    &objects_t::wifi_localConnected, &objects_t::nav_logo_enabled, &objects_t::nav_logo_disabled, &objects_t::mute_logo,
};
lv_coord_t savedIconGap = 0;
uint16_t savedIconZoom = LV_IMG_ZOOM_NONE;
lv_coord_t displayW = LANDSCAPE_W, displayH = LANDSCAPE_H;  // noted at boot: the web task doesn't touch LVGL

// The built-in portrait arrangement (450 x 600), on top of Standard; a layout's "portrait" section goes on
// top of this. Checked with previews.
const char *PORTRAIT_BASE = R"({"elements":{
    "photoType":{"x":20,"y":52},
    "bandInfo":{"x":10,"y":90},
    "arrows":{"align":"top_mid","x":15,"y":90},
    "signalBars":{"x":352,"y":100},
    "frequency":{"x":50,"y":335},
    "photoIcon":{"x":355,"y":490},
    "alertTable":{"x":10,"y":450,"w":330,"h":145,
        "rows":{"x":45,"y":2,"dy":34,"font":"alarmclock_32"},
        "rowArrows":{"x":-4,"y":4,"dy":34,"scale":70}},
    "modeLetter":{"x":17,"y":470},
    "customFreqDot":{"x":60,"y":470}
}})";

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
     R"("signalBars":{"x":438}},"portrait":{"elements":{"alertTable":{"visible":false}}}})"},
};

std::atomic<bool> captured{false};
std::atomic<bool> applyRequested{false};

// ---- reading a layout ----

// Collects what a layout can't use. Applying and checking walk a layout the same way, so the page's
// warnings are exactly what applying it skips.
struct Walk {
    JsonArray warnings;  // null when applying: then they go to the serial log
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

// A list of element settings, and what to put in front of names in warnings.
struct Section { JsonObjectConst elements; const char *prefix; };

// Names a section uses that aren't elements.
void checkNames(const Section &section, Walk &walk) {
    for (JsonPairConst kv : section.elements) {
        String path = String(section.prefix) + kv.key().c_str();
        bool known = false;
        for (const Element &e : ELEMENTS) if (strcmp(e.name, kv.key().c_str()) == 0) { known = true; break; }
        if (!known) walk.warn(path, "unknown element");
        else if (!kv.value().is<JsonObjectConst>()) walk.warn(path, "expected an object");
    }
}

// Reads the sections in order, each on top of the last, and applies the result to target (when given).
void walkSections(const Section *sections, size_t n, Walk &walk, const Target *target) {
    for (size_t i = 0; i < n; i++) checkNames(sections[i], walk);

    for (Element &e : ELEMENTS) {
        Box box = e.saved;
        lv_coord_t gap = savedIconGap;
        uint16_t iconZoom = savedIconZoom;
        const bool isStatus = strcmp(e.name, "statusIcons") == 0;

        for (size_t i = 0; i < n; i++) {
            JsonObjectConst spec = sections[i].elements[e.name];
            for (JsonPairConst kv : spec) {
                const char *key = kv.key().c_str();
                String path = String(sections[i].prefix) + e.name + "." + key;
                if (readBoxKey(key, kv.value(), e.kind, false, box, path, walk)) continue;
                if (isStatus && !strcmp(key, "gap")) { readCoord(kv.value(), gap, path, walk); continue; }
                if (isStatus && !strcmp(key, "iconScale")) { readScale(kv.value(), iconZoom, path, walk); continue; }
                bool isSeries = false;
                for (const Series &s : SERIES) if (!strcmp(s.element, e.name) && !strcmp(s.key, key)) isSeries = true;
                if (!isSeries) walk.warn(path, "not a setting of this element");
            }
        }

        if (target) {
            lv_obj_t *obj = target->o->*e.obj;
            applyBox(obj, box, e.kind, false);
            if (e.twin) applyBox(target->o->*e.twin, box, e.kind, false);
            if (isStatus && obj) {
                lv_obj_set_style_pad_column(obj, gap, LV_PART_MAIN | LV_STATE_DEFAULT);
                for (Member icon : STATUS_ICONS) if (target->o->*icon) lv_img_set_zoom(target->o->*icon, iconZoom);
            }
        }
    }

    for (Series &s : SERIES) {
        Box box = s.saved;
        lv_coord_t dx = s.dx, dy = s.dy;
        for (size_t i = 0; i < n; i++) {
            JsonVariantConst raw = sections[i].elements[s.element][s.key];
            String base = String(sections[i].prefix) + s.element + "." + s.key;
            if (!raw.isNull() && !raw.is<JsonObjectConst>()) walk.warn(base, "expected an object");
            for (JsonPairConst kv : raw.as<JsonObjectConst>()) {
                const char *key = kv.key().c_str();
                String path = base + "." + key;
                if (readBoxKey(key, kv.value(), s.kind, true, box, path, walk)) continue;
                if (!strcmp(key, "dx")) readCoord(kv.value(), dx, path, walk);
                else if (!strcmp(key, "dy")) readCoord(kv.value(), dy, path, walk);
                else walk.warn(path, "not a setting of this series");
            }
        }
        if (target) {
            lv_obj_t **items = seriesItems(*target, s.id);
            for (int i = 0; i < s.count; i++) {
                Box item = box;
                item.x = box.x + i * dx;
                item.y = box.y + i * dy;
                applyBox(items[i], item, s.kind, true);
            }
        }
    }
}

// LVGL 8 doesn't resize screens (lv_obj_set_size() leaves an object without a parent alone): a screen
// keeps the display's size from when it was made. The preview screen is drawn in either orientation, so
// set its area directly; applying a layout then aligns every element on it again.
void setScreenSize(lv_obj_t *screen, lv_coord_t w, lv_coord_t h) {
    if (lv_obj_get_width(screen) == w && lv_obj_get_height(screen) == h) return;
    lv_area_set(&screen->coords, 0, 0, w - 1, h - 1);
    lv_obj_invalidate(screen);
}

// Puts a layout on a screen of the given size: landscape from Standard and the layout's elements,
// portrait from Standard, the built-in portrait arrangement and the layout's portrait section.
void applyLayout(const Target &target, JsonObjectConst layout, lv_coord_t w, lv_coord_t h, Walk &walk) {
    setScreenSize(target.o->main, w, h);
    // The main screen never scrolls: without this, an element hanging over an edge draws a scrollbar.
    lv_obj_clear_flag(target.o->main, LV_OBJ_FLAG_SCROLLABLE);
    if (h > w) {
        JsonDocument base(&psramAllocator);
        deserializeJson(base, PORTRAIT_BASE);
        const Section sections[] = {
            {base["elements"].as<JsonObjectConst>(), "built-in portrait: "},
            {layout["portrait"]["elements"].as<JsonObjectConst>(), "portrait."},
        };
        walkSections(sections, 2, walk, &target);
    } else {
        const Section sections[] = {{layout["elements"].as<JsonObjectConst>(), ""}};
        walkSections(sections, 1, walk, &target);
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
    JsonVariantConst portrait = layout["portrait"];
    if (!portrait.isNull() && !portrait.is<JsonObjectConst>()) { error = "\"portrait\" must be an object"; return false; }
    JsonVariantConst portraitElements = portrait["elements"];
    if (!portraitElements.isNull() && !portraitElements.is<JsonObjectConst>()) {
        error = "\"portrait.elements\" must be an object";
        return false;
    }
    return true;
}

// Reads a layout by id ("custom" is the file) into doc. Anything unusable becomes Standard ({}).
void loadLayout(const String &id, JsonDocument &doc) {
    DeserializationError err;
    if (id == "custom") {
        File f = LittleFS.open(LAYOUT_FILE, "r");
        if (!f || f.size() > MAX_LAYOUT_FILE) err = DeserializationError::InvalidInput;
        else err = deserializeJson(doc, f);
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
}

Target liveTarget() { return {&objects, signal_bars, alert_rows, alert_directions}; }

void applyActiveLayout() {
    String id = layoutActive();
    JsonDocument doc(&psramAllocator);
    loadLayout(id, doc);
    Walk walk{JsonArray()};
    unsigned long start = millis();
    applyLayout(liveTarget(), doc.as<JsonObjectConst>(), displayW, displayH, walk);
    lv_obj_invalidate(objects.main);
    Serial.printf("[layout] applied %s (%s, %u skipped) in %lu ms\n", id.c_str(),
                  displayH > displayW ? "portrait" : "landscape", (unsigned)walk.count, millis() - start);
}

// ---- previews ----

objects_t previewObjects;
lv_obj_t *previewBars[MAX_BARS], *previewRows[MAX_ALERT_ROWS], *previewRowArrows[MAX_ALERT_ROWS];
bool previewBuilt = false;

// create_screen_main() fills in the globals (objects, the bar and row arrays, the blinking list): build a
// second screen with it, keep what it made, and put the live screen's back.
void buildPreview() {
    objects_t live = objects;
    lv_obj_t *bars[MAX_BARS], *rows[MAX_ALERT_ROWS], *rowArrows[MAX_ALERT_ROWS], *blinks[MAX_BLINK_IMAGES];
    memcpy(bars, signal_bars, sizeof bars);
    memcpy(rows, alert_rows, sizeof rows);
    memcpy(rowArrows, alert_directions, sizeof rowArrows);
    memcpy(blinks, blink_images, sizeof blinks);

    create_screen_main();

    previewObjects = objects;
    memcpy(previewBars, signal_bars, sizeof previewBars);
    memcpy(previewRows, alert_rows, sizeof previewRows);
    memcpy(previewRowArrows, alert_directions, sizeof previewRowArrows);

    objects = live;
    memcpy(signal_bars, bars, sizeof bars);
    memcpy(alert_rows, rows, sizeof rows);
    memcpy(alert_directions, rowArrows, sizeof rowArrows);
    memcpy(blink_images, blinks, sizeof blinks);
    previewBuilt = true;
}

void showObj(lv_obj_t *obj, bool show) {
    if (!obj) return;
    if (show) lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
}

// The made-up alert: Ka 34.700 photo radar ahead and behind, strength 5 of 6, three bogeys, two more
// alerts in the table. Everything a layout can place shows, except the idle-only mode name and letter.
void fillPreview() {
    objects_t &p = previewObjects;
    lv_label_set_text(p.prioalertfreq, "34.700");
    lv_obj_set_style_text_color(p.prioalertfreq, lv_color_hex(default_color), LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_label_set_text(p.bogey_count, "3");
    showObj(p.bogey_count, true);
    showObj(p.band_ka, true);
    showObj(p.band_k, true);
    showObj(p.band_x, true);
    showObj(p.front_arrow, true);
    showObj(p.side_arrow, false);
    showObj(p.rear_arrow, true);
    for (int i = 0; i < MAX_BARS; i++) {
        const uint32_t color = get_var_colorBars() ? get_bar_color(i) : default_color;
        lv_obj_set_style_bg_color(previewBars[i], lv_color_hex(color), LV_PART_MAIN | LV_STATE_DEFAULT);
        showObj(previewBars[i], i < 5);
    }
    static const char *const freqs[] = {"24.150", "10.525"};
    static const lv_img_dsc_t *const arrows[] = {&img_small_arrow_front, &img_small_arrow_rear};
    showObj(p.alert_table, true);
    for (int i = 0; i < MAX_ALERT_ROWS; i++) {
        const bool used = i < 2;
        if (used) {
            lv_label_set_text(previewRows[i], freqs[i]);
            lv_img_set_src(previewRowArrows[i], arrows[i]);
        }
        showObj(previewRows[i], used);
        showObj(previewRowArrows[i], used);
    }
    lv_label_set_text(p.photo_type, "DRIVESAFE TYPE 2");
    showObj(p.photo_type, true);
    showObj(p.photo_image, true);
    for (lv_obj_t *obj : {p.mode_type, p.default_mode, p.overlay_mode, p.custom_freq_en}) showObj(obj, false);
    for (Member icon : STATUS_ICONS) showObj(p.*icon, false);
    showObj(p.bt_logo, true);
    showObj(p.wifi_logo, true);
}

std::mutex previewMutex;
std::string previewLayout;  // the layout to preview, as JSON (from the web task)
bool previewPortrait = false;

// Renders the preview screen for the requested layout; returns the screen to snapshot.
lv_obj_t *preparePreview() {
    std::string json;
    bool portrait;
    {
        std::lock_guard<std::mutex> lock(previewMutex);
        json = previewLayout;
        portrait = previewPortrait;
    }
    if (!previewBuilt) {
        unsigned long start = millis();
        buildPreview();
        Serial.printf("[layout] preview screen built in %lu ms\n", millis() - start);
    }
    fillPreview();
    JsonDocument doc(&psramAllocator);
    String shapeError;
    if (deserializeJson(doc, json) || !layoutShapeOk(doc.as<JsonVariantConst>(), shapeError)) {
        doc.clear();
        doc.to<JsonObject>();
    }
    Walk walk{JsonArray()};
    Target target{&previewObjects, previewBars, previewRows, previewRowArrows};
    applyLayout(target, doc.as<JsonObjectConst>(), portrait ? LANDSCAPE_H : LANDSCAPE_W,
                portrait ? LANDSCAPE_W : LANDSCAPE_H, walk);
    lv_obj_update_layout(previewObjects.main);
    return previewObjects.main;
}

// ---- where things are on the preview, for dragging them on the page ----

bool shownOnScreen(lv_obj_t *obj) {
    for (; obj; obj = lv_obj_get_parent(obj)) {
        if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) return false;
        if (lv_obj_get_style_opa(obj, LV_PART_MAIN) == LV_OPA_TRANSP) return false;
    }
    return true;
}

// The area an object is drawn in: an image's scale is drawn around its pivot, outside its own area.
void drawnArea(lv_obj_t *obj, Kind kind, lv_area_t &a) {
    lv_obj_get_coords(obj, &a);
    if (kind != IMAGE) return;
    const int32_t zoom = lv_img_get_zoom(obj);
    if (zoom == LV_IMG_ZOOM_NONE) return;
    lv_point_t pivot;
    lv_img_get_pivot(obj, &pivot);
    const lv_coord_t x = a.x1, y = a.y1, w = lv_area_get_width(&a), h = lv_area_get_height(&a);
    a.x1 = x + pivot.x - pivot.x * zoom / LV_IMG_ZOOM_NONE;
    a.y1 = y + pivot.y - pivot.y * zoom / LV_IMG_ZOOM_NONE;
    a.x2 = x + pivot.x + (w - pivot.x) * zoom / LV_IMG_ZOOM_NONE - 1;
    a.y2 = y + pivot.y + (h - pivot.y) * zoom / LV_IMG_ZOOM_NONE - 1;
}

const char *elementOf(const Target &t, lv_obj_t *obj) {
    if (obj) for (const Element &e : ELEMENTS) if (t.o->*e.obj == obj) return e.name;
    return "";
}

// One element, or a series (key set) as one block: its current x and y (what the layout sets), the
// element it's inside, and the area it covers on the screen if any of it shows.
void addBox(JsonArray out, const Target &t, const char *name, const char *key, lv_obj_t *const *items, int count,
            Kind kind) {
    if (!items[0]) return;
    lv_area_t all;
    bool any = false;
    for (int i = 0; i < count; i++) {
        if (!items[i] || !shownOnScreen(items[i])) continue;
        lv_area_t a;
        drawnArea(items[i], kind, a);
        if (any) _lv_area_join(&all, &all, &a);
        else all = a;
        any = true;
    }
    JsonObject o = out.add<JsonObject>();
    o["n"] = name;
    if (key) o["k"] = key;
    o["p"] = key ? name : elementOf(t, lv_obj_get_parent(items[0]));
    o["x"] = lv_obj_get_style_x(items[0], LV_PART_MAIN);
    o["y"] = lv_obj_get_style_y(items[0], LV_PART_MAIN);
    o["s"] = any;
    if (any) {
        JsonArray a = o["a"].to<JsonArray>();
        a.add(all.x1);
        a.add(all.y1);
        a.add(all.x2);
        a.add(all.y2);
    }
}

std::string previewBoxes() {
    const Target t{&previewObjects, previewBars, previewRows, previewRowArrows};
    JsonDocument doc(&psramAllocator);
    JsonArray out = doc.to<JsonArray>();
    for (const Element &e : ELEMENTS) {
        lv_obj_t *obj = t.o->*e.obj;
        addBox(out, t, e.name, nullptr, &obj, 1, e.kind);
    }
    for (const Series &s : SERIES) addBox(out, t, s.element, s.key, seriesItems(t, s.id), s.count, s.kind);
    std::string json;
    serializeJson(doc, json);
    return json;
}

}  // namespace

// ---- layouts: public ----

void layoutBegin() {
    for (Element &e : ELEMENTS) e.saved = captureBox(objects.*e.obj, e.kind);
    Target live = liveTarget();
    for (Series &s : SERIES) {
        lv_obj_t **items = seriesItems(live, s.id);
        s.saved = captureBox(items[0], s.kind);
        if (s.count > 1 && items[1]) {
            s.dx = lv_obj_get_style_x(items[1], LV_PART_MAIN) - s.saved.x;
            s.dy = lv_obj_get_style_y(items[1], LV_PART_MAIN) - s.saved.y;
        }
    }
    displayW = lv_disp_get_hor_res(NULL);
    displayH = lv_disp_get_ver_res(NULL);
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
        if (strcmp(key, "version") && strcmp(key, "name") && strcmp(key, "elements") && strcmp(key, "portrait"))
            warnings.add(String(key) + ": unknown key (a layout has version, name, elements and portrait)");
    }
    for (JsonPairConst kv : layout["portrait"].as<JsonObjectConst>()) {
        if (strcmp(kv.key().c_str(), "elements"))
            warnings.add(String("portrait.") + kv.key().c_str() + ": unknown key (portrait has elements)");
    }
    Walk walk{warnings};
    // Each section on its own, so every mistake is reported once, with where it is.
    const Section landscape[] = {{layout["elements"].as<JsonObjectConst>(), ""}};
    walkSections(landscape, 1, walk, nullptr);
    const Section portrait[] = {{layout["portrait"]["elements"].as<JsonObjectConst>(), "portrait."}};
    walkSections(portrait, 1, walk, nullptr);
    if (walk.count > MAX_WARNINGS) warnings.add(String(walk.count - MAX_WARNINGS) + " more");
    return true;
}

bool layoutLoadForPreview(const String &id, JsonDocument &doc) {
    if (id != "custom" && !presetById(id)) return false;
    if (id == "custom" && !layoutHasCustom()) return false;
    loadLayout(id, doc);
    return true;
}

void layoutDescribe(JsonObject out) {
    out["active"] = layoutActive();
    out["orientation"] = displayH > displayW ? "portrait" : "landscape";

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
    out["screen"]["w"] = displayW;
    out["screen"]["h"] = displayH;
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
    // Portrait: what the built-in portrait arrangement changes (everything else is as in landscape).
    JsonDocument portrait;
    deserializeJson(portrait, PORTRAIT_BASE);
    standard["portrait"] = portrait;
}

// ---- screenshots ----
//
// Format: "V1SS", width and height (uint16 little endian), flags (bit 0: the two bytes of each pixel are
// swapped, LV_COLOR_16_SWAP), one spare byte, then RGB565 pixels row by row in packets. A packet starts
// with a control byte c: c < 128 means c + 1 pixels follow as they are; c >= 128 means the one pixel that
// follows is repeated (c & 0x7F) + 2 times. The screen is mostly black, so 540 KB of pixels comes to a few
// tens of KB.
//
// A preview has flag bit 1 set and, after the pixels, "BOXS", a length (uint16 little endian) and that many
// bytes of JSON: where each element is (previewBoxes()), so the page can drag them.

namespace {
std::mutex shotMutex;
std::atomic<int> shotState{SCREENSHOT_NONE};
std::atomic<bool> shotIsPreview{false};
std::atomic<uint32_t> shotRequests{0};  // a request during a shot makes it go round again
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
    shotIsPreview = false;
    shotRequests++;
    shotState = SCREENSHOT_PENDING;
}

void layoutRequestPreview(JsonVariantConst layout, bool portrait) {
    std::string json;
    serializeJson(layout, json);
    {
        std::lock_guard<std::mutex> lock(previewMutex);
        previewLayout = std::move(json);
        previewPortrait = portrait;
    }
    shotIsPreview = true;
    shotRequests++;
    shotState = SCREENSHOT_PENDING;
}

void screenshotPoll() {
    if (shotState.load() != SCREENSHOT_PENDING || !captured) return;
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
    const uint32_t request = shotRequests.load();
    const bool preview = shotIsPreview.load();
    lv_obj_t *screen = preview ? preparePreview() : lv_scr_act();
    std::string boxes = preview ? previewBoxes() : std::string();
    if (boxes.size() > 0xFFFF) boxes.clear();
    lv_img_dsc_t *snap = lv_snapshot_take(screen, LV_IMG_CF_TRUE_COLOR);
    if (!snap) {
        Serial.println("[screenshot] no memory for the snapshot");
        shotState = SCREENSHOT_FAILED;
        return;
    }
    const uint16_t w = snap->header.w, h = snap->header.h;
    const size_t worst = 10 + (size_t)w * h * 2 + ((size_t)w * h + 127) / 128 + 6 + boxes.size();
    uint8_t *buf = (uint8_t *)heap_caps_malloc(worst, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t len = 0;
    if (buf) {
        len = encodeScreenshot((const uint16_t *)snap->data, w, h, buf);
        if (!boxes.empty()) {
            buf[8] |= 2;
            memcpy(buf + len, "BOXS", 4);
            buf[len + 4] = boxes.size() & 0xFF;
            buf[len + 5] = boxes.size() >> 8;
            memcpy(buf + len + 6, boxes.data(), boxes.size());
            len += 6 + boxes.size();
        }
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
    // A new request came in while this one was being taken: stay pending and take that one next loop.
    if (shotRequests.load() == request) shotState = SCREENSHOT_READY;
    Serial.printf("[screenshot] %s %ux%u, %u bytes, %lu ms\n", preview ? "preview" : "screen", w, h, (unsigned)len,
                  millis() - start);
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
