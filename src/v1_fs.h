#ifndef SPIFFS_FILE_MANAGER_H
#define SPIFFS_FILE_MANAGER_H

#include <SPIFFS.h>
#include "v1_config.h"

std::vector<String> getLogFileList();
void ensureLogDir();
String getLogFilename(uint32_t timestamp);
bool initStorage();
void pruneOldLogFiles();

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
