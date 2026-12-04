#include "v1_config.h"
#include "v1_fs.h"

#include "FS.h"
#include "LittleFS.h"
#include <ArduinoJson.h>

constexpr size_t MAX_LOG_FILES = 30; // Keep the last 30 "days"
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

void pruneOldLogFiles() {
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

    std::sort(files.begin(), files.end());

    while (files.size() > MAX_LOG_FILES) {
        String toDelete = files.front();
        if (LittleFS.remove(toDelete)) Serial.printf("Deleted old log file: %s\n", toDelete.c_str());
        else Serial.printf("Could not delete old log file: %s\n", toDelete.c_str());
        files.erase(files.begin());
    }
    Serial.printf("Log files retained: %d\n", files.size());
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
