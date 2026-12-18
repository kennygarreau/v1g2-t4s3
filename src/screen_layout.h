#pragma once
// Main screen layouts: the built-in screen, moved and restyled by a layout in JSON (a built-in preset, or the
// user's own in /layout.json) without reflashing. See docs/LAYOUTS.md for the format.
#include <Arduino.h>
#include <ArduinoJson.h>

// Loop task only (they touch LVGL objects).
void layoutBegin();   // after ui_init() and LittleFS: note the built-in positions, apply the active layout
void layoutPoll();    // apply the active layout again if layoutRequestApply() was called

// Any task.
void layoutRequestApply();
String layoutActive();                          // "standard", another preset id, or "custom"
bool layoutSetActive(const String &id);         // false for an unknown id
bool layoutIsPreset(const String &id);
bool layoutHasCustom();                         // /layout.json exists
bool layoutSaveCustom(JsonVariantConst layout); // write /layout.json
// Check a layout: false (and the reason in errors) if it can't be used at all; anything it can't
// use (unknown names, values out of range) is listed in warnings and skipped when it's applied.
bool layoutValidate(JsonVariantConst layout, JsonArray errors, JsonArray warnings);
// Reads a preset or "custom" into doc for a preview; false if there is no such layout.
bool layoutLoadForPreview(const String &id, JsonDocument &doc);
// For the web page: active layout, presets, the custom layout, the built-in positions, fonts.
void layoutDescribe(JsonObject out);

// Screenshots of the active screen, for the layout page's preview. Loop task: screenshotPoll().
void screenshotRequest();
// Like screenshotRequest(), but of a made-up alert drawn with this layout, in portrait or landscape,
// on a screen that is never shown: the display doesn't change.
void layoutRequestPreview(JsonVariantConst layout, bool portrait);
void screenshotPoll();
// The last screenshot, run-length encoded (see screen_layout.cpp). Hold it with screenshotAcquire()
// while sending it, and give it back with screenshotRelease().
enum ScreenshotState { SCREENSHOT_NONE, SCREENSHOT_PENDING, SCREENSHOT_READY, SCREENSHOT_FAILED };
ScreenshotState screenshotState();
bool screenshotAcquire(const uint8_t **data, size_t *length);
void screenshotRelease();
