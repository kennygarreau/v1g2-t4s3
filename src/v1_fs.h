#ifndef SPIFFS_FILE_MANAGER_H
#define SPIFFS_FILE_MANAGER_H

#include <SPIFFS.h>
#include "v1_config.h"

std::vector<String> getLogFileList();
void ensureLogDir();
String getLogFilename(uint32_t timestamp);
bool initStorage();
// Alert logs are kept this many days; 0 keeps them until space runs low.
constexpr int LOG_KEEP_DAYS_CHOICES[] = {0, 30, 90, 180, 365};
constexpr int LOG_KEEP_DAYS_DEFAULT = 365;
bool isLogKeepDays(int days);
void loadLogSettings();          // once at boot
int getLogKeepDays();
bool setLogKeepDays(int days);   // false if days is not one of the choices
// Delete log files older than the keep setting (today: days since 1970, 0 if unknown), and the
// oldest ones if the file system is nearly full.
void pruneOldLogFiles(uint32_t today);

class SPIFFSFileManager {
private:

public:
    SPIFFSFileManager() {}

    bool init();
    File openFile(const char* filePath, const char* mode);
    void closeFile(File file);

    uint32_t getStorageTotal();
    uint32_t getStorageUsed();
};

#endif
