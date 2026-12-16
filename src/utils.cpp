#include "v1_config.h"
#include <ESPAsyncWebServer.h>
#include "ui/ui.h"
#include "ui/actions.h"
#include "utils.h"
#include "wifi.h"
#include "v1_packet.h"
#include "math.h"
#include "time.h"
#include "ble.h"
#include "lockouts.h"
#include <atomic>

std::string v1LogicMode = "";
std::string prioAlertFreq = "START";
std::string photoType = "";
const char* tableFreqs[MAX_ALERTS];
const char* frequency_ptrs[MAX_ALERTS];
const char* direction_ptrs[MAX_ALERTS]; 
int alertCount = 0;
int prio_bars = 0;
int alertTableSize = 0;
bool proxyConnected, bt_connected, showAlertTable, kAlert, xAlert, kaAlert, laserAlert, arrowPrioFront, arrowPrioSide, arrowPrioRear;
bool photoAlertPresent;

volatile bool statusBarUpdateRequested = false;
static bool unmutePending = false;
static unsigned long unmuteRequestedAt = 0;
static std::atomic<bool> detectorReportedMuted{false};
static std::atomic<unsigned long> muteStatusRevision{0};
static unsigned long unmuteStatusRevision = 0;

void processMuteFeedback() {
    if (!unmutePending) return;
    if (muteStatusRevision.load() != unmuteStatusRevision && !detectorReportedMuted.load()) {
        unmutePending = false;
        show_popup("V1 Unmuted");
    } else if (!bt_connected || millis() - unmuteRequestedAt >= 3000) {
        unmutePending = false;
        show_popup("Unmute Not Confirmed");
    }
}

bool detectorReportsMuted() {
    return detectorReportedMuted.load();
}

// Ask the V1 to unmute; processMuteFeedback() reports the result once the V1 confirms it.
static void requestConfirmedUnmute() {
    if (!detectorReportedMuted.load() || !bt_connected || !clientWriteCharacteristic || settings.displayTest) return;
    if (clientWriteCharacteristic->writeValue((uint8_t*)Packet::reqMuteOff(), 7, false)) {
        unmutePending = true;
        unmuteRequestedAt = millis();
        unmuteStatusRevision = muteStatusRevision.load();
    }
}


extern "C" const char *getVersion() {
    return FIRMWARE_VERSION;
}

extern "C" bool get_var_proxyConnected() {
    return proxyConnected;
}

extern "C" bool get_var_useProxy() {
    return settings.proxyBLE;
}

extern "C" void set_var_useProxy(bool value) {
    preferences.begin("settings", false);
    settings.proxyBLE = value;

    if (value) {
        Serial.println("Enabling proxy"); 
    }
    else {
        Serial.println("Disabling proxy");
    }

    preferences.putBool("proxyBLE", settings.proxyBLE);
    preferences.end();
}

extern "C" bool get_var_wifiClientConnected() {
    return wifiClientConnected;
}

extern "C" void set_var_photoType(const char *value) {
    photoType = value;
}

extern "C" const char *get_var_photoType() {
    return photoType.c_str();
}

extern "C" void set_var_photoAlertPresent(bool value) {
    photoAlertPresent = value;
}

extern "C" bool get_var_photoAlertPresent() {
    return photoAlertPresent;
}

extern "C" bool get_var_blankDisplay() {
    return settings.turnOffDisplay;
}

extern "C" void set_var_blankDisplay(bool value) {
    preferences.begin("settings", false);
    if (!value) {
        settings.turnOffDisplay = false;
        Serial.println("Enabling display"); 
    }
    else {
        settings.turnOffDisplay = true;
        Serial.println("Disabling display");
    }

    preferences.putBool("turnOffDisplay", settings.turnOffDisplay);
    preferences.end();
    applyV1MainDisplay();
}

extern "C" bool get_var_dispBTIcon() {
    return settings.onlyDisplayBTIcon;
}

extern "C" void set_var_dispBTIcon(bool value) {
    preferences.begin("settings", false);
    if (!value) {
        settings.onlyDisplayBTIcon = false;
        Serial.println("BT Icon disabled"); 
    }
    else {
        settings.onlyDisplayBTIcon = true;
        Serial.println("BT Icon enabled");
    }

    preferences.putBool("onlyDispBTIcon", settings.onlyDisplayBTIcon);
    preferences.end();
    if (settings.turnOffDisplay) applyV1MainDisplay();
}

extern "C" bool get_var_colorBars() {
    return settings.colorBars; 
}

extern "C" void set_var_colorBars(bool value) {
    preferences.begin("settings", false);
    if (!value) {
        settings.colorBars = false;
        Serial.println("Color Bars disabled"); 
    }
    else {
        settings.colorBars = true;
        Serial.println("Color Bars enabled");
    }

    preferences.putBool("colorBars", settings.colorBars);
    preferences.end();
}

extern "C" bool get_var_muteToGray() {
    return settings.muteToGray;
}

extern "C" void set_var_muteToGray(bool value) {
    preferences.begin("settings", false);
    if (!value) {
        settings.muteToGray = false;
        Serial.println("Mute-to-Gray disabled");
    } else {
        settings.muteToGray = true;
        Serial.println("Mute-to-Gray enabled");
    }
    
    preferences.putBool("muteToGray", settings.muteToGray);
    preferences.end();
}

// This function is utilized to set the T4 display to NOT use the name of the mode in the upper-left
extern "C" bool get_var_useDefaultV1Mode() {
    return settings.useDefaultV1Mode;
}

extern "C" void set_var_useDefaultV1Mode(bool value) {
    preferences.begin("settings", false);
    if (!value) {
        settings.useDefaultV1Mode = false;
        Serial.println("Default Mode disabled"); 
    }
    else {
        settings.useDefaultV1Mode = true;
        Serial.println("Default Mode enabled");
    }

    preferences.putBool("useDefMode", settings.useDefaultV1Mode);
    preferences.end();
}

extern "C" bool get_var_customFreqEnabled() {
    return (!globalConfig.customFreqEnabled && settings.useDefaultV1Mode && bt_connected); // default state is disable for customFreqEnabled
}

extern "C" void disconnectCurrentDevice() {
    if (pClient && pClient->isConnected()) {
        LV_LOG_INFO("Disconnecting current device...");
        pClient->disconnect();
        pClient = nullptr;
    }
}

extern "C" bool get_var_v1clePresent() {
    return v1le;
}

extern "C" void set_var_usev1cle(bool switch_state) {
    preferences.begin("settings", false);
    if (!switch_state) {
        settings.useV1LE = false;
        Serial.println("V1 CLE disabled; switching to V1");
    } else {
        settings.useV1LE = true;
        Serial.println("V1 CLE enabled; switching from V1");
    }
    
    disconnectCurrentDevice();

    preferences.putBool("useV1LE", settings.useV1LE);
    preferences.end();
}

extern "C" bool get_var_usev1cle() {
    return settings.useV1LE;
}

// Long-press on an alert (muted or not): save a lockout here for each current alert on a band that may
// be locked out (Lockout Settings). Alerts already locked out here are skipped.
static void lockOutCurrentAlerts() {
    if (!gpsAvailable) {
        show_popup("No GPS Fix");
        return;
    }
    if (!xSemaphoreTake(gpsDataMutex, pdMS_TO_TICKS(50))) return;
    const double latitude = gpsData.latitude;
    const double longitude = gpsData.longitude;
    const uint32_t now = gpsData.rawTime;
    const int speed = gpsData.speed;
    const int course = static_cast<int>(lroundf(gpsData.course)) % 360;
    xSemaphoreGive(gpsDataMutex);

    int saved = 0, alreadyLocked = 0, notLockable = 0, listFull = 0;
    for (const CurrentAlert &alert : copyCurrentAlerts()) {
        if (!(lockoutBandBit(alert.band) & autoLockoutSettings.bands)) {
            notLockable++;
            continue;
        }
        if (isLockedOut(latitude, longitude, alert.band, alert.freqMhz,
                        autoLockoutSettings.radius, autoLockoutSettings.freqTolerance)) {
            alreadyLocked++;  // also catches the same alert listed twice
            continue;
        }
        LockoutEntry entry = {};
        entry.latitude = latitude;
        entry.longitude = longitude;
        entry.timestamp = now;
        entry.lastSeen = now;
        entry.speed = speed;
        entry.course = course;
        entry.strength = alert.strength;
        entry.direction = alert.dir;
        entry.frequency = alert.freqMhz;
        entry.counter = 1;
        entry.active = true;
        entry.entryType = true;  // manual
        entry.band = alert.band;
        if (addLockout(entry) == AddLockoutResult::ListFull) {
            listFull++;
            continue;
        }
        trackNewLockout(entry);  // moved to where the alert is strongest once it ends
        saved++;
        Serial.printf("Lockout saved: %s %u MHz at %.6f, %.6f\n",
            lockoutBandName(alert.band), alert.freqMhz, latitude, longitude);
    }

    if (saved > 1) {
        char text[24];
        snprintf(text, sizeof(text), "%d Lockouts Saved", saved);
        show_popup(text);
    }
    else if (saved == 1) show_popup("Lockout Saved");
    else if (listFull) show_popup("Lockout List Full");
    else if (alreadyLocked) show_popup("Already Locked Out");
    else if (notLockable) show_popup("Band Not Lockable");
}

extern "C" void main_press_handler(lv_event_t * e) {

    static bool long_press_detected = false;
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t * indev = lv_indev_get_act();

    if (!indev) {
        //LV_LOG_WARN("No active input device!");
        return;
    }

    if (code == LV_EVENT_LONG_PRESSED) {
        LV_LOG_INFO("long press detected");
        long_press_detected = true;
        Serial.println("long press detected");
        // Long-press on an alert always means "lock it out", muted or not: the V1 mutes alerts on
        // its own, so a mute-dependent meaning made the result depend on timing. Tap unmutes.
        if (alertPresent) {
            lockOutCurrentAlerts();
            return;
        }
        // Mode not known yet: 01 is All Bogeys in USA mode and K on in Euro mode, both safe.
        uint8_t newMode = MODE_ALL_BOGEYS;

        if (globalConfig.euroMode) {
            // Euro has no Logic modes: reqChangeMode 01 = K on, 02 = K off (bench, Gen1 V3.8945).
            newMode = (globalConfig.rawMode == MODE_EURO_K_ON || globalConfig.rawMode == MODE_EURO_CUSTOM_K_ON) ? 2 : 1;
        } else switch (globalConfig.rawMode) {
            case MODE_ALL_BOGEYS:
                newMode = MODE_ALL_BOGEYS + 1;
                break;
            case MODE_LOGIC:
                newMode = MODE_LOGIC + 1;
                break;
            case MODE_ADVLOGIC:
                newMode = MODE_ALL_BOGEYS;
                break;
        }

        if (bt_connected && clientWriteCharacteristic && !alertPresent) {
            Serial.printf("Changing mode from %d to: %d\n", globalConfig.rawMode, newMode);
            show_popup("Changing Mode...");

            clientWriteCharacteristic->writeValue((uint8_t*)Packet::reqChangeMode(newMode), 8, false);
            needsMode = true;
          }

    }
    // SHORT_CLICKED rather than CLICKED: LVGL sends CLICKED after a long press too, once
    // RELEASED has already cleared long_press_detected, which would re-mute right after a
    // long-press unmute. Swipes are handled by the screen gesture handler, not here.
    else if (code == LV_EVENT_SHORT_CLICKED && !long_press_detected) {
        if (alertPresent && detectorReportedMuted.load()) {
            // Tapping an alert that is already muted unmutes it.
            requestConfirmedUnmute();
        }
        else if (alertPresent) {
            LV_LOG_INFO("requesting mute via short press");
            Serial.println("requesting mute via short press");
            if (clientWriteCharacteristic) {
                clientWriteCharacteristic->writeValue((uint8_t*)Packet::reqMuteOn(), 7, false);
                delay(20);
                show_popup("V1 Muted");
            } else {
                LV_LOG_WARN("BLE characteristic is NULL, cannot send mute command");
            }
        }
    }
    else if (code == LV_EVENT_RELEASED) {
        long_press_detected = false;
    }
}

extern "C" bool get_var_alertPresent() {
    return alertPresent;
}

extern "C" unsigned long getMillis() {
    return millis();
}

extern "C" int getWifiRSSI() {
    if (WiFi.status() == WL_CONNECTED) {
        return WiFi.RSSI();
    } else {
        return 0;
    }
}

extern "C" int getBluetoothSignalStrength() {
    if (!pClient || !pClient->isConnected()) {
        LV_LOG_WARN("BLE Client is null or not connected, returning RSSI as 0");
        return 0;
    }

    int rssi = pClient->getRssi();
    if (rssi == 0) LV_LOG_WARN("Received an invalid RSSI value");

    return rssi;
}

extern "C" bool get_var_wifiConnected() {
    return wifiConnected;
}

extern "C" uint8_t get_var_brightness() {
    uint8_t value = amoled.getBrightness();
    return value;
}

static bool brightnessSavePending = false;
static unsigned long brightnessChangedAt = 0;

// Applies the brightness now and saves it once the slider has been still
// for a moment, so a drag costs one flash write instead of dozens
extern "C" void set_var_brightness(uint8_t value) {
    amoled.setBrightness(value);
    settings.brightness = value;
    brightnessSavePending = true;
    brightnessChangedAt = millis();
}

void serviceBrightnessSave() {
    if (!brightnessSavePending || millis() - brightnessChangedAt < BRIGHTNESS_SAVE_DELAY_MS) return;
    brightnessSavePending = false;
    preferences.begin("settings", false);
    preferences.putUInt("brightness", settings.brightness);
    preferences.end();
    Serial.printf("Brightness saved: %u\n", settings.brightness);
}

extern "C" bool get_var_localWifi() {
    return localWifiStarted;
}

extern "C" bool get_var_wifiEnabled() {
    return settings.enableWifi;
}

extern "C" uint8_t get_var_rawMode() {
    return globalConfig.rawMode;
}

extern "C" void set_var_wifiEnabled(bool enable) {
    preferences.begin("settings", false);
    if (enable) {
        settings.enableWifi = true;
        Serial.println("WiFi enabled and attempting to connect...");
        if (wifiScanTaskHandle == NULL) {
            xTaskCreate(wifiScanTask, "wifiScanTask", 4096, NULL, 1, &wifiScanTaskHandle);
        } else {
            Serial.println("WiFi scan task already running, skipping...");
        }
    } else {
       stopWifi();  
    }
    preferences.putBool("enableWifi", settings.enableWifi);
    preferences.end();
}

extern "C" const char *get_var_ssid() {
    static char ssid_buf[33];

    if (WiFi.getMode() == WIFI_MODE_AP) {
        strncpy(ssid_buf, settings.localSSID.c_str(), sizeof(ssid_buf) - 1);
    } else if (WiFi.getMode() == WIFI_MODE_STA) {
        strncpy(ssid_buf, WiFi.SSID().c_str(), sizeof(ssid_buf) - 1);
    }

    ssid_buf[sizeof(ssid_buf) - 1] = '\0';
    return ssid_buf;
}

extern "C" const char *get_var_password() {
    return settings.localPW.c_str();
}

extern "C" const char *get_var_ipAddress() {
    static char ip_buf[16];

    if (WiFi.getMode() == WIFI_MODE_AP) {
        strncpy(ip_buf, WiFi.softAPIP().toString().c_str(), sizeof(ip_buf) - 1);
    } else if (WiFi.getMode() == WIFI_MODE_STA) {
        strncpy(ip_buf, WiFi.localIP().toString().c_str(), sizeof(ip_buf) - 1);
    } else {
        strncpy(ip_buf, "0.0.0.0", sizeof(ip_buf) - 1);
    }

    ip_buf[sizeof(ip_buf) - 1] = '\0';
    return ip_buf;
}

extern "C" bool get_var_bt_connected() {
    return bt_connected;
}

extern "C" void set_var_bt_connected(bool value) {
    bt_connected = value;
}

extern "C" int get_var_prioBars() {
    return prio_bars;
}

extern "C" void set_var_prioBars(int value) {
    prio_bars = value;
}

extern "C" const char *get_var_logicmode(bool value) {
    const char* result = value ? globalConfig.defaultMode : globalConfig.mode;
    if (bt_connected) {
        return result ? result : "U";
    } else if (settings.displayTest) {
        return "L";
    }
    else return "";
}

extern "C" const char *get_var_prio_alert_freq() {
    return prioAlertFreq.c_str();
}

extern "C" void set_var_prio_alert_freq(const char *value) {
    prioAlertFreq = value;
}

extern "C" void set_var_alertTableSize(int value) {
    alertTableSize = value;
}

extern "C" int get_var_alertTableSize() {
    return alertTableSize;
}

extern "C" void set_var_alertCount(int value) {
    alertCount = value;
}

extern "C" uint8_t get_var_alertCount() {
    return alertCount;
}

static std::atomic<uint8_t> rowLockMask{0};

void set_var_frequencies(const std::vector<AlertTableData>& alertDataList) {
    static char alert_frequencies[MAX_ALERTS][16];
    static char alert_directions[MAX_ALERTS][16];

    int index = 0;
    uint8_t lockMask = 0;
    for (const auto& alertData : alertDataList) {
        constexpr int MAX_FREQ_COUNT = 4;
        //Serial.printf("Alert #%d - alertCount: %d, freqCount: %d\n", index + 1, alertData.alertCount, alertData.freqCount);

        for (int i = 0; i < alertData.freqCount && i < MAX_FREQ_COUNT && index < MAX_ALERTS; i++) {
            snprintf(alert_frequencies[index], sizeof(alert_frequencies[index]), "%.3f", alertData.frequencies[i]);
            frequency_ptrs[index] = alert_frequencies[index];

            strncpy(alert_directions[index], alertData.direction[i], sizeof(alert_directions[index]) - 1);
            alert_directions[index][sizeof(alert_directions[index]) - 1] = '\0';
            direction_ptrs[index] = alert_directions[index];
            if (alertData.lockedOut[i]) lockMask |= 1 << index;

            //Serial.printf(" -> Freq[%d]: %s, Dir[%d]: %s\n", i, alert_frequencies[index], i, alert_directions[index]);

            index++;
        }
    }

    if (index < MAX_ALERTS) {
        frequency_ptrs[index] = nullptr;
        direction_ptrs[index] = nullptr;
    }
    rowLockMask = autoLockoutSettings.setLockoutColor ? lockMask : 0;
}

extern "C" uint8_t get_var_rowLockMask() {
    return rowLockMask.load();
}

extern "C" bool get_var_lockoutDisplay() {
    return lockoutDisplayActive();
}

extern "C" uint32_t get_var_lockoutColor() {
    return autoLockoutSettings.lockoutColor & 0xFFFFFF;
}

extern "C" const char** get_var_frequencies() {
    return frequency_ptrs;
}

extern "C" const char** get_var_directions() {
    return direction_ptrs;
}

// do I need this if I use an extern? just implement a getter?
extern "C" void set_var_alertTableFreqs(const char* values[], int count) {
    if (count > MAX_ALERTS) { count = MAX_ALERTS; }

    for (int i = 0; i < count; ++i) {
        tableFreqs[i] = values[i];
    }
    alertCount = count;
}

extern "C" bool get_var_arrowPrioFront() {
    return front_state.active;
}

extern "C" bool get_var_arrowPrioSide() {
    return side_state.active;
}

extern "C" bool get_var_arrowPrioRear() {
    return rear_state.active;
}

extern "C" bool get_var_muted() {
    return muted;
}

extern "C" bool get_var_useImperial() {
    if (settings.unitSystem == METRIC) {
        return false;
    }
    return true;
}

extern "C" void set_var_useImperial(bool value) {
    preferences.begin("settings", false);
    if (value) {
        settings.unitSystem = IMPERIAL;
        Serial.println("Unit system set to Imperial");
        preferences.putString("unitSystem", "Imperial");
    } else {
        settings.unitSystem = METRIC;
        Serial.println("Unit system set to Metric");
        preferences.putString("unitSystem", "Metric");
    }

    preferences.end();
}

extern "C" int get_var_speedThreshold() {
    return settings.lowSpeedThreshold;
}

extern "C" void set_var_speedThreshold(int value) {
    preferences.begin("settings", false);
    settings.lowSpeedThreshold = value;
    Serial.printf("SilentRide threshold set to: %d\n", value);
    preferences.putInt("lowSpeedThres", settings.lowSpeedThreshold);
    preferences.end();
}

extern "C" bool get_var_showBogeys() {
    return settings.showBogeyCount;
}

extern "C" void set_var_showBogeys(bool value) {
    preferences.begin("settings", false);
    if (!value) {
        settings.showBogeyCount = false;
        Serial.println("Bogeys disabled"); 
    }
    else {
        settings.showBogeyCount = true;
        Serial.println("Bogeys enabled");
    }

    preferences.putBool("showBogeys", settings.showBogeyCount);
    preferences.end();
}

extern "C" void set_var_muted(bool value) {
    muted = value;
    detectorReportedMuted.store(value);
    ++muteStatusRevision;
}

extern "C" bool get_showAlertTable() {
    return showAlertTable;
}

extern "C" void set_var_showAlertTable(bool value) {
    showAlertTable = value;
}

extern "C" bool get_var_kAlert() {
    return k_state.active;
}

extern "C" bool get_var_xAlert() {
    return x_state.active;
}

extern "C" bool get_var_kaAlert() {
    return ka_state.active;
}

extern "C" bool get_var_laserAlert() {
    return laser_state.active;
}

extern "C" const char *get_var_lowspeedthreshold() {
    static char buffer[8];
    snprintf(buffer, sizeof(buffer), "%d", settings.lowSpeedThreshold);
    return buffer;
}

extern "C" bool get_var_gpsEnabled() {
    return settings.enableGPS && gpsAvailable;
}

extern "C" bool get_var_gpsAvailable() {
    return gpsAvailable;
}

void statusBarTimerTask(void *pv) {
    const TickType_t delay = pdMS_TO_TICKS(1000);

    while (true) {
        statusBarUpdateRequested = true;
        vTaskDelay(delay);
    }
}

void processingTask(void *pvParameters) {
    Serial.println("Processing Task Started");
    RadarPacket received;

    while (true) {
        // This blocks and uses 0% CPU until a packet arrives in the queue
        if (xQueueReceive(radarQueue, &received, portMAX_DELAY)) {
            //uint32_t start = millis();
            if (received.length == 0) {Serial.println("error, packet length of 0"); continue; }
            //Serial.printf("Received packet, len: %d, first byte: 0x%02X\n", received.length, received.data[0]);

            // Convert back to vector or pass the raw array to your decoder
            std::vector<uint8_t> vec(received.data, received.data + received.length);
            
            PacketDecoder decoder(vec);
            decoder.decode_v2(settings.lowSpeedThreshold, 20);
            //Serial.printf("Decode time: %lu ms\n", millis() - start);
        }
    }
}

void displayTestTask(void *pvParameters) {
    Serial.println("Test Task Started");
    const std::vector<std::vector<uint8_t>> syntheticPackets = {
        {0xAA, 0xD6, 0xEA, 0x43, 0x07, 0x13, 0x29, 0x1D, 0x21, 0x85, 0x88, 0x00, 0xE8, 0xAB},
        {0xAA, 0xD6, 0xEA, 0x43, 0x07, 0x23, 0x5E, 0x56, 0x92, 0x83, 0x24, 0x00, 0x00, 0xAB}, // bit 11 swap to 0x04 for photoRadar
        {0xAA, 0xD6, 0xEA, 0x43, 0x07, 0x33, 0x87, 0x8C, 0xB6, 0x81, 0x22, 0x80, 0x30, 0xAB},
        //{0xAA, 0xD8, 0xEA, 0x31, 0x09, 0x4F, 0x00, 0x07, 0x28, 0x28, 0x10, 0x00, 0x00, 0x34, 0xAB}, // X band
        {0xAA, 0xD8, 0xEA, 0x31, 0x09, 0x4F, 0x4F, 0x3F, 0x22, 0x00, 0x50, 0x00, 0x35, 0x2A, 0xAB}, // Ka band - Prio + Blink
        {0xAA, 0xD8, 0xEA, 0x31, 0x09, 0x4F, 0x4F, 0x0F, 0x24, 0x24, 0x50, 0x00, 0x35, 0x20, 0xAB}, // K band - front
        {0xAA, 0xD8, 0xEA, 0x31, 0x09, 0x4F, 0x4F, 0x03, 0x88, 0x88, 0x50, 0x00, 0x80, 0x27, 0xAB}, // X band - rear
        //{0xAA, 0xD8, 0xEA, 0x31, 0x09, 0x4F, 0x4F, 0x03, 0x44, 0x44, 0x50, 0x00, 0x80, 0x9F, 0xAB}, // K band - side
    };

    while (true) {
        for (const auto& rawVector : syntheticPackets) {
            RadarPacket packet;
            packet.length = rawVector.size();
            
            if (packet.length > 0 && packet.length <= 32) {
                memcpy(packet.data, rawVector.data(), packet.length);

                if (xQueueSend(radarQueue, &packet, 0) == pdPASS) {
                    //Serial.printf("Sent packet: %d bytes\n", packet.length);
                    vTaskDelay(pdMS_TO_TICKS(50));
                }
            } else {
                Serial.printf("Error: Synthetic packet has invalid length: %d\n", packet.length);
            }
        }
        // Wait 1.5 seconds, then insert an "all clear"
        vTaskDelay(pdMS_TO_TICKS(1500));
        const uint8_t clearBytes[] = {0xAA, 0xD8, 0xEA, 0x43, 0x07, 0x00, 0x00, 0x00, 0x00, 0x2C, 0xCC, 0x43, 0x51, 0xAB};        
        RadarPacket clearPacket;
        clearPacket.length = sizeof(clearBytes);
        memcpy(clearPacket.data, clearBytes, clearPacket.length);

        if (xQueueSend(radarQueue, &clearPacket, 0) == pdPASS) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }

        // Pause between loops to let the display "breathe"
        vTaskDelay(pdMS_TO_TICKS(6500));
    }
}

/*
void saveSelectedConstants(const DisplayConstants& constants) {
  preferences.putBytes("selConstants", &constants, sizeof(DisplayConstants));
}

void loadSelectedConstants(DisplayConstants& constants) {
  preferences.getBytes("selConstants", &constants, sizeof(DisplayConstants));
}
*/
