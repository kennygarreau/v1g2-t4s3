#include "v1_config.h"
#include "v1_fs.h"

#include "FS.h"
#include "LittleFS.h"
#include <ArduinoJson.h>
#include <Preferences.h>
#include <atomic>
#include <mutex>

// How long alert logs are kept, in days (0 = forever). Set on the Logs page.
static std::atomic<int> keepDays{LOG_KEEP_DAYS_DEFAULT};
// Even when keeping logs forever, the oldest days go once free space drops below this.
constexpr size_t LOG_MIN_FREE_BYTES = 256 * 1024;
constexpr size_t MAX_FILE_SIZE = 100 * 1024; // 100KB


bool initStorage() {
    if (!LittleFS.begin(true, "/littlefs", 10, "littlefs")) { 
        Serial.println("LittleFS mount failed");
        return false;
    }

    Serial.printf("LittleFS: Total=%d KB, Used=%d KB\n",
        LittleFS.totalBytes() / 1024, LittleFS.usedBytes() / 1024);
    ensureLogDir();
    return true;
}

String getLogFilename(uint32_t timestamp) {
    uint32_t daysSinceEpoch = timestamp / 86400;
    
    // Build path more explicitly
    String path = "/logs/";
    path += String(daysSinceEpoch);
    path += ".jsonl";
    
    //Serial.printf("[DEBUG] Generated filename: %s\n", path.c_str());
    
    return path;
}

void ensureLogDir() {
    if (!LittleFS.exists("/logs")) {
        LittleFS.mkdir("/logs");
    }
}

bool isLogKeepDays(int days) {
    for (int choice : LOG_KEEP_DAYS_CHOICES) {
        if (days == choice) return true;
    }
    return false;
}

void loadLogSettings() {
    Preferences prefs;
    prefs.begin("logSettings", true);
    int days = prefs.getInt("keepDays", LOG_KEEP_DAYS_DEFAULT);
    prefs.end();
    keepDays = isLogKeepDays(days) ? days : LOG_KEEP_DAYS_DEFAULT;
}

int getLogKeepDays() {
    return keepDays.load();
}

bool setLogKeepDays(int days) {
    if (!isLogKeepDays(days)) return false;
    Preferences prefs;
    prefs.begin("logSettings", false);
    prefs.putInt("keepDays", days);
    prefs.end();
    keepDays = days;
    return true;
}

void pruneOldLogFiles(uint32_t today) {
    static std::mutex pruneMutex;  // the 2-minute save and the Logs page can both prune
    std::lock_guard<std::mutex> lock(pruneMutex);

    File root = LittleFS.open("/logs");
    if (!root || !root.isDirectory()) return;

    std::vector<String> files;
    File file = root.openNextFile();
    while (file) {
        // name() is only the file name ("20790.jsonl"); remove() needs the full path.
        if (!file.isDirectory() && String(file.name()).endsWith(".jsonl")) {
            files.push_back("/logs/" + String(file.name()));
        }
        file = root.openNextFile();
    }
    root.close();

    // Oldest first: the names are days since 1970, all the same length.
    std::sort(files.begin(), files.end());

    auto removeOldest = [&](const char *why) {
        String path = files.front();
        files.erase(files.begin());
        if (LittleFS.remove(path)) Serial.printf("Deleted log file %s (%s)\n", path.c_str(), why);
        else Serial.printf("Could not delete log file %s\n", path.c_str());
    };

    // Days older than the keep setting. today is 0 when the time is unknown: skip this part.
    const int days = keepDays.load();
    if (days > 0 && today > (uint32_t)days) {
        const uint32_t oldestKept = today - days + 1;  // keep today and the days before it
        while (!files.empty() && (uint32_t)files.front().substring(6).toInt() < oldestKept) {
            removeOldest("older than the keep setting");
        }
    }

    // Never let the logs fill the file system: lockouts and the web pages live there too.
    while (files.size() > 1 && LittleFS.totalBytes() - LittleFS.usedBytes() < LOG_MIN_FREE_BYTES) {
        removeOldest("low on space");
    }
    Serial.printf("Log files kept: %u\n", (unsigned)files.size());
}

std::vector<String> getLogFileList() {
    std::vector<String> files;
    File root = LittleFS.open("/logs");
    if (!root || !root.isDirectory()) return files;

    File file = root.openNextFile();
    while (file) {
        if (!file.isDirectory()) {
            String fileName = String(file.name());
            
            if (!fileName.startsWith("/logs/")) {
                fileName = "/logs/" + fileName;
            }

            if (fileName.endsWith(".jsonl")) {
                files.push_back(fileName);
            }
        }
        file = root.openNextFile();
    }

    std::sort(files.rbegin(), files.rend());
    return files;
}

bool SPIFFSFileManager::init() {
    return LittleFS.begin();
}

File SPIFFSFileManager::openFile(const char* filePath, const char* mode) {
    return LittleFS.open(filePath, mode);
}

void SPIFFSFileManager::closeFile(File file) {
    file.close();
}

uint32_t SPIFFSFileManager::getStorageTotal() {
    uint32_t total = LittleFS.totalBytes();
    uint32_t totalKB = total / 1024;

    return totalKB;
}

uint32_t SPIFFSFileManager::getStorageUsed() {
    uint32_t used = LittleFS.usedBytes();
    uint32_t usedKB = used / 1024;

    return usedKB;
}
