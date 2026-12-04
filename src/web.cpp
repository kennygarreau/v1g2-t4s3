#include <ESPAsyncWebServer.h>
#include <SPIFFS.h>
#include <ArduinoJson.h>
#include <AsyncJson.h>
#include <Update.h>
#include "v1_config.h"
#include "v1_packet.h"
#include "web.h"
#include "utils.h"
#include "ble.h"
#include "ui/actions.h"
#include "ui/ui.h"
#include "v1_fs.h"
#include "LittleFS.h"
#include "esp_task_wdt.h"
#include "gps.h"
#include "lockouts.h"

constexpr size_t FLUSH_THRESHOLD = 100; // Flush at 100 entries in memory

const char *lockoutFieldNames[] = {
    "act",
    "type",
    "ts",
    "last",
    "cnt",
    "lat",
    "lon",
    "spd",
    "course",
    "str",
    "dir",
    "freq"
};

const char* logFieldNames[] = {
    "ts", "lat", "long", "speed", "course", "str", "dir", "freq"
};

// Sent in place of stored passwords; a password that comes back as this is left unchanged.
static const char *PASSWORD_MASK = "********";

unsigned long rebootTime = 0;
bool isRebootPending, usingBattery;
std::atomic<int> pendingBrightness{-1};
float batteryPercentage = 0.0f;
float voltageInMv = 0.0f;
uint16_t vBusVoltage = 0;

std::string manufacturerName, modelNumber, serialNumber, softwareRevision;

void bootDeviceStats() {
    stats.totalHeap = ESP.getHeapSize();
    stats.totalPsram = ESP.getPsramSize();
    stats.cpuCores = ESP.getChipCores();
    stats.boardType = ESP.getChipModel();
    stats.boardRev = ESP.getChipRevision();
}

void getDeviceStats() {
    stats.uptime = (millis() - bootMillis) / 1000;

    if (WiFi.getMode() == WIFI_MODE_AP && WiFi.softAPgetStationNum() == 0) {
      stats.connectedWifiClients = 0;
    } else {
      stats.connectedWifiClients = WiFi.softAPgetStationNum();
    }
    
    isVBusIn = amoled.isVbusIn();
    if (isVBusIn) {
      vBusVoltage = amoled.getVbusVoltage();
    }
    if (bt_connected) {
      stats.btStr = getBluetoothSignalStrength();
    }
    
    // we can infer whether the device is on battery if the board is online without USB-C input
    if (amoled.getBusStatusString() == "No input") {
        usingBattery = true;
    } else {
        usingBattery = false;
    }

    if (usingBattery) {
        batteryCharging = amoled.isCharging();
        uint16_t espVoltage = amoled.getBattVoltage();
        voltageInMv = espVoltage; // cast this to float
        batteryPercentage = ((voltageInMv - EMPTY_VOLTAGE) / (FULLY_CHARGED_VOLTAGE - EMPTY_VOLTAGE)) * 100.0;
        batteryPercentage = constrain(batteryPercentage, 0, 100);
    }

    uint32_t cpuIdle = lv_timer_get_idle();
    stats.cpuBusy = 100 - cpuIdle;
    stats.freePsram = ESP.getFreePsram();
    stats.freeHeap = ESP.getFreeHeap();
    size_t largestBlock = ESP.getMaxAllocHeap();
    stats.heapFrag = (stats.freeHeap > 0) ? (100 - (largestBlock * 100 / stats.freeHeap)) : 0;
}

bool flushLogsToDisk(JsonDocument& doc, size_t *flushedCount = nullptr) {
    // One flush at a time: the 2-minute timer and the Logs page button append to the same file.
    static std::mutex flushMutex;
    std::lock_guard<std::mutex> flushLock(flushMutex);
    if (flushedCount) *flushedCount = 0;

    // Take the entries out under the lock and write them without it, so a slow flash
    // write never holds up alert handling. Anything not written goes back in front.
    std::vector<LogEntry> pending;
    {
        std::lock_guard<std::mutex> lock(logHistoryMutex);
        pending.swap(logHistory);
    }
    if (pending.empty()) return true;

    size_t written = 0;
    auto restoreUnwritten = [&]() {
        std::lock_guard<std::mutex> lock(logHistoryMutex);
        logHistory.insert(logHistory.begin(), pending.begin() + written, pending.end());
    };

    ensureLogDir();
    String filename = getLogFilename(pending[0].timestamp);
    if (!filename.startsWith("/")) filename = "/" + filename;

    File file = LittleFS.open(filename, "a");
    if (!file) {
        Serial.println("Failed to open log file");
        restoreUnwritten();
        return false;
    }
    
    for (size_t i = 0; i < pending.size(); i++) {
        doc.clear(); // Clear memory without reallocating
        const LogEntry& entry = pending[i];
        
        doc["ts"]   = entry.timestamp;
        doc["lat"]  = entry.latitude;
        doc["lon"]  = entry.longitude;
        doc["spd"]  = entry.speed;
        doc["crs"]  = entry.course;
        doc["str"]  = entry.strength;
        doc["dir"]  = entry.direction;
        doc["freq"] = entry.frequency;

        if (serializeJson(doc, file) == 0) {
            Serial.println("Disk write error!");
            file.close();
            restoreUnwritten();
            return false;
        }
        file.println();
        
        written++;
        if (written % 10 == 0) yield(); 
    }
    
    file.close();
    pruneOldLogFiles(pending.back().timestamp / 86400);  // the newest entry's day is "today"
    
    Serial.printf("Flushed %d entries to %s\n", written, filename.c_str());
    if (flushedCount) *flushedCount = written;
    return true;
}

/*
void checkAutoFlush() {
    if (logHistory.size() >= FLUSH_THRESHOLD) {
        Serial.println("Auto-flushing logs to disk");
        flushLogsToDisk();
    }
}
*/

void systemManagerTask(void *pvParameters) {
    uint32_t lastStatusUpdate = 0;
    uint32_t lastBatteryCheck  = 0;
    uint32_t lastLogFlush      = 0;
    uint32_t lastVolumeCheck   = 0;

    JsonDocument doc; 

    while (true) {
        uint32_t now = millis();

        if (now - lastStatusUpdate >= 1000) {
            statusBarUpdateRequested = true;
            lastStatusUpdate = now;
        }

        if (now - lastBatteryCheck >= 10000) {
            reqBatteryVoltage();
            lastBatteryCheck = now;
        }

        if (now - lastLogFlush >= 120000) {
            flushLogsToDisk(doc); 
            lastLogFlush = now;
        }

        if (now - lastVolumeCheck >= 61000) {
            reqVolume();
            lastVolumeCheck = now;
        }

        vTaskDelay(pdMS_TO_TICKS(100));
        //Serial.printf("System Manager Stack High Water: %u\n", uxTaskGetStackHighWaterMark(NULL));
    }
}

// should be renamed to LittleFS, placeholder for now
String readFileFromSPIFFS(const char *path)
{
    File file = LittleFS.open(path, "r");
    if (!file || file.isDirectory())
    {
        return "<h1>404 - Page not found</h1>";
    }
    String content;
    while (file.available())
    {
        content += String((char)file.read());
    }
    file.close();
    return content;
}

void serveStaticFile(AsyncWebServer &server, const char *path, const char *mimeType)
{
    server.on(path, HTTP_GET, [path, mimeType](AsyncWebServerRequest *request) { 
        request->send(LittleFS, path, mimeType); 
    });
}

void serveCachedStaticFile(AsyncWebServer &server, const char *path, const char *mimeType)
{
    server.on(path, HTTP_GET, [path, mimeType](AsyncWebServerRequest *request) {
        AsyncWebServerResponse *response =
            request->beginResponse(LittleFS, path, mimeType);

        response->addHeader("Cache-Control", "public, max-age=2592000, immutable");
        request->send(response);
    });
}

void checkReboot() {
    if (isRebootPending && millis() - rebootTime >= 3000) {
        Serial.println("Rebooting...");
        show_popup("Rebooting...");
        ui_tick();
        lv_task_handler();
        delay(3000);
        ESP.restart();
    }
}

uint32_t hexToUint32(const String &hex) {
    String cleanHex = hex.startsWith("#") ? hex.substring(1) : hex;

    if (cleanHex.length() != 6) {
        Serial.println("Error: Invalid hex length");
        return 0;
    }

    for (char c : cleanHex) {
        if (!isxdigit(c)) {
            Serial.println("Error: Invalid hex character");
            return 0;
        }
    }

    uint32_t colorValue = strtoul(cleanHex.c_str(), nullptr, 16);
    // Debugging output to verify the conversion
    // Serial.print("Converted value: ");
    // Serial.println(colorValue, HEX);

    return colorValue;
}

int countEntriesInFile(const String& filename) {
    File file = LittleFS.open(filename, "r");
    if (!file) return 0;

    int count = 0;
    while (file.available()) {
        String line = file.readStringUntil('\n');
        if (line.length() > 2) count++;
    }
    file.close();
    return count;
}

// Log files are named like "20420.jsonl". Only allow plain file names so a request
// cannot reach outside /logs (LittleFS resolves "..").
static bool isSafeLogName(const String &name) {
    if (name.isEmpty() || name.length() > 64 || name.indexOf("..") >= 0) return false;
    for (size_t i = 0; i < name.length(); i++) {
        char c = name[i];
        if (!isalnum((unsigned char)c) && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

// ---- Single-file upload (/uploadFile) ----
// Lets a web UI file be replaced without reflashing the whole filesystem image,
// which would erase saved logs and lockouts. Only web asset types are accepted,
// so data files such as the /logs files cannot be overwritten.
static File uploadFile;
static String uploadTarget, uploadTemp, uploadError;
static int uploadStatus = 200;
static size_t uploadBytes = 0;
static AsyncWebServerRequest *uploadOwner = nullptr; // one upload at a time

static bool isAllowedWebPath(const String &path) {
    static const char *allowedExtensions[] = {".html", ".js", ".css", ".ico", ".woff2", ".png", ".svg", ".jpg"};
    if (path.length() < 2 || path.length() > 48 || path[0] != '/') return false;
    if (path.indexOf("..") >= 0 || path.indexOf("//") >= 0 || path.startsWith("/logs/")) return false;
    for (size_t i = 0; i < path.length(); i++) {
        char c = path[i];
        if (!isalnum((unsigned char)c) && c != '.' && c != '_' && c != '-' && c != '/') return false;
    }
    for (const char *ext : allowedExtensions) {
        if (path.endsWith(ext)) return true;
    }
    return false;
}

static void failUpload(int status, const String &message) {
    if (uploadError.isEmpty()) {
        uploadStatus = status;
        uploadError = message;
    }
    if (uploadFile) uploadFile.close();
    if (!uploadTemp.isEmpty()) LittleFS.remove(uploadTemp);
}

static void handleUploadChunk(AsyncWebServerRequest *request, const String &filename, size_t index,
                              uint8_t *data, size_t len, bool final) {
    if (!index) {
        if (uploadOwner) return; // another upload is running; the request handler answers 409
        uploadOwner = request;
        uploadTarget = uploadTemp = uploadError = "";
        uploadStatus = 200;
        uploadBytes = 0;
        // Clean up a half-written temp file if the browser goes away mid-upload.
        request->onDisconnect([request]() {
            if (uploadOwner == request) {
                failUpload(499, "Client disconnected");
                uploadOwner = nullptr;
            }
        });

        // The "path" field precedes the file in the form, so it is already parsed here.
        if (!request->hasParam("path", true)) {
            failUpload(400, "Missing target path");
            return;
        }
        uploadTarget = request->getParam("path", true)->value();
        uploadTarget.trim();
        if (!uploadTarget.startsWith("/")) uploadTarget = "/" + uploadTarget;
        if (!isAllowedWebPath(uploadTarget)) {
            failUpload(400, "Path not allowed: use a web file such as /update.js (.html .js .css .ico .woff2 .png .svg .jpg)");
            return;
        }

        // The new file is written beside the old one before it is replaced, so both must fit.
        size_t freeBytes = LittleFS.totalBytes() - LittleFS.usedBytes();
        if (request->contentLength() + 8192 > freeBytes) {
            failUpload(507, "Not enough free space on the filesystem");
            return;
        }

        uploadTemp = uploadTarget + ".tmp";
        uploadFile = LittleFS.open(uploadTemp, FILE_WRITE, true); // true: create parent folders
        if (!uploadFile) {
            failUpload(500, "Could not create " + uploadTemp);
            return;
        }
        Serial.printf("File upload start: %s -> %s\n", filename.c_str(), uploadTarget.c_str());
    }

    if (uploadOwner != request || !uploadError.isEmpty()) return;

    if (len && uploadFile.write(data, len) != len) {
        failUpload(500, "Write failed (filesystem full?)");
        return;
    }
    uploadBytes += len;

    if (final) {
        uploadFile.close();
        // Swap in the new file only once it is complete, so a failed upload leaves the old page working.
        if (LittleFS.exists(uploadTarget)) LittleFS.remove(uploadTarget);
        if (!LittleFS.rename(uploadTemp, uploadTarget)) {
            failUpload(500, "Could not replace " + uploadTarget);
            return;
        }
        Serial.printf("File upload done: %s (%u bytes)\n", uploadTarget.c_str(), (unsigned)uploadBytes);
    }
}

// ---- Lockout restore (/api/lockouts-restore) ----
// The backup is small, so it is collected in memory, checked, and only then replaces the list.
static std::vector<uint8_t> restoreData;
static String restoreError;
static AsyncWebServerRequest *restoreOwner = nullptr;  // one restore at a time

static void handleRestoreChunk(AsyncWebServerRequest *request, const String &filename, size_t index,
                               uint8_t *data, size_t len, bool final) {
    if (!index) {
        if (restoreOwner) return;  // the request handler answers 409
        restoreOwner = request;
        restoreData.clear();
        restoreError = "";
        request->onDisconnect([request]() {
            if (restoreOwner == request) {
                restoreOwner = nullptr;
                restoreData.clear();
                restoreData.shrink_to_fit();
            }
        });
    }
    if (restoreOwner != request || !restoreError.isEmpty()) return;
    if (restoreData.size() + len > lockoutBackupMaxBytes()) {
        restoreError = "The file is too large to be a lockout backup";
        restoreData.clear();
        return;
    }
    restoreData.insert(restoreData.end(), data, data + len);
}

static void handleRestoreRequest(AsyncWebServerRequest *request) {
    if (restoreOwner == nullptr) {
        request->send(400, "text/plain", "No file received");
        return;
    }
    if (restoreOwner != request) {
        request->send(409, "text/plain", "Another restore is in progress");
        return;
    }
    size_t count = 0;
    String error = restoreError;
    bool ok = error.isEmpty() && restoreLockouts(restoreData.data(), restoreData.size(), error, count);
    restoreData.clear();
    restoreData.shrink_to_fit();
    restoreOwner = nullptr;
    if (ok) request->send(200, "text/plain", "Restored " + String(count) + (count == 1 ? " lockout" : " lockouts"));
    else request->send(400, "text/plain", "Restore failed: " + error);
}

static void handleUploadRequest(AsyncWebServerRequest *request) {
    if (uploadOwner == nullptr) {
        request->send(400, "text/plain", "No file received");
        return;
    }
    if (uploadOwner != request) {
        request->send(409, "text/plain", "Another upload is in progress");
        return;
    }
    if (uploadError.isEmpty()) {
        request->send(200, "text/plain", "Uploaded " + uploadTarget + " (" + String(uploadBytes) + " bytes)");
    } else {
        request->send(uploadStatus, "text/plain", "Upload failed: " + uploadError);
    }
    uploadOwner = nullptr;
}

void setupLogRoutes() {

    server.on("/api/logs/*", HTTP_GET, [](AsyncWebServerRequest *request) {
        String path = request->url().substring(10); // removes the leading /api/logs/
        if (!isSafeLogName(path)) {
            request->send(400, "text/plain", "Invalid log file name");
            return;
        }
        String fullPath = "/logs/" + path;

        if (!LittleFS.exists(fullPath)) {
            request->send(404, "text/plain", "Log file not found");
            return;
        }

        //Serial.printf("[DEBUG] Log file full path: %s\n", fullPath.c_str());
        request->send(LittleFS, fullPath, "application/x-ndjson");
    });

    server.on("/api/logs", HTTP_GET, [](AsyncWebServerRequest *request) {
        std::vector<String> files = getLogFileList();

        JsonDocument doc;
        JsonArray arr = doc["files"].to<JsonArray>();
    
        for (const auto& filename: files) {
            File f = LittleFS.open(filename, "r");
            JsonObject fileObj = arr.add<JsonObject>();
            
            // Ensure filename starts with /logs/ before substring
            String displayName = filename;
            if (displayName.startsWith("/logs/")) displayName = displayName.substring(6);
            
            fileObj["name"] = displayName;
            
            if (f) {
                fileObj["size"] = f.size();
                f.close(); // Close it before calling countEntries
                fileObj["entries"] = countEntriesInFile(filename);
            } else {
                fileObj["size"] = 0;
                fileObj["entries"] = 0;
                Serial.printf("Failed to open %s for metadata check!\n", filename.c_str());
            }
        }

        String response;
        serializeJson(doc, response);
        request->send(200, "application/json", response);
    });

    // Logs page "Flush" button: save the in-memory buffer now instead of at the next 2-minute flush.
    server.on("/api/flush", HTTP_POST, [](AsyncWebServerRequest *request) {
        JsonDocument entryDoc;
        size_t flushed = 0;
        bool success = flushLogsToDisk(entryDoc, &flushed);

        JsonDocument doc;
        doc["success"] = success;
        doc["flushed"] = flushed;
        doc["message"] = !success ? "Flush failed; the entries are still in the buffer"
                       : flushed ? "Saved " + String(flushed) + " entries to the log file"
                       : String("Nothing to save: the buffer is empty");

        String response;
        serializeJson(doc, response);
        request->send(success ? 200 : 500, "application/json", response);
    });

    // How long logs are kept (Logs page). Not under /api/logs/: that GET route takes any name.
    server.on("/api/log-settings", HTTP_GET, [](AsyncWebServerRequest *request) {
        request->send(200, "application/json", "{\"keepDays\":" + String(getLogKeepDays()) + "}");
    });
    auto *logSettingsHandler = new AsyncCallbackJsonWebHandler("/api/log-settings",
        [](AsyncWebServerRequest *request, JsonVariant &json) {
            JsonObject doc = json.as<JsonObject>();
            if (doc.isNull() || !doc["keepDays"].is<int>() || !setLogKeepDays(doc["keepDays"].as<int>())) {
                request->send(400, "application/json", "{\"error\": \"keepDays must be 0, 30, 90, 180 or 365\"}");
                return;
            }
            // Apply it now rather than at the next save, if the GPS knows the date.
            uint32_t today = 0;
            if (gpsAvailable && xSemaphoreTake(gpsDataMutex, pdMS_TO_TICKS(50))) {
                today = gpsData.rawTime / 86400;
                xSemaphoreGive(gpsDataMutex);
            }
            pruneOldLogFiles(today);
            request->send(200, "application/json", "{\"message\": \"Saved\"}");
    });
    logSettingsHandler->setMethod(HTTP_POST);
    logSettingsHandler->setMaxContentLength(128);
    server.addHandler(logSettingsHandler);

    server.on("/api/logs/*", HTTP_DELETE, [](AsyncWebServerRequest *request) {
        String path = request->url().substring(10);
        if (!isSafeLogName(path)) {
            request->send(400, "text/plain", "Invalid log file name");
            return;
        }
        String fullPath = "/logs/" + path;

        if (LittleFS.remove(fullPath)) {
            request->send(200, "text/plain", "Deleted");
        } else {
            request->send(404, "text/plain", "File not found");
        }
    });

    server.on("/api/buffer/clear", HTTP_POST, [](AsyncWebServerRequest *request) {
        size_t clearedCount;
        {
            std::lock_guard<std::mutex> lock(logHistoryMutex);
            clearedCount = logHistory.size();
            logHistory.clear();
        }
        
        JsonDocument doc;
        doc["success"] = true;
        doc["cleared"] = clearedCount;
        doc["message"] = String("Cleared ") + clearedCount + " entries from buffer";
        
        String response;
        serializeJson(doc, response);
        request->send(200, "application/json", response);
    });

    server.on("/api/buffer", HTTP_GET, [](AsyncWebServerRequest *request) {
        AsyncJsonResponse *response = new AsyncJsonResponse();
        JsonVariant root = response->getRoot();
        
        JsonArray arr = root["entries"].to<JsonArray>();
        std::vector<LogEntry> entries;
        {
            std::lock_guard<std::mutex> lock(logHistoryMutex);
            entries = logHistory;
        }

        for (const auto& entry : entries) {
            JsonObject obj = arr.add<JsonObject>();
            obj["ts"] = entry.timestamp;
            obj["lat"] = entry.latitude;
            obj["lon"] = entry.longitude;
            obj["spd"] = entry.speed;
            obj["crs"] = entry.course;
            obj["str"] = entry.strength;
            obj["dir"] = entry.direction;
            obj["freq"] = entry.frequency;
        }
        
        root["count"] = entries.size();
        root["capacity"] = entries.size();
        
        response->setLength();
        request->send(response);
    });

    server.on("/api/debug/stack", HTTP_GET, [](AsyncWebServerRequest *request) {
    UBaseType_t stackHighWaterMark = uxTaskGetStackHighWaterMark(NULL);
    
    String response = "{";
    response += "\"stack_free_bytes\":";
    response += String(stackHighWaterMark);
    response += ",\"heap_free\":";
    response += String(ESP.getFreeHeap());
    response += ",\"psram_free\":";
    response += String(ESP.getFreePsram());
    response += ",\"min_free_heap\":";
    response += String(ESP.getMinFreeHeap());
    response += "}";
    
    Serial.printf("Stack HWM: %d bytes free\n", stackHighWaterMark);
    
    request->send(200, "application/json", response);
});
}

void handleStatusRequest(AsyncWebServerRequest *request) {
    int frequency = getCpuFrequencyMhz();
        stats.wifiRSSI = getWifiRSSI();
        JsonDocument jsonDoc;

        jsonDoc["uptime"] = stats.uptime;
        jsonDoc["boardType"] = stats.boardType;
        jsonDoc["boardRev"] = stats.boardRev;
        jsonDoc["frequency"] = frequency;
        jsonDoc["cpuBusy"] = stats.cpuBusy;
        jsonDoc["cpuCores"] = stats.cpuCores;
        jsonDoc["totalHeap"] = stats.totalHeap / 1024;
        jsonDoc["freeHeapInKB"] = stats.freeHeap / 1024;
        jsonDoc["heapFrag"] = stats.heapFrag;
        {
            std::lock_guard<std::mutex> lock(logHistoryMutex);
            jsonDoc["psram_entries"] = logHistory.size();
        }
        jsonDoc["psram_total_kb"] = stats.totalPsram / 1024;
        jsonDoc["psram_free_kb"] = stats.freePsram / 1024;
        jsonDoc["fs_total_kb"] = stats.totalStorageKB;
        jsonDoc["fs_used_kb"] = stats.usedStorageKB;
        jsonDoc["connectedWifiClients"] = stats.connectedWifiClients;
        jsonDoc["bluetoothRSSI"] = stats.btStr;
        jsonDoc["wifiRSSI"] = stats.wifiRSSI;
        jsonDoc["usingBattery"] = usingBattery;
        jsonDoc["batteryPercent"] = batteryPercentage;
        jsonDoc["espVoltage"] = voltageInMv;

        if (isVBusIn) {
            jsonDoc["vBusVoltage"] = vBusVoltage;
        }
        if (batteryCharging) {
            jsonDoc["batteryCharging"] = "(charging)";
        }
        jsonDoc["carVoltage"] = stats.voltage;

        String jsonResponse;
        serializeJson(jsonDoc, jsonResponse);
        request->send(200, "application/json", jsonResponse); 
}

void setupWebServer()
{
    if (wifiConnected) {
        server.on("/", HTTP_GET, [](AsyncWebServerRequest *request) { 
            request->send(200, "text/html", readFileFromSPIFFS("/index.html")); 
        });
        Serial.println("serving network connected webserver");
    } else {
        server.on("/", HTTP_GET, [](AsyncWebServerRequest *request) {
            request->send(200, "text/html", readFileFromSPIFFS("/index2.html")); 
        });
        Serial.println("serving local copy of webserver");
    }

    server.on("/firmware", HTTP_GET, [](AsyncWebServerRequest *request) {
        request->send(200, "application/json", "{\"version\":\"" + String(FIRMWARE_VERSION) + "\"}");
    });

    serveStaticFile(server, "/index.js", "application/javascript");
    serveStaticFile(server, "/settings.js", "application/javascript");
    serveStaticFile(server, "/update.js", "application/javascript");
    serveStaticFile(server, "/lockouts.js", "application/javascript");
    serveStaticFile(server, "/status.js", "application/javascript");
    serveStaticFile(server, "/gps.js", "application/javascript");
    serveStaticFile(server, "/gps-map.js", "application/javascript");
    serveStaticFile(server, "/logs.js", "application/javascript");
    serveCachedStaticFile(server, "/js/chart.js", "application/javascript");
    serveCachedStaticFile(server, "/js/moment.js", "application/javascript");
    serveCachedStaticFile(server, "/js/chartjs-adapter-moment.js", "application/javascript");
    // Leaflet 1.9.4, served locally so the map pages load without internet (map tiles still need it)
    serveCachedStaticFile(server, "/js/leaflet/leaflet.js", "application/javascript");
    serveCachedStaticFile(server, "/js/leaflet/leaflet.css", "text/css");
    serveCachedStaticFile(server, "/js/leaflet/images/marker-icon.png", "image/png");
    serveCachedStaticFile(server, "/js/leaflet/images/marker-icon-2x.png", "image/png");
    serveCachedStaticFile(server, "/js/leaflet/images/marker-shadow.png", "image/png");
    serveCachedStaticFile(server, "/js/leaflet/images/layers.png", "image/png");
    serveCachedStaticFile(server, "/js/leaflet/images/layers-2x.png", "image/png");
    serveStaticFile(server, "/index2.html", "text/html");
    serveStaticFile(server, "/index.html", "text/html");
    serveStaticFile(server, "/update.html", "text/html");
    serveStaticFile(server, "/settings.html", "text/html");
    serveStaticFile(server, "/lockouts.html", "text/html");
    serveStaticFile(server, "/status.html", "text/html");
    serveStaticFile(server, "/gps.html", "text/html");
    serveStaticFile(server, "/logs.html", "text/html");
    serveStaticFile(server, "/style.css", "text/css");
    serveCachedStaticFile(server, "/favicon.ico", "image/x-icon");
    serveCachedStaticFile(server, "/fonts/roboto-regular.woff2", "font/woff2");

    server.on("/logs", HTTP_GET, [](AsyncWebServerRequest *request) {
        JsonDocument jsonDoc;
        JsonArray logArray = jsonDoc.createNestedArray("logs");
        std::vector<LogEntry> entries;
        {
            std::lock_guard<std::mutex> lock(logHistoryMutex);
            entries = logHistory;
        }

        for (const auto &logItem : entries) {
            JsonObject sectionObj = logArray.createNestedObject();
    
            for (int i = 0; i < LOG_FIELD_COUNT; i++) {
                switch (i) {
                    case LogField::TS:   sectionObj[logFieldNames[i]] = logItem.timestamp; break;
                    case LogField::LAT:    sectionObj[logFieldNames[i]] = logItem.latitude; break;
                    case LogField::LON:   sectionObj[logFieldNames[i]] = logItem.longitude; break;
                    case LogField::SPD:       sectionObj[logFieldNames[i]] = logItem.speed; break;
                    case LogField::CRSE:      sectionObj[logFieldNames[i]] = logItem.course; break;
                    case LogField::STR:    sectionObj[logFieldNames[i]] = logItem.strength; break;
                    case LogField::DIR:   sectionObj[logFieldNames[i]] = logItem.direction; break;
                    case LogField::FREQ:   sectionObj[logFieldNames[i]] = logItem.frequency; break;
                }
            }
        }
    
        String response;
        serializeJson(jsonDoc, response);
        request->send(200, "application/json", response);
    });   

    server.on("/lockouts", HTTP_GET, [](AsyncWebServerRequest *request) {
        JsonDocument jsonDoc;
        JsonArray lockoutArray = jsonDoc.createNestedArray("lockouts");
        const std::vector<LockoutEntry> lockouts = copyLockouts();
    
        for (size_t index = 0; index < lockouts.size(); index++) {
            const LockoutEntry &lockout = lockouts[index];
            JsonObject sectionObj = lockoutArray.createNestedObject();
            sectionObj["id"] = index;  // with "ts", identifies the lockout to /lockouts/delete
            sectionObj["band"] = lockoutBandName(lockout.band);
    
            for (int i = 0; i < LOCKOUT_FIELD_COUNT; i++) {
                switch (i) {
                    case LockoutField::ACTIVE:      sectionObj[lockoutFieldNames[i]] = lockout.active; break;
                    case LockoutField::ENTRY_TYPE:  sectionObj[lockoutFieldNames[i]] = lockout.entryType; break;
                    case LockoutField::TIMESTAMP:   sectionObj[lockoutFieldNames[i]] = lockout.timestamp; break;
                    case LockoutField::LAST_SEEN:   sectionObj[lockoutFieldNames[i]] = lockout.lastSeen; break;
                    case LockoutField::COUNTER:     sectionObj[lockoutFieldNames[i]] = lockout.counter; break;
                    case LockoutField::LATITUDE:    sectionObj[lockoutFieldNames[i]] = lockout.latitude; break;
                    case LockoutField::LONGITUDE:   sectionObj[lockoutFieldNames[i]] = lockout.longitude; break;
                    case LockoutField::SPEED:       sectionObj[lockoutFieldNames[i]] = lockout.speed; break;
                    case LockoutField::COURSE:      sectionObj[lockoutFieldNames[i]] = lockout.course; break;
                    case LockoutField::STRENGTH:    sectionObj[lockoutFieldNames[i]] = lockout.strength; break;
                    case LockoutField::DIRECTION:   sectionObj[lockoutFieldNames[i]] = lockout.direction; break;
                    case LockoutField::FREQUENCY:   sectionObj[lockoutFieldNames[i]] = lockout.frequency; break;
                }
            }
        }
    
        String response;
        serializeJson(jsonDoc, response);
        request->send(200, "application/json", response);
    });    

    server.on("/gps-info", HTTP_GET, [](AsyncWebServerRequest *request) {
        JsonDocument jsonDoc;

        // Short wait: the web server must not block on the GPS task.
        if (!xSemaphoreTake(gpsDataMutex, pdMS_TO_TICKS(100))) {
            request->send(503, "application/json", "{\"error\": \"GPS data busy, try again\"}");
            return;
        }
        GPSData snapshot = gpsData;
        xSemaphoreGive(gpsDataMutex);

        bool imperial = settings.unitSystem == IMPERIAL;

        // Original fields (used by the Home page)
        jsonDoc["latitude"] = snapshot.latitude;
        jsonDoc["longitude"] = snapshot.longitude;
        jsonDoc["speed"] = snapshot.speed;
        jsonDoc["altitude"] = snapshot.altitude;
        jsonDoc["course"] = snapshot.course;
        jsonDoc["time"] = snapshot.time;
        jsonDoc["date"] = snapshot.date;
        jsonDoc["hdop"] = snapshot.hdop;
        jsonDoc["satelliteCount"] = snapshot.satelliteCount;
        jsonDoc["signalQuality"] = snapshot.signalQuality;
        jsonDoc["timezone"] = settings.timezone;
        jsonDoc["timeToFirstFix"] = snapshot.ttffMs;

        // Receiver status and diagnostics (Status page)
        jsonDoc["enabled"] = settings.enableGPS;
        jsonDoc["status"] = !settings.enableGPS ? "disabled"
                          : (snapshot.status[0] ? snapshot.status : "no data");
        jsonDoc["fixType"] = snapshot.fixType;
        jsonDoc["satellitesInView"] = snapshot.satellitesInView;
        if (snapshot.fixAgeMs != UINT32_MAX) jsonDoc["fixAgeMs"] = snapshot.fixAgeMs;
        jsonDoc["charsProcessed"] = snapshot.charsProcessed;
        jsonDoc["passedChecksum"] = snapshot.passedChecksum;
        jsonDoc["failedChecksum"] = snapshot.failedChecksum;
        jsonDoc["sentencesWithFix"] = snapshot.sentencesWithFix;
        jsonDoc["tzName"] = snapshot.tzName;
        jsonDoc["speedUnit"] = imperial ? "mph" : "km/h";
        jsonDoc["altitudeUnit"] = imperial ? "ft" : "m";
        jsonDoc["lowSpeedThreshold"] = settings.lowSpeedThreshold;
        // Mirrors the check in decodeAlertData_v2: priority alerts are muted at or below the threshold.
        jsonDoc["lowSpeedMuteActive"] = gpsAvailable && snapshot.speed <= settings.lowSpeedThreshold;

        String jsonResponse;
        serializeJson(jsonDoc, jsonResponse);
        request->send(200, "application/json", jsonResponse); });

    // Per-satellite data for the GPS page's sky plot and signal bars
    server.on("/gps-sky", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!settings.enableGPS) {
            request->send(200, "application/json", "{\"enabled\":false,\"satellites\":[]}");
            return;
        }
        std::vector<SkySat> sats(MAX_SKY_SATS);
        int count = copySkySatellites(sats.data(), sats.size(), pdMS_TO_TICKS(100));
        if (count < 0) {
            request->send(503, "application/json", "{\"error\": \"GPS data busy, try again\"}");
            return;
        }

        JsonDocument jsonDoc;
        jsonDoc["enabled"] = true;
        JsonArray list = jsonDoc["satellites"].to<JsonArray>();
        for (int i = 0; i < count; i++) {
            const SkySat &s = sats[i];
            JsonObject o = list.add<JsonObject>();
            o["sys"] = gnssSystemName(s.system);
            o["prn"] = s.prn;
            if (s.elevation >= 0) o["el"] = s.elevation;
            if (s.azimuth >= 0) o["az"] = s.azimuth;
            o["snr"] = s.snr;
            o["used"] = s.used;
        }

        String jsonResponse;
        serializeJson(jsonDoc, jsonResponse);
        request->send(200, "application/json", jsonResponse);
    });

    // Obstruction map: average SNR by direction relative to the car. RAM only.
    server.on("/gps-obstruction", HTTP_GET, [](AsyncWebServerRequest *request) {
        std::vector<ObstructionCell> cells(OBST_AZ_BINS * OBST_EL_BINS);
        uint32_t samples = 0;
        bool recording = false;
        if (copyObstructionMap(cells.data(), &samples, &recording, pdMS_TO_TICKS(100)) < 0) {
            request->send(503, "application/json", "{\"error\": \"GPS data busy, try again\"}");
            return;
        }
        bool imperial = settings.unitSystem == IMPERIAL;
        // Flat arrays, azimuth-major: index = azBin * elBins + elBin. null = no readings.
        String json;
        json.reserve(3200);
        json += "{\"enabled\":";
        json += settings.enableGPS ? "true" : "false";
        json += ",\"recording\":";
        json += recording ? "true" : "false";
        json += ",\"samples\":" + String(samples);
        json += ",\"stepDeg\":" + String(OBST_STEP_DEG);
        json += ",\"azBins\":" + String(OBST_AZ_BINS);
        json += ",\"elBins\":" + String(OBST_EL_BINS);
        json += ",\"minSpeed\":" + String(imperial ? OBST_MIN_SPEED_MPH : OBST_MIN_SPEED_MPH * 1.609f, 0);
        json += ",\"speedUnit\":\"";
        json += imperial ? "mph" : "km/h";
        json += "\",\"snr\":[";
        for (size_t i = 0; i < cells.size(); i++) {
            if (i) json += ',';
            json += cells[i].samples ? String(cells[i].snr, 1) : String("null");
        }
        json += "],\"n\":[";
        for (size_t i = 0; i < cells.size(); i++) {
            if (i) json += ',';
            json += String(cells[i].samples);
        }
        json += "]}";
        request->send(200, "application/json", json);
    });

    server.on("/gps-obstruction/reset", HTTP_POST, [](AsyncWebServerRequest *request) {
        if (resetObstructionMap(pdMS_TO_TICKS(200))) request->send(200, "application/json", "{\"ok\":true}");
        else request->send(503, "application/json", "{\"error\": \"GPS data busy, try again\"}");
    });

    server.on("/lockout-settings", HTTP_GET, [](AsyncWebServerRequest *request) {
        JsonDocument jsonDoc;

        jsonDoc["autoLockoutsEnabled"] = autoLockoutSettings.enable;
        jsonDoc["lockoutRadius"] = autoLockoutSettings.radius;
        jsonDoc["lockoutThreshold"] = autoLockoutSettings.minThreshold;
        jsonDoc["lockoutLearnTime"] = autoLockoutSettings.learningTime;
        jsonDoc["lockoutColor"] = autoLockoutSettings.lockoutColor;
        jsonDoc["setLockoutColor"] = autoLockoutSettings.setLockoutColor;
        jsonDoc["requiredAlertCount"] = autoLockoutSettings.requiredAlerts;
        jsonDoc["inactiveTime"] = autoLockoutSettings.inactiveTime;
        jsonDoc["lockoutBands"] = autoLockoutSettings.bands;
        jsonDoc["lockoutFreqTolerance"] = autoLockoutSettings.freqTolerance;

        String jsonResponse;
        serializeJson(jsonDoc, jsonResponse);
        request->send(200, "application/json", jsonResponse); 
    });
    
    server.on("/stats", HTTP_GET, handleStatusRequest);
    server.on("/api/status", HTTP_GET, handleStatusRequest);
    server.on("/board-info", HTTP_GET, [](AsyncWebServerRequest *request) {
        JsonDocument jsonDoc;

        jsonDoc["manufacturer"] = manufacturerName;
        jsonDoc["model"] = modelNumber;
        jsonDoc["serial"] = serialNumber;
        jsonDoc["softwareVersion"] = softwareRevision;

        // User Byte 0
        JsonObject configJson = jsonDoc.createNestedObject("config");
        configJson["Mode"] = globalConfig.mode;
        configJson["X Band"] = globalConfig.xBand ? "On" : "Off";
        configJson["K Band"] = globalConfig.kBand ? "On" : "Off";
        configJson["Ka Band"] = globalConfig.kaBand ? "On" : "Off";
        configJson["Laser"] = globalConfig.laserBand ? "On" : "Off";
        configJson["Mute to"] = globalConfig.muteTo;
        configJson["Bogey-Lock Loud after muting"] = globalConfig.bogeyLockLoud ? "On" : "Off";
        configJson["X and K Rear Mute in Logic Modes"] = globalConfig.rearMute ? "Off" : "On";
        configJson["Ku Band"] = globalConfig.kuBand ? "Off" : "On";

        // User Byte 1
        configJson["Euro Mode"] = globalConfig.euro ? "Off" : "On";
        configJson["K-Verifier"] = globalConfig.kVerifier ? "On" : "Off";
        configJson["Rear Laser"] = globalConfig.rearLaser ? "On" : "Off";
        configJson["Custom Frequencies"] = globalConfig.customFreqEnabled ? "Disabled" : "Enabled";
        configJson["Ka Always Priority Alert"] = globalConfig.kaAlwaysPrio ? "Off" : "On";
        configJson["Fast Laser Detection"] = globalConfig.fastLaserDetection ? "On" : "Off";
        configJson["Ka Sensitivity"] = globalConfig.kaSensitivity;

        // User Byte 2
        configJson["Startup Sequence"] = globalConfig.startupSequence ? "On" : "Off";
        configJson["Resting Display"] = globalConfig.restingDisplay ? "On" : "Off";
        configJson["BSM Plus"] = globalConfig.bsmPlus ? "Off" : "On";
        configJson["Auto Mute"] = globalConfig.autoMute;
        configJson["K Sensitivity"] = globalConfig.kSensitivity;

        // User Byte 3
        configJson["X Sensitivity"] = globalConfig.xSensitivity;
        configJson["MRCT Photo"] = globalConfig.mrctPhoto ? "Off" : "On";
        configJson["DriveSafe 3D Photo"] = globalConfig.driveSafe3dPhoto ? "Off" : "On";
        configJson["DriveSafe 3DHD Photo"] = globalConfig.driveSafe3dHdPhoto ? "Off" : "On";
        configJson["Redflex Halo Photo"] = globalConfig.redflexHaloPhoto ? "Off" : "On";
        configJson["Redflex NK7 Photo"] = globalConfig.redflexNK7Photo ? "Off" : "On";
        configJson["Ekin Photo"] = globalConfig.ekinPhoto ? "Off" : "On";
        configJson["Photo Verifier"] = globalConfig.photoVerifier ? "Off" : "On";
        
        configJson["Main Volume"] = globalConfig.mainVolume;
        configJson["Muted Volume"] = globalConfig.mutedVolume;

        JsonObject sweepSettingsJson = jsonDoc.createNestedObject("sweepSettings");
        // TODO: any use for this outside of the internal logic?
        //sweepSettingsJson["maxSweepIndex"] = globalConfig.maxSweepIndex;
        
        JsonArray sectionArray = sweepSettingsJson.createNestedArray("sweepSections");
        for (const auto& section : globalConfig.sections) {
            JsonObject sectionObj = sectionArray.createNestedObject();
            sectionObj["lowerBound"] = section.first;
            sectionObj["upperBound"] = section.second;
        }

        JsonArray sweepsArray = sweepSettingsJson.createNestedArray("customSweeps");
        for (const auto& section : globalConfig.sweeps) {
            JsonObject sectionObj = sweepsArray.createNestedObject();
            sectionObj["lowerBound"] = section.first;
            sectionObj["upperBound"] = section.second;
        }
        
        JsonObject displaySettingsJson = jsonDoc.createNestedObject("displaySettings");
        displaySettingsJson["brightness"] = settings.brightness;
        displaySettingsJson["wifiMode"] = settings.wifiMode;
        displaySettingsJson["localSSID"] = settings.localSSID;
        displaySettingsJson["localPW"] = settings.localPW.isEmpty() ? "" : PASSWORD_MASK;
        displaySettingsJson["disableBLE"] = settings.disableBLE;
        displaySettingsJson["proxyBLE"] = settings.proxyBLE;
        displaySettingsJson["useV1LE"] = settings.useV1LE;
        displaySettingsJson["timezone"] = settings.timezone;
        displaySettingsJson["enableGPS"] = settings.enableGPS;
        displaySettingsJson["enableWifi"] = settings.enableWifi;
        displaySettingsJson["lowSpeedThreshold"] = settings.lowSpeedThreshold;
        displaySettingsJson["displayOrientation"] = settings.displayOrientation;
        displaySettingsJson["isPortraitMode"] = settings.isPortraitMode;
        displaySettingsJson["useDefaultV1Mode"] = settings.useDefaultV1Mode;
        displaySettingsJson["turnOffDisplay"] = settings.turnOffDisplay;
        displaySettingsJson["onlyDisplayBTIcon"] = settings.onlyDisplayBTIcon;
        displaySettingsJson["displayTest"] = settings.displayTest;
        displaySettingsJson["unitSystem"] =
            (settings.unitSystem == IMPERIAL) ? "Imperial" : "Metric";
        displaySettingsJson["muteToGray"] = settings.muteToGray;
        displaySettingsJson["colorBars"] = settings.colorBars;
        displaySettingsJson["showBogeys"] = settings.showBogeyCount;

        JsonArray wifiArray = displaySettingsJson.createNestedArray("wifiCredentials");
        for (const auto& cred : settings.wifiCredentials) {
            JsonObject wifiObj = wifiArray.createNestedObject();
            wifiObj["ssid"] = cred.ssid;
            wifiObj["password"] = cred.password.isEmpty() ? "" : PASSWORD_MASK;
        }

        char hexColor[8];
        sprintf(hexColor, "#%06X", settings.textColor & 0xFFFFFF);
        //Serial.printf("Stored color value: 0x%06X\n", settings.textColor & 0xFFFFFF);
        displaySettingsJson["textColor"] = hexColor;

        String jsonResponse;
        serializeJson(jsonDoc, jsonResponse);
        request->send(200, "application/json", jsonResponse); 
    });

    server.on("/updateFirmware", HTTP_POST, [](AsyncWebServerRequest *request) {
        bool reboot = !Update.hasError();
        AsyncWebServerResponse* response = request->beginResponse(200, "text/plain",
            reboot ? "Update Success! Rebooting..." : "Update Failed!");
        response->addHeader("Connection", "close");
        request->send(response);
        if (reboot) {
            isRebootPending = true;
            rebootTime = millis();
            } }, [](AsyncWebServerRequest *request, String filename, size_t index, uint8_t *data, size_t len, bool final) {
            if (!index) {
                Serial.printf("Update Start: %s\n", filename.c_str());
                if (!Update.begin(UPDATE_SIZE_UNKNOWN)) {
                    Update.printError(Serial);
                }
            }
            if (Update.write(data, len) != len) {
                Update.printError(Serial);
            }
            if (final) {
                if (Update.end(true)) {
                    Serial.printf("Update Success: %u bytes\n", index + len);
                } else {
                    Update.printError(Serial);
                }
            } 
    });

    server.on("/updateFilesystem", HTTP_POST, [](AsyncWebServerRequest *request) {
        // Runs once the whole upload is in. Report the real result and only reboot on
        // success, using the same delayed reboot as the firmware update so the reply
        // reaches the browser first.
        bool ok = !Update.hasError();
        String message = ok
            ? String("Filesystem updated. Rebooting...")
            : String("Filesystem update failed: ") + Update.errorString() +
              ". The web files may be damaged; flash littlefs.bin again over USB if pages stop loading.";
        AsyncWebServerResponse *response = request->beginResponse(ok ? 200 : 500, "text/plain", message);
        response->addHeader("Connection", "close");
        request->send(response);
        if (ok) {
            isRebootPending = true;
            rebootTime = millis();
        }
        }, [](AsyncWebServerRequest *request, const String& filename, size_t index, uint8_t *data, size_t len, bool final) {
        if (!index) {
            Serial.printf("Starting filesystem update: %s\n", filename.c_str());
            if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_SPIFFS)) {
                Update.printError(Serial);
            }
        }
        if (Update.hasError()) return; // stop writing after the first error
        if (Update.write(data, len) != len) {
            Update.printError(Serial);
        }
        if (final) {
            if (Update.end(true)) {
                Serial.printf("Filesystem update successful: %u bytes\n", index + len);
            } else {
                Update.printError(Serial);
            }
        }
    });

    server.on("/uploadFile", HTTP_POST, handleUploadRequest, handleUploadChunk);

    // AsyncCallbackJsonWebHandler buffers the whole body (it can arrive in several
    // TCP chunks) and parses it once; it replies 400 on bad JSON, 413 if too large.
    auto *lockoutSettingsHandler = new AsyncCallbackJsonWebHandler("/updateLockoutSettings",
        [](AsyncWebServerRequest *request, JsonVariant &json) {
            JsonObject doc = json.as<JsonObject>();
            if (doc.isNull()) {
                request->send(400, "application/json", "{\"error\": \"Expected a JSON object\"}");
                return;
            }
            preferences.begin("lockoutSettings", false);

            Serial.println("Lockout settings updated:");
            // Keys must match loadLockoutSettings(). Out-of-range values are rejected
            // rather than stored, so a bad request cannot leave lockouts misconfigured.
            String rejected;
            auto intInRange = [&](const char *field, int lo, int hi, int &out) {
                if (!doc.containsKey(field)) return false;
                int v = doc[field].as<int>();
                if (!doc[field].is<int>() || v < lo || v > hi) {
                    rejected += rejected.isEmpty() ? field : String(", ") + field;
                    return false;
                }
                out = v;
                Serial.printf("%s: %d\n", field, v);
                return true;
            };

            if (doc.containsKey("autoLockoutsEnabled")) {
                autoLockoutSettings.enable = doc["autoLockoutsEnabled"].as<bool>();
                Serial.println("autoLockoutsEnabled: " + String(autoLockoutSettings.enable));
                preferences.putBool("enable", autoLockoutSettings.enable);
            }
            if (doc.containsKey("setLockoutColor")) {
                autoLockoutSettings.setLockoutColor = doc["setLockoutColor"].as<bool>();
                Serial.println("setLockoutColor: " + String(autoLockoutSettings.setLockoutColor));
                preferences.putBool("setLockoutColor", autoLockoutSettings.setLockoutColor);
            }
            if (intInRange("requiredAlertCount", 2, 10, autoLockoutSettings.requiredAlerts))
                preferences.putInt("requiredAlerts", autoLockoutSettings.requiredAlerts);
            if (intInRange("lockoutLearnTime", 1, 168, autoLockoutSettings.learningTime))   // hours
                preferences.putInt("learningTime", autoLockoutSettings.learningTime);
            if (intInRange("lockoutThreshold", 1, 8, autoLockoutSettings.minThreshold))     // signal bars
                preferences.putInt("minThreshold", autoLockoutSettings.minThreshold);
            if (intInRange("lockoutRadius", 100, 2000, autoLockoutSettings.radius))         // metres
                preferences.putInt("lockoutRadius", autoLockoutSettings.radius);
            if (intInRange("inactiveTime", 1, 12, autoLockoutSettings.inactiveTime))        // months
                preferences.putInt("inactiveTime", autoLockoutSettings.inactiveTime);
            if (doc.containsKey("lockoutFreqTolerance")) {
                int mhz = doc["lockoutFreqTolerance"] | -1;
                if (isLockoutFreqTolerance(mhz)) {
                    autoLockoutSettings.freqTolerance = mhz;
                    preferences.putInt("freqTolerance", mhz);
                } else {
                    rejected += rejected.isEmpty() ? "lockoutFreqTolerance" : ", lockoutFreqTolerance";
                }
            }
            if (doc.containsKey("lockoutBands")) {
                int bands = doc["lockoutBands"] | -1;
                if (bands >= 0 && bands <= LOCKOUT_BANDS_ALL) {
                    autoLockoutSettings.bands = bands;
                    preferences.putUChar("lockoutBands", autoLockoutSettings.bands);
                } else {
                    rejected += rejected.isEmpty() ? "lockoutBands" : ", lockoutBands";
                }
            }
            if (doc.containsKey("lockoutColor")) {
                // "#rrggbb" only: hexToUint32 turns anything else into black.
                String color = doc["lockoutColor"].as<String>();
                bool valid = color.length() == 7 && color[0] == '#';
                for (int i = 1; valid && i < 7; i++) valid = isxdigit((unsigned char)color[i]);
                if (valid) {
                    autoLockoutSettings.lockoutColor = hexToUint32(color);
                    preferences.putUInt("lockoutColor", autoLockoutSettings.lockoutColor);
                } else {
                    rejected += rejected.isEmpty() ? "lockoutColor" : ", lockoutColor";
                }
            }
            preferences.end();

            if (!rejected.isEmpty()) {
                request->send(400, "application/json", "{\"error\": \"Out of range: " + rejected + "\"}");
                return;
            }

            request->send(200, "application/json", "{\"message\": \"Lockout settings updated successfully!\"}");
    });
    lockoutSettingsHandler->setMethod(HTTP_POST);
    lockoutSettingsHandler->setMaxContentLength(2048);
    server.addHandler(lockoutSettingsHandler);

    auto *lockoutDeleteHandler = new AsyncCallbackJsonWebHandler("/lockouts/delete",
        [](AsyncWebServerRequest *request, JsonVariant &json) {
            JsonObject doc = json.as<JsonObject>();
            if (doc.isNull() || !doc["id"].is<unsigned int>() || !doc["ts"].is<unsigned long>()) {
                request->send(400, "application/json", "{\"error\": \"Expected {id, ts}\"}");
                return;
            }
            if (!deleteLockout(doc["id"].as<unsigned int>(), doc["ts"].as<uint32_t>())) {
                request->send(404, "application/json", "{\"error\": \"Lockout not found; reload the page\"}");
                return;
            }
            request->send(200, "application/json", "{\"message\": \"Lockout deleted\"}");
    });
    lockoutDeleteHandler->setMethod(HTTP_POST);
    lockoutDeleteHandler->setMaxContentLength(256);
    server.addHandler(lockoutDeleteHandler);

    // Update page: back up and restore the lockout list. Not under /lockouts/: the GET route
    // for /lockouts also answers /lockouts/<anything>.
    server.on("/api/lockouts-backup", HTTP_GET, [](AsyncWebServerRequest *request) {
        // A byte-buffer response would read the buffer after this handler returns, so the
        // filler below owns its copy until the last byte is sent.
        auto image = std::make_shared<std::vector<uint8_t>>(lockoutBackup());
        AsyncWebServerResponse *response = request->beginResponse("application/octet-stream", image->size(),
            [image](uint8_t *buffer, size_t maxLen, size_t index) -> size_t {
                if (index >= image->size()) return 0;
                size_t n = std::min(maxLen, image->size() - index);
                memcpy(buffer, image->data() + index, n);
                return n;
            });
        response->addHeader("Content-Disposition", "attachment; filename=\"lockouts.bin\"");
        response->addHeader("Cache-Control", "no-store");
        request->send(response);
    });
    server.on("/api/lockouts-restore", HTTP_POST, handleRestoreRequest, handleRestoreChunk);

    auto *settingsHandler = new AsyncCallbackJsonWebHandler("/updateSettings",
        [](AsyncWebServerRequest *request, JsonVariant &json) {
            JsonObject doc = json.as<JsonObject>();
            if (doc.isNull()) {
                request->send(400, "application/json", "{\"error\": \"Expected a JSON object\"}");
                return;
            }
            preferences.begin("settings", false);

            Serial.println("Settings updated:");
            if (doc.containsKey("brightness")) {
                settings.brightness = doc["brightness"].as<u8_t>();
                Serial.println("brightness: " + String(settings.brightness));
                preferences.putUInt("brightness", settings.brightness);
                // Applied from loop(): display commands must stay on the task that owns the SPI transfers.
                pendingBrightness.store(settings.brightness);
            }
            if (doc.containsKey("wifiMode")) {
                int mode = doc["wifiMode"].as<int>();
            
                if (mode >= WIFI_MODE_STA && mode <= WIFI_MODE_APSTA) {
                    if (settings.wifiMode != static_cast<wifi_mode_t>(mode)) {

                        settings.wifiMode = static_cast<wifi_mode_t>(mode);
                        preferences.putInt("wifiMode", mode);

                        Serial.printf("wifiMode changed → %d, reboot scheduled\n", mode);
                        isRebootPending = true;

                    } else {
                        Serial.println("wifiMode unchanged — no reboot");
                    }
                } else {
                    Serial.println("Invalid wifiMode received!");
                }
            }
            if (doc.containsKey("wifiCredentials") && doc["wifiCredentials"].is<JsonArray>()) {
                JsonArray wifiCredentials = doc["wifiCredentials"].as<JsonArray>();
                int networkCount = min((int)wifiCredentials.size(), MAX_WIFI_NETWORKS);

                // /board-info sends masked passwords, so read the stored ones before the
                // slots are cleared; a network whose password comes back masked keeps its own.
                std::vector<std::pair<String, String>> storedNetworks;
                for (int i = 0; i < MAX_WIFI_NETWORKS; i++) {
                    String ssidKey = "wifi_ssid_" + String(i);
                    String passKey = "wifi_pass_" + String(i);
                    if (preferences.isKey(ssidKey.c_str())) {
                        storedNetworks.push_back({
                            preferences.getString(ssidKey.c_str(), ""),
                            preferences.isKey(passKey.c_str()) ? preferences.getString(passKey.c_str(), "") : String("")
                        });
                    }
                }

                Serial.println("Updating WiFi credentials...");
                
                for (int i = 0; i < MAX_WIFI_NETWORKS; i++) {
                    preferences.remove(("wifi_ssid_" + String(i)).c_str());
                    preferences.remove(("wifi_pass_" + String(i)).c_str());
                }
                Serial.printf("Cleared %d old WiFi credential slots\n", MAX_WIFI_NETWORKS);

                for (int i = 0; i < networkCount; i++) {
                    JsonObject network = wifiCredentials[i];
                    if (network.containsKey("ssid") && network.containsKey("password")) {
                        String ssid = network["ssid"].as<String>();
                        String password = network["password"].as<String>();
                        if (password == PASSWORD_MASK) {
                            password = "";
                            for (const auto &stored : storedNetworks) {
                                if (stored.first == ssid) { password = stored.second; break; }
                            }
                            if (password.isEmpty()) {
                                Serial.println("No stored password for " + ssid + "; saving it without one");
                            }
                        }

                        Serial.println("Storing WiFi network " + String(i) + ": " + ssid);
                        preferences.putString(("wifi_ssid_" + String(i)).c_str(), ssid);
                        preferences.putString(("wifi_pass_" + String(i)).c_str(), password);
                    }
                }
                
                preferences.putInt("networkCount", networkCount);
                Serial.println("Total networks stored: " + String(networkCount));

                // Reload saved credentials after the response, including an empty list.
                // An immediate reconnect would reuse the old in-memory list.
                isRebootPending = true;
                rebootTime = millis();
            }
            if (doc.containsKey("localSSID")) {
                settings.localSSID = doc["ssid"].as<String>();
                Serial.println("ssid: " + settings.localSSID);
                preferences.putString("ssid", settings.localSSID);
            }
            if (doc.containsKey("localPW")) {
                settings.localPW = doc["password"].as<String>();
                Serial.println("password: " + settings.localPW);
                preferences.putString("password", settings.localPW);
            }
            if (doc.containsKey("disableBLE")) {
                settings.disableBLE = doc["disableBLE"].as<bool>();
                Serial.println("disableBLE: " + String(settings.disableBLE));
                preferences.putBool("disableBLE", settings.disableBLE);
            }
            if (doc.containsKey("proxyBLE")) {
                settings.proxyBLE = doc["proxyBLE"].as<bool>();
                Serial.println("proxyBLE: " + String(settings.proxyBLE));
                preferences.putBool("proxyBLE", settings.proxyBLE);
            }
            if (doc.containsKey("useV1LE")) {
                settings.useV1LE = doc["useV1LE"].as<bool>();
                Serial.println("useV1LE: " + String(settings.useV1LE));
                preferences.putBool("useV1LE", settings.useV1LE);
                disconnectCurrentDevice();
            }
            if (doc.containsKey("enableGPS")) {
                settings.enableGPS = doc["enableGPS"].as<bool>();
                Serial.println("enableGPS: " + String(settings.enableGPS));
                preferences.putBool("enableGPS", settings.enableGPS);
                isRebootPending = true;
            }
            if (doc.containsKey("lowSpeedThreshold")) {
                settings.lowSpeedThreshold = doc["lowSpeedThreshold"].as<int>();
                Serial.println("lowSpeedThreshold: " + String(settings.lowSpeedThreshold));
                preferences.putInt("lowSpeedThres", settings.lowSpeedThreshold);
            }
            if (doc.containsKey("displayOrientation")) {
                settings.displayOrientation = doc["displayOrientation"].as<int>();
                Serial.println("displayOrientation: " + String(settings.displayOrientation));
                preferences.putInt("displayOrient", settings.displayOrientation);
                settings.isPortraitMode = (settings.displayOrientation == 1 || settings.displayOrientation == 3);
                isRebootPending = true;
            }
            if (doc.containsKey("textColor")) {
                settings.textColor = hexToUint32(doc["textColor"].as<String>());
                Serial.println("textColor: " + String(settings.textColor));
                preferences.putUInt("textColor", settings.textColor);
            }
            if (doc.containsKey("useDefaultV1Mode")) {
                settings.useDefaultV1Mode = doc["useDefaultV1Mode"].as<bool>();
                Serial.println("useDefaultV1Mode: " + String(settings.useDefaultV1Mode));
                preferences.putBool("useDefMode", settings.useDefaultV1Mode);
            }
            if (doc.containsKey("displayTest")) {
                settings.displayTest = doc["displayTest"].as<bool>();
                Serial.println("displayTest: " + String(settings.displayTest));
                preferences.putBool("displayTest", settings.displayTest);
                isRebootPending = true;
            }
            if (doc.containsKey("onlyDisplayBTIcon")) {
                settings.onlyDisplayBTIcon = doc["onlyDisplayBTIcon"].as<bool>();
                Serial.println("onlyDisplayBTIcon: " + String(settings.onlyDisplayBTIcon));
                preferences.putBool("onlyDispBTIcon", settings.onlyDisplayBTIcon);
                // Skip the write if no V1 is connected (the pointer is null before the first
                // connect); displayReader() re-sends it on connect when turnOffDisplay is set.
                // The packet is 8 bytes (2-byte payload + checksum + end byte).
                if (bt_connected && clientWriteCharacteristic) {
                    clientWriteCharacteristic->writeValue(
                        (uint8_t*)Packet::reqTurnOffMainDisplay(settings.onlyDisplayBTIcon ? 0x01 : 0x00), 8, false);
                }
            }
            if (doc.containsKey("turnOffDisplay")) {
                settings.turnOffDisplay = doc["turnOffDisplay"].as<bool>();
                Serial.println("turnOffDisplay: " + String(settings.turnOffDisplay));
                preferences.putBool("turnOffDisplay", settings.turnOffDisplay);
            }
            if (doc.containsKey("unitSystem")) {
                const char* uStr = doc["unitSystem"];
                if (strcmp(uStr, "Metric") == 0) {
                    settings.unitSystem = METRIC;
                } else {
                    settings.unitSystem = IMPERIAL;
                }
                Serial.println("unitSystem: " + settings.unitSystem);
                preferences.putString("unitSystem", uStr);
            }
            if (doc.containsKey("muteToGray")) {
                settings.muteToGray = doc["muteToGray"].as<bool>();
                Serial.println("muteToGray: " + String(settings.muteToGray));
                preferences.putBool("muteToGray", settings.muteToGray);
            }
            if (doc.containsKey("colorBars")) {
                settings.colorBars = doc["colorBars"].as<bool>();
                Serial.println("colorBars: " + String(settings.colorBars));
                preferences.putBool("colorBars", settings.colorBars);
            }
            if (doc.containsKey("showBogeys")) {
                settings.showBogeyCount = doc["showBogeys"].as<bool>();
                Serial.println("showBogeys: " + String(settings.showBogeyCount));
                preferences.putBool("showBogeys", settings.showBogeyCount);
            }
            if (doc.containsKey("timezone")) {
                settings.timezone = doc["timezone"].as<String>();
                Serial.println("timezone: " + settings.timezone);
                preferences.putString("timezone", settings.timezone);
                requestTimezoneApply(); // the GPS task picks it up, no reboot needed
            }
            preferences.end();


            // Tell the page when the save needs a restart (checkReboot runs ~3 s from now)
            request->send(200, "application/json", isRebootPending
                ? "{\"message\": \"Settings updated successfully!\", \"reboot\": true}"
                : "{\"message\": \"Settings updated successfully!\", \"reboot\": false}");
    });
    settingsHandler->setMethod(HTTP_POST);
    settingsHandler->setMaxContentLength(8192);
    server.addHandler(settingsHandler);

    server.on("/auth/discovery", HTTP_ANY, [](AsyncWebServerRequest *request){
        request->send(204);
    });

    server.onNotFound([](AsyncWebServerRequest *request){
        request->send(404);
    });

    setupLogRoutes();

    server.begin();
    webStarted = true;
}
