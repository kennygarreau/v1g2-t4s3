#include "lockouts.h"
#include <LittleFS.h>
#include <math.h>
#include <mutex>
#include "v1_packet.h"

// The list lives in memory; every change rewrites /lockouts.bin in full. A save writes a
// temporary file first and then swaps it in, so a power cut mid-save keeps the old list
// (or, if it hits between the two steps, the new one is picked up from the temporary file).
static const char *LOCKOUT_FILE = "/lockouts.bin";
static const char *LOCKOUT_TEMP = "/lockouts.tmp";

struct LockoutFileHeader {
    uint32_t magic;       // LOCKOUT_MAGIC
    uint16_t version;     // LOCKOUT_VERSION
    uint16_t recordSize;  // sizeof(LockoutEntry) when written
    uint32_t count;
};
static const uint32_t LOCKOUT_MAGIC = 0x314B4F4C; // "LOK1"
static const uint16_t LOCKOUT_VERSION = 1;

static std::vector<LockoutEntry> lockouts;
static std::mutex lockoutsMutex;  // guards lockouts; held only briefly, never during flash I/O
static std::mutex saveMutex;      // one save at a time, so saves land in order

uint8_t lockoutBandBit(uint8_t band) {
    switch (band) {
        case BAND_X:     return LOCKOUT_BAND_X;
        case BAND_K:     return LOCKOUT_BAND_K;
        case BAND_KA:    return LOCKOUT_BAND_KA;
        case BAND_LASER: return LOCKOUT_BAND_LASER;
        default:         return 0;
    }
}

const char *lockoutBandName(uint8_t band) {
    switch (band) {
        case BAND_X:     return "X";
        case BAND_K:     return "K";
        case BAND_KA:    return "Ka";
        case BAND_LASER: return "Laser";
        default:         return "Unknown";
    }
}

static bool readLockoutFile(const char *path, std::vector<LockoutEntry> &out) {
    File file = LittleFS.open(path, FILE_READ);
    if (!file) return false;

    LockoutFileHeader header;
    bool ok = file.read(reinterpret_cast<uint8_t *>(&header), sizeof(header)) == sizeof(header) &&
              header.magic == LOCKOUT_MAGIC && header.version == LOCKOUT_VERSION &&
              header.recordSize == sizeof(LockoutEntry) &&
              file.size() == sizeof(header) + header.count * sizeof(LockoutEntry);
    if (ok) {
        out.resize(header.count);
        size_t bytes = header.count * sizeof(LockoutEntry);
        ok = bytes == 0 || file.read(reinterpret_cast<uint8_t *>(out.data()), bytes) == bytes;
    }
    file.close();
    if (!ok) {
        out.clear();
        Serial.printf("Lockouts: %s is not a valid lockout file\n", path);
    }
    return ok;
}

static bool saveLockouts() {
    std::lock_guard<std::mutex> saveLock(saveMutex);
    std::vector<LockoutEntry> snapshot = copyLockouts();

    File file = LittleFS.open(LOCKOUT_TEMP, FILE_WRITE);
    if (!file) {
        Serial.println("Lockouts: could not open the temporary file");
        return false;
    }
    LockoutFileHeader header = {LOCKOUT_MAGIC, LOCKOUT_VERSION, sizeof(LockoutEntry), (uint32_t)snapshot.size()};
    size_t bytes = snapshot.size() * sizeof(LockoutEntry);
    bool ok = file.write(reinterpret_cast<const uint8_t *>(&header), sizeof(header)) == sizeof(header) &&
              (bytes == 0 || file.write(reinterpret_cast<const uint8_t *>(snapshot.data()), bytes) == bytes);
    file.close();
    if (!ok) {
        Serial.println("Lockouts: write failed");
        LittleFS.remove(LOCKOUT_TEMP);
        return false;
    }

    if (LittleFS.exists(LOCKOUT_FILE)) LittleFS.remove(LOCKOUT_FILE);
    if (!LittleFS.rename(LOCKOUT_TEMP, LOCKOUT_FILE)) {
        Serial.println("Lockouts: could not replace the lockout file");
        return false;
    }
    Serial.printf("Lockouts: saved %u\n", (unsigned)snapshot.size());
    return true;
}

void loadLockouts() {
    std::vector<LockoutEntry> loaded;
    bool ok = readLockoutFile(LOCKOUT_FILE, loaded);
    if (!ok && LittleFS.exists(LOCKOUT_TEMP)) {
        // A save was cut off after removing the old file: the temporary file is the latest list.
        ok = readLockoutFile(LOCKOUT_TEMP, loaded);
        if (ok) LittleFS.rename(LOCKOUT_TEMP, LOCKOUT_FILE);
    }
    {
        std::lock_guard<std::mutex> lock(lockoutsMutex);
        lockouts.swap(loaded);
    }
    Serial.printf("Lockouts: loaded %u\n", (unsigned)lockoutCount());
}

std::vector<LockoutEntry> copyLockouts() {
    std::lock_guard<std::mutex> lock(lockoutsMutex);
    return lockouts;
}

size_t lockoutCount() {
    std::lock_guard<std::mutex> lock(lockoutsMutex);
    return lockouts.size();
}

bool addLockout(const LockoutEntry &entry) {
    {
        std::lock_guard<std::mutex> lock(lockoutsMutex);
        lockouts.push_back(entry);
    }
    return saveLockouts();
}

bool deleteLockout(size_t index, uint32_t timestamp) {
    {
        std::lock_guard<std::mutex> lock(lockoutsMutex);
        if (index >= lockouts.size() || lockouts[index].timestamp != timestamp) return false;
        lockouts.erase(lockouts.begin() + index);
    }
    saveLockouts();
    return true;
}

static double distanceMeters(double lat1, double lon1, double lat2, double lon2) {
    const double R = 6371000.0;
    const double toRad = M_PI / 180.0;
    double dLat = (lat2 - lat1) * toRad;
    double dLon = (lon2 - lon1) * toRad;
    double a = sin(dLat / 2) * sin(dLat / 2) +
               cos(lat1 * toRad) * cos(lat2 * toRad) * sin(dLon / 2) * sin(dLon / 2);
    return 2 * R * atan2(sqrt(a), sqrt(1 - a));
}

bool isLockedOut(double latitude, double longitude, uint8_t band, uint16_t freqMhz, int radiusMeters) {
    // Quick box test before the exact distance: degrees of latitude and longitude the radius spans here.
    const double latSpan = radiusMeters / 111320.0;
    const double cosLat = cos(latitude * M_PI / 180.0);
    const double lonSpan = cosLat > 0.01 ? latSpan / cosLat : 360.0;

    std::lock_guard<std::mutex> lock(lockoutsMutex);
    for (const LockoutEntry &lockout : lockouts) {
        if (!lockout.active || lockout.band != band) continue;
        if (band != BAND_LASER && abs(lockout.frequency - (int)freqMhz) > LOCKOUT_FREQ_TOLERANCE_MHZ) continue;
        if (fabs(lockout.latitude - latitude) > latSpan || fabs(lockout.longitude - longitude) > lonSpan) continue;
        if (distanceMeters(latitude, longitude, lockout.latitude, lockout.longitude) <= radiusMeters) return true;
    }
    return false;
}
