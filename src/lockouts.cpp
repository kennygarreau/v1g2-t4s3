#include "lockouts.h"
#include <LittleFS.h>
#include <math.h>
#include <mutex>
#include <atomic>
#include "v1_packet.h"

// The list lives in memory; a save rewrites /lockouts.bin in full. A save writes a temporary
// file first and then swaps it in, so a power cut mid-save keeps the old list (or, if it hits
// between the two steps, the new one is picked up from the temporary file).
//
// Saves happen in a background task (lockoutSaveTask), never in the caller: the display loop
// and the web server must not wait on flash (a full list of 2000 takes ~1.7 s to write, and
// the web server task is on a 5 s watchdog). A change marks the list as changed:
//   urgent (manual add, delete, move, restore): written 2 s later, so a burst becomes one write;
//   not urgent (auto learning): written once alerts have been quiet for 30 s, or after 5 min.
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

static const uint32_t SAVE_URGENT_DELAY_MS = 2000;
static const uint32_t SAVE_QUIET_MS = 30000;        // no alerts this long: a good time to save
static const uint32_t SAVE_MAX_DELAY_MS = 5 * 60000;
static std::atomic<uint32_t> changedSinceMs{0};     // first unsaved change; 0: nothing to save
static std::atomic<bool> changeUrgent{false};
static std::atomic<uint32_t> lastAlertMs{0};        // last time serviceLockoutTracking saw alerts

uint8_t lockoutBandBit(uint8_t band) {
    switch (band) {
        case BAND_X:     return LOCKOUT_BAND_X;
        case BAND_K:     return LOCKOUT_BAND_K;
        case BAND_KA:    return LOCKOUT_BAND_KA;
        case BAND_LASER: return LOCKOUT_BAND_LASER;
        default:         return 0;
    }
}

bool isLockoutLearnMinutes(int minutes) {
    for (int choice : LOCKOUT_LEARN_MINUTES) {
        if (minutes == choice) return true;
    }
    return false;
}

bool isLockoutFreqTolerance(int mhz) {
    for (int choice : LOCKOUT_FREQ_TOLERANCES) {
        if (mhz == choice) return true;
    }
    return false;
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

static void markChanged(bool urgent) {
    uint32_t now = millis();
    if (now == 0) now = 1;  // 0 means "nothing to save"
    uint32_t none = 0;
    changedSinceMs.compare_exchange_strong(none, now);
    if (urgent) changeUrgent = true;
}

// Clear the changed mark, then save: a change made during the save marks the list again.
static void saveNow() {
    changedSinceMs = 0;
    changeUrgent = false;
    if (!saveLockouts()) markChanged(false);  // try again later
}

static void dropStaleCandidates();

static void lockoutSaveTask(void *) {
    uint32_t lastSweepMs = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(500));
        if (millis() - lastSweepMs >= 10 * 60000) {
            lastSweepMs = millis();
            dropStaleCandidates();
        }
        const uint32_t since = changedSinceMs;
        if (!since) continue;
        const uint32_t now = millis();
        const uint32_t waited = now - since;
        const bool due = waited >= SAVE_MAX_DELAY_MS ||
                         (waited >= SAVE_URGENT_DELAY_MS && (changeUrgent || now - lastAlertMs >= SAVE_QUIET_MS));
        if (due) saveNow();
    }
}

void flushLockouts() {
    if (changedSinceMs) saveNow();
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

    static bool saverStarted = false;
    if (!saverStarted) {
        saverStarted = true;
        // Core 1 at priority 1, beside the display loop (which yields each pass).
        xTaskCreatePinnedToCore(lockoutSaveTask, "lockoutSave", 4096, NULL, 1, NULL, 1);
    }
}

std::vector<LockoutEntry> copyLockouts() {
    std::lock_guard<std::mutex> lock(lockoutsMutex);
    return lockouts;
}

size_t lockoutCount() {
    std::lock_guard<std::mutex> lock(lockoutsMutex);
    return lockouts.size();
}

AddLockoutResult addLockout(const LockoutEntry &entry) {
    {
        std::lock_guard<std::mutex> lock(lockoutsMutex);
        if (lockouts.size() >= LOCKOUT_MAX) return AddLockoutResult::ListFull;
        lockouts.push_back(entry);
    }
    markChanged(true);
    return AddLockoutResult::Added;
}

bool deleteLockout(size_t index, uint32_t timestamp) {
    {
        std::lock_guard<std::mutex> lock(lockoutsMutex);
        if (index >= lockouts.size() || lockouts[index].timestamp != timestamp) return false;
        lockouts.erase(lockouts.begin() + index);
    }
    markChanged(true);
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

// Is a lockout within radiusMeters of a position? A quick box test first (degrees of latitude and
// longitude the radius spans there), then the exact distance.
struct LockoutArea {
    double latitude, longitude, latSpan, lonSpan;
    int radiusMeters;
    LockoutArea(double lat, double lon, int radius) : latitude(lat), longitude(lon), radiusMeters(radius) {
        latSpan = radius / 111320.0;
        const double cosLat = cos(lat * M_PI / 180.0);
        lonSpan = cosLat > 0.01 ? latSpan / cosLat : 360.0;
    }
    bool contains(const LockoutEntry &l) const {
        if (fabs(l.latitude - latitude) > latSpan || fabs(l.longitude - longitude) > lonSpan) return false;
        return distanceMeters(latitude, longitude, l.latitude, l.longitude) <= radiusMeters;
    }
};

bool isLockedOut(double latitude, double longitude, uint8_t band, uint16_t freqMhz,
                 int radiusMeters, int toleranceMhz) {
    const LockoutArea area(latitude, longitude, radiusMeters);
    std::lock_guard<std::mutex> lock(lockoutsMutex);
    for (const LockoutEntry &lockout : lockouts) {
        if (!lockout.active || lockout.band != band) continue;
        if (band != BAND_LASER && abs(lockout.frequency - (int)freqMhz) > toleranceMhz) continue;
        if (area.contains(lockout)) return true;
    }
    return false;
}

// ---- Auto lockouts: learning ----

static const int32_t SAME_PASS_SECONDS = 60;            // seen this recently: still the same pass
static const uint32_t CANDIDATE_KEEP_SECONDS = 7 * 86400;  // candidates not seen this long are dropped

static bool isCandidate(const LockoutEntry &l) { return !l.active && !l.entryType; }

// lockoutsMutex held. Make room for a new candidate by dropping the one seen longest ago.
static bool dropOldestCandidate() {
    auto oldest = lockouts.end();
    for (auto it = lockouts.begin(); it != lockouts.end(); ++it) {
        if (isCandidate(*it) && (oldest == lockouts.end() || it->lastSeen < oldest->lastSeen)) oldest = it;
    }
    if (oldest == lockouts.end()) return false;
    lockouts.erase(oldest);
    return true;
}

void learnLockoutHit(uint8_t band, uint16_t freqMhz, uint8_t strength, int direction,
                     const LockoutFix &fix, uint32_t gpsTime) {
    const lockoutSettings &cfg = autoLockoutSettings;
    if (!cfg.enable || !gpsTime) return;
    if (!(lockoutBandBit(band) & cfg.bands & LOCKOUT_LEARN_BANDS)) return;
    if (fix.speed < (settings.unitSystem == IMPERIAL ? 5 : 8)) return;  // stopped: not a pass

    const int32_t gapSeconds = cfg.learnMinutes * 60;
    const LockoutArea area(fix.latitude, fix.longitude, cfg.radius);
    LockoutEntry created = {};
    bool isNew = false, counted = false, learned = false;
    int passes = 0;
    {
        std::lock_guard<std::mutex> lock(lockoutsMutex);
        LockoutEntry *match = nullptr;
        for (LockoutEntry &l : lockouts) {
            if (!isCandidate(l) || l.band != band || abs(l.frequency - (int)freqMhz) > cfg.freqTolerance) continue;
            // Still the same pass if it was seen a moment ago, wherever: a strong source is heard
            // well beyond the radius, and must not start a second candidate on the way past.
            const int32_t since = (int32_t)(gpsTime - l.lastSeen);
            if (since < SAME_PASS_SECONDS || area.contains(l)) {
                match = &l;
                break;
            }
        }
        if (match) {
            const int32_t since = (int32_t)(gpsTime - match->lastSeen);
            if (since >= gapSeconds) {
                counted = true;
                if (match->counter < 255) match->counter++;
                if (match->counter >= cfg.requiredAlerts) {
                    match->active = true;  // an auto lockout now
                    learned = true;
                }
            }
            if (since > 0) match->lastSeen = gpsTime;
            passes = match->counter;
            created = *match;
        } else if (lockouts.size() < LOCKOUT_MAX || dropOldestCandidate()) {
            created.latitude = fix.latitude;
            created.longitude = fix.longitude;
            created.timestamp = gpsTime;
            created.lastSeen = gpsTime;
            created.speed = fix.speed;
            created.course = fix.course;
            created.strength = strength;
            created.direction = direction;
            created.frequency = freqMhz;
            created.counter = 1;
            created.active = false;
            created.entryType = false;  // auto
            created.band = band;
            lockouts.push_back(created);
            isNew = true;
            passes = 1;
        } else {
            return;  // full of manual and auto lockouts
        }
    }

    if (isNew) {
        trackNewLockout(created);  // moved to where it is strongest once the alert ends
        Serial.printf("Lockouts: learning %s %u MHz (pass 1 of %d)\n",
                      lockoutBandName(band), freqMhz, cfg.requiredAlerts);
    } else if (learned) {
        Serial.printf("Lockouts: learned %s %d MHz after %d passes: now an auto lockout\n",
                      lockoutBandName(band), created.frequency, passes);
    } else if (counted) {
        Serial.printf("Lockouts: learning %s %d MHz (pass %d of %d)\n",
                      lockoutBandName(band), created.frequency, passes, cfg.requiredAlerts);
    }
    // Only new passes need saving soon; lastSeen alone can wait for the next save.
    markChanged(isNew || counted);
}

// From the save task, every few minutes: drop candidates not seen for CANDIDATE_KEEP_SECONDS.
static void dropStaleCandidates() {
    uint32_t now = 0;
    if (gpsAvailable && xSemaphoreTake(gpsDataMutex, pdMS_TO_TICKS(50))) {
        now = gpsData.rawTime;
        xSemaphoreGive(gpsDataMutex);
    }
    if (!now) return;  // no GPS time to compare with
    size_t dropped = 0;
    {
        std::lock_guard<std::mutex> lock(lockoutsMutex);
        for (auto it = lockouts.begin(); it != lockouts.end();) {
            if (isCandidate(*it) && (int32_t)(now - it->lastSeen) > (int32_t)CANDIDATE_KEEP_SECONDS) {
                it = lockouts.erase(it);
                dropped++;
            } else {
                ++it;
            }
        }
    }
    if (dropped) {
        Serial.printf("Lockouts: dropped %u candidates not seen for 7 days\n", (unsigned)dropped);
        markChanged(false);
    }
}

// ---- Placing a new manual lockout at the strongest point ----

struct LockoutTrack {
    uint32_t timestamp;    // identifies the lockout, with band and frequency
    uint8_t band;
    int frequency;
    uint8_t bestStrength;
    LockoutFix firstBest;  // where the strongest reading started...
    LockoutFix lastBest;   // ...and where it was last seen
    uint32_t startedMs;
    uint32_t lastSeenMs;
};

static std::vector<LockoutTrack> tracks;
static std::mutex tracksMutex;  // tracks: added by the LVGL task, updated by the BLE task, finished by the loop

static const uint32_t TRACK_LOST_MS = 10000;      // alert not seen this long: it has ended
static const uint32_t TRACK_MAX_MS = 5 * 60000;   // never follow one alert longer than this

void trackNewLockout(const LockoutEntry &entry) {
    LockoutTrack track = {};
    track.timestamp = entry.timestamp;
    track.band = entry.band;
    track.frequency = entry.frequency;
    track.bestStrength = entry.strength;
    track.firstBest = {entry.latitude, entry.longitude, entry.speed, entry.course};
    track.lastBest = track.firstBest;
    track.startedMs = track.lastSeenMs = millis();
    std::lock_guard<std::mutex> lock(tracksMutex);
    tracks.push_back(track);
}

void updateLockoutTracking(uint8_t band, uint16_t freqMhz, uint8_t strength, const LockoutFix *fix) {
    const int toleranceMhz = autoLockoutSettings.freqTolerance;
    std::lock_guard<std::mutex> lock(tracksMutex);
    for (LockoutTrack &track : tracks) {
        if (track.band != band) continue;
        if (band != BAND_LASER && abs(track.frequency - (int)freqMhz) > toleranceMhz) continue;
        track.lastSeenMs = millis();
        if (!fix) continue;
        if (strength > track.bestStrength) {
            track.bestStrength = strength;
            track.firstBest = *fix;
            track.lastBest = *fix;
        } else if (strength == track.bestStrength) {
            track.lastBest = *fix;
        }
    }
}

void serviceLockoutTracking(bool alertsEnded) {
    if (!alertsEnded) lastAlertMs = millis();
    std::vector<LockoutTrack> finished;
    {
        std::lock_guard<std::mutex> lock(tracksMutex);
        if (tracks.empty()) return;
        const uint32_t now = millis();
        for (auto it = tracks.begin(); it != tracks.end();) {
            if (alertsEnded || now - it->lastSeenMs >= TRACK_LOST_MS || now - it->startedMs >= TRACK_MAX_MS) {
                finished.push_back(*it);
                it = tracks.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (finished.empty()) return;

    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(lockoutsMutex);
        for (const LockoutTrack &track : finished) {
            // The middle of the strongest stretch: a strong source reads full strength over a
            // distance, and the source sits about halfway along it.
            const double latitude = (track.firstBest.latitude + track.lastBest.latitude) / 2;
            const double longitude = (track.firstBest.longitude + track.lastBest.longitude) / 2;
            const LockoutFix &endOfBest = track.lastBest;  // speed and course: from the end of that stretch
            for (LockoutEntry &lockout : lockouts) {
                if (lockout.timestamp != track.timestamp || lockout.band != track.band ||
                    lockout.frequency != track.frequency) continue;
                if (lockout.latitude == latitude && lockout.longitude == longitude &&
                    lockout.strength == track.bestStrength) break;
                Serial.printf("Lockouts: %s %d MHz moved %.0f m to the strongest point (%u bars)\n",
                    lockoutBandName(lockout.band), lockout.frequency,
                    distanceMeters(lockout.latitude, lockout.longitude, latitude, longitude), track.bestStrength);
                lockout.latitude = latitude;
                lockout.longitude = longitude;
                lockout.strength = track.bestStrength;
                lockout.speed = endOfBest.speed;
                lockout.course = endOfBest.course;
                changed = true;
                break;
            }
        }
    }
    if (changed) markChanged(true);
}

// ---- Backup and restore ----

size_t lockoutBackupMaxBytes() {
    return sizeof(LockoutFileHeader) + LOCKOUT_MAX * sizeof(LockoutEntry);
}

std::vector<uint8_t> lockoutBackup() {
    std::vector<LockoutEntry> snapshot = copyLockouts();
    LockoutFileHeader header = {LOCKOUT_MAGIC, LOCKOUT_VERSION, sizeof(LockoutEntry), (uint32_t)snapshot.size()};
    std::vector<uint8_t> image(sizeof(header) + snapshot.size() * sizeof(LockoutEntry));
    memcpy(image.data(), &header, sizeof(header));
    if (!snapshot.empty()) {
        memcpy(image.data() + sizeof(header), snapshot.data(), snapshot.size() * sizeof(LockoutEntry));
    }
    return image;
}

bool restoreLockouts(const uint8_t *data, size_t length, String &error, size_t &count) {
    count = 0;
    LockoutFileHeader header;
    if (length < sizeof(header)) {
        error = "Not a lockout backup (too short)";
        return false;
    }
    memcpy(&header, data, sizeof(header));
    if (header.magic != LOCKOUT_MAGIC) {
        error = "Not a lockout backup";
        return false;
    }
    if (header.version != LOCKOUT_VERSION || header.recordSize != sizeof(LockoutEntry)) {
        error = "This backup is from a different firmware version and cannot be read";
        return false;
    }
    if (header.count > LOCKOUT_MAX) {
        error = "The backup has more than " + String(LOCKOUT_MAX) + " lockouts";
        return false;
    }
    if (length != sizeof(header) + header.count * sizeof(LockoutEntry)) {
        error = "The backup is damaged (its size does not match its contents)";
        return false;
    }

    std::vector<LockoutEntry> restored(header.count);
    if (header.count) memcpy(restored.data(), data + sizeof(header), header.count * sizeof(LockoutEntry));
    for (size_t i = 0; i < restored.size(); i++) {
        const LockoutEntry &e = restored[i];
        if (!lockoutBandBit(e.band) || !(fabs(e.latitude) <= 90) || !(fabs(e.longitude) <= 180)) {
            error = "The backup is damaged (lockout " + String(i + 1) + " is not valid)";
            return false;
        }
    }

    {
        std::lock_guard<std::mutex> lock(lockoutsMutex);
        lockouts.swap(restored);
    }
    {
        std::lock_guard<std::mutex> lock(tracksMutex);
        tracks.clear();  // they point at lockouts that are gone
    }
    count = header.count;
    markChanged(true);
    Serial.printf("Lockouts: restored %u from a backup\n", (unsigned)count);
    return true;
}
