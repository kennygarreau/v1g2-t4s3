#include "lockouts.h"
#include <LittleFS.h>
#include <math.h>
#include <mutex>
#include <atomic>
#include <algorithm>
#include <stddef.h>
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
static const uint16_t LOCKOUT_VERSION = 2;
// Version 1 records are version 2 records without the quiet pass fields at the end.
static const uint16_t LOCKOUT_V1_RECORD_SIZE = offsetof(LockoutEntry, quietPasses);
static_assert(LOCKOUT_V1_RECORD_SIZE == 48, "version 1 lockout records are 48 bytes");

// The records after a header, from a file or a backup; false if the header and length do not
// describe a list this firmware reads (records: length bytes).
static bool decodeLockoutRecords(const LockoutFileHeader &header, const uint8_t *records, size_t length,
                                 std::vector<LockoutEntry> &out) {
    size_t recordSize;
    if (header.version == LOCKOUT_VERSION && header.recordSize == sizeof(LockoutEntry)) {
        recordSize = sizeof(LockoutEntry);
    } else if (header.version == 1 && header.recordSize == LOCKOUT_V1_RECORD_SIZE) {
        recordSize = LOCKOUT_V1_RECORD_SIZE;
    } else {
        return false;
    }
    if (header.count > LOCKOUT_MAX || length != header.count * recordSize) return false;
    out.assign(header.count, LockoutEntry{});
    for (size_t i = 0; i < header.count; i++) memcpy(&out[i], records + i * recordSize, recordSize);
    return true;
}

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

bool isLockoutLearnKeepDays(int days) {
    for (int choice : LOCKOUT_LEARN_KEEP_DAYS) {
        if (days == choice) return true;
    }
    return false;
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
    bool ok = file.size() >= sizeof(header) && file.size() <= lockoutBackupMaxBytes() &&
              file.read(reinterpret_cast<uint8_t *>(&header), sizeof(header)) == sizeof(header) &&
              header.magic == LOCKOUT_MAGIC;
    if (ok) {
        std::vector<uint8_t> records(file.size() - sizeof(header));
        ok = (records.empty() || file.read(records.data(), records.size()) == records.size()) &&
             decodeLockoutRecords(header, records.data(), records.size(), out);
        if (ok && header.version != LOCKOUT_VERSION) {
            Serial.printf("Lockouts: %s is version %u; it is rewritten as version %u at the next save\n",
                          path, header.version, LOCKOUT_VERSION);
        }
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

static bool dropStaleCandidates();
static void serviceForgetting();

static void lockoutSaveTask(void *) {
    // The sweep: every minute until it has run once with GPS time (drives are often short),
    // then every 10 minutes.
    uint32_t lastSweepMs = millis(), lastForgetMs = 0;
    bool swept = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(500));
        if (millis() - lastSweepMs >= (swept ? 10 * 60000 : 60000)) {
            lastSweepMs = millis();
            if (dropStaleCandidates()) swept = true;
        }
        if (millis() - lastForgetMs >= 1000) {
            lastForgetMs = millis();
            serviceForgetting();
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

KeepLockoutResult keepLockout(size_t index, uint32_t timestamp) {
    {
        std::lock_guard<std::mutex> lock(lockoutsMutex);
        if (index >= lockouts.size() || lockouts[index].timestamp != timestamp) return KeepLockoutResult::NotFound;
        LockoutEntry &l = lockouts[index];
        if (l.entryType || !l.active) return KeepLockoutResult::NotAuto;
        l.entryType = true;  // manual
        l.quietPasses = 0;
        l.quietTime = 0;
        Serial.printf("Lockouts: kept %s %d MHz as a manual lockout\n", lockoutBandName(l.band), l.frequency);
    }
    markChanged(true);
    return KeepLockoutResult::Kept;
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

// Last seen times reach flash at most this often per lockout (they are only compared with
// Inactive Time, in months); a quiet pass count going back to 0 is saved straight away.
static const int32_t LAST_SEEN_SAVE_SECONDS = 3600;

bool isLockedOut(double latitude, double longitude, uint8_t band, uint16_t freqMhz,
                 int radiusMeters, int toleranceMhz, uint32_t seenAt) {
    const LockoutArea area(latitude, longitude, radiusMeters);
    bool matched = false, save = false;
    {
        std::lock_guard<std::mutex> lock(lockoutsMutex);
        for (LockoutEntry &lockout : lockouts) {
            if (!lockout.active || lockout.band != band) continue;
            if (band != BAND_LASER && abs(lockout.frequency - (int)freqMhz) > toleranceMhz) continue;
            if (!area.contains(lockout)) continue;
            matched = true;
            if (!seenAt) break;
            // Heard again: refresh every match, so none of them is taken for gone.
            if ((int32_t)(seenAt - lockout.lastSeen) <= 0) continue;
            if ((int32_t)(seenAt - lockout.lastSeen) >= LAST_SEEN_SAVE_SECONDS) save = true;
            lockout.lastSeen = seenAt;
            if (lockout.quietPasses) {
                Serial.printf("Lockouts: %s %d MHz heard again after %u quiet passes\n",
                              lockoutBandName(lockout.band), lockout.frequency, lockout.quietPasses);
                lockout.quietPasses = 0;
                save = true;
            }
        }
    }
    if (save) markChanged(false);
    return matched;
}

// ---- Auto lockouts: learning ----

static const int32_t SAME_PASS_SECONDS = 60;            // seen this recently: still the same pass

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

uint8_t lockoutLearnBands() {
    const lockoutSettings &cfg = autoLockoutSettings;
    return cfg.bands & (LOCKOUT_LEARN_BANDS | (cfg.learnKa ? LOCKOUT_BAND_KA : 0));
}

void learnLockoutHit(uint8_t band, uint16_t freqMhz, uint8_t strength, int direction,
                     const LockoutFix &fix, uint32_t gpsTime) {
    const lockoutSettings &cfg = autoLockoutSettings;
    if (!cfg.enable || !gpsTime) return;
    if (!(lockoutBandBit(band) & lockoutLearnBands())) return;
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

// From the save task, every few minutes: drop candidates not seen for Keep Learning For,
// and (while auto lockouts are enabled) auto lockouts not heard for Inactive Time.
static const uint32_t SECONDS_PER_MONTH = 30 * 86400;
static bool dropStaleCandidates() {
    uint32_t now = 0;
    if (gpsAvailable && xSemaphoreTake(gpsDataMutex, pdMS_TO_TICKS(50))) {
        now = gpsData.rawTime;
        xSemaphoreGive(gpsDataMutex);
    }
    if (!now) return false;  // no GPS time to compare with
    const int keepDays = autoLockoutSettings.learnKeepDays;
    const int32_t candidateKeepSeconds = keepDays * 86400;
    const bool forget = autoLockoutSettings.enable;
    const int32_t inactiveSeconds = autoLockoutSettings.inactiveTime * SECONDS_PER_MONTH;
    size_t dropped = 0, forgotten = 0;
    {
        std::lock_guard<std::mutex> lock(lockoutsMutex);
        for (auto it = lockouts.begin(); it != lockouts.end();) {
            const int32_t unseen = (int32_t)(now - it->lastSeen);
            if (isCandidate(*it) && unseen > candidateKeepSeconds) {
                it = lockouts.erase(it);
                dropped++;
            } else if (forget && it->active && !it->entryType && unseen > inactiveSeconds) {
                Serial.printf("Lockouts: forgot %s %d MHz: not heard for %d days\n",
                              lockoutBandName(it->band), it->frequency, (int)(unseen / 86400));
                it = lockouts.erase(it);
                forgotten++;
            } else {
                ++it;
            }
        }
    }
    if (dropped) Serial.printf("Lockouts: dropped %u candidates not seen for %d days\n", (unsigned)dropped, keepDays);
    if (dropped || forgotten) markChanged(false);
    return true;
}

// ---- Auto lockouts: forgetting sources that are gone ----
//
// A quiet pass: the car drives into an auto lockout's radius and out again (moving, with a GPS
// fix and the V1 connected throughout, and coming within half the radius of it) while the V1
// never reports its alert. Quiet passes are counted at most once per Learning Time, like the
// passes that learned it; Quiet Passes to Forget of them in a row, and the lockout is deleted.
// Hearing it again (isLockedOut with seenAt) starts the count again from 0.
// Manual lockouts are never forgotten.

struct QuietVisit {
    uint32_t timestamp;  // identifies the lockout, with band and frequency
    uint8_t band;
    int frequency;
    uint32_t enteredAt;  // GPS time
    double closest;      // metres
    bool moved;          // above the speed that counts as a pass
    bool valid;          // fix and V1 connection held all the way through
};
static std::vector<QuietVisit> visits;  // only the save task touches it

static bool sameLockout(const QuietVisit &v, const LockoutEntry &l) {
    return l.timestamp == v.timestamp && l.band == v.band && l.frequency == v.frequency;
}

static void serviceForgetting() {
    const lockoutSettings &cfg = autoLockoutSettings;
    if (!cfg.enable) {
        visits.clear();
        return;
    }
    bool haveFix = false;
    double latitude = 0, longitude = 0;
    int speed = 0;
    uint32_t now = 0;
    if (gpsAvailable && xSemaphoreTake(gpsDataMutex, pdMS_TO_TICKS(50))) {
        latitude = gpsData.latitude;
        longitude = gpsData.longitude;
        speed = gpsData.speed;
        now = gpsData.rawTime;
        xSemaphoreGive(gpsDataMutex);
        haveFix = gpsAvailable && now;
    }
    if (!haveFix || !bt_connected || settings.displayTest) {  // store mode: alerts are made up
        // Alerts may be missed now: no visit under way may count. They end once the car is
        // seen outside the radius again.
        for (QuietVisit &v : visits) v.valid = false;
        return;
    }

    const int radius = cfg.radius;
    const int leaveRadius = radius + std::max(50, radius / 4);  // margin for GPS wander at the edge
    const bool moving = speed >= (settings.unitSystem == IMPERIAL ? 5 : 8);
    const int32_t gapSeconds = cfg.learnMinutes * 60;
    const LockoutArea near(latitude, longitude, leaveRadius);
    std::vector<bool> stillNear(visits.size(), false);
    bool changed = false;

    std::lock_guard<std::mutex> lock(lockoutsMutex);
    for (const LockoutEntry &l : lockouts) {
        if (!l.active || l.entryType || !(lockoutBandBit(l.band) & cfg.bands)) continue;
        if (!near.contains(l)) continue;
        const double distance = distanceMeters(latitude, longitude, l.latitude, l.longitude);
        size_t i = 0;
        while (i < visits.size() && !sameLockout(visits[i], l)) i++;
        if (i == visits.size()) {
            if (distance <= radius) {
                visits.push_back({l.timestamp, l.band, l.frequency, now, distance, moving, true});
                stillNear.push_back(true);
            }
            continue;
        }
        stillNear[i] = true;
        visits[i].closest = std::min(visits[i].closest, distance);
        visits[i].moved = visits[i].moved || moving;
    }

    // Visits that are over: the car has left the radius (or the lockout is gone).
    for (size_t i = visits.size(); i-- > 0;) {
        if (stillNear[i]) continue;
        const QuietVisit v = visits[i];
        visits.erase(visits.begin() + i);
        auto it = std::find_if(lockouts.begin(), lockouts.end(),
                               [&v](const LockoutEntry &l) { return sameLockout(v, l); });
        if (it == lockouts.end()) continue;
        LockoutEntry &l = *it;
        if ((int32_t)(l.lastSeen - v.enteredAt) >= 0) continue;  // heard on the way through
        const char *why = nullptr;
        if (!v.valid) why = "GPS fix or V1 connection lost on the way";
        else if (!v.moved) why = "not moving";
        else if (v.closest > radius / 2.0) why = "did not get close enough";
        else if ((int32_t)(now - l.lastSeen) < gapSeconds || (l.quietPasses && (int32_t)(now - l.quietTime) < gapSeconds))
            why = "too soon after the last pass";
        if (why) {
            Serial.printf("Lockouts: passed %s %d MHz without hearing it; not counted: %s\n",
                          lockoutBandName(l.band), l.frequency, why);
            continue;
        }
        if (l.quietPasses < 255) l.quietPasses++;
        l.quietTime = now;
        changed = true;
        if (l.quietPasses >= cfg.forgetPasses) {
            Serial.printf("Lockouts: forgot %s %d MHz after %d quiet passes\n",
                          lockoutBandName(l.band), l.frequency, l.quietPasses);
            lockouts.erase(it);
        } else {
            Serial.printf("Lockouts: passed %s %d MHz without hearing it (quiet pass %d of %d)\n",
                          lockoutBandName(l.band), l.frequency, l.quietPasses, cfg.forgetPasses);
        }
    }
    if (changed) markChanged(false);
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
    const bool knownVersion = (header.version == LOCKOUT_VERSION && header.recordSize == sizeof(LockoutEntry)) ||
                              (header.version == 1 && header.recordSize == LOCKOUT_V1_RECORD_SIZE);
    if (!knownVersion) {
        error = "This backup is from a different firmware version and cannot be read";
        return false;
    }
    if (header.count > LOCKOUT_MAX) {
        error = "The backup has more than " + String(LOCKOUT_MAX) + " lockouts";
        return false;
    }
    std::vector<LockoutEntry> restored;
    if (!decodeLockoutRecords(header, data + sizeof(header), length - sizeof(header), restored)) {
        error = "The backup is damaged (its size does not match its contents)";
        return false;
    }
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
