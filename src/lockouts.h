#ifndef LOCKOUTS_H
#define LOCKOUTS_H

#include <Arduino.h>
#include <vector>
#include "v1_config.h"

// Bands a lockout may be saved for (lockoutSettings.bands)
enum LockoutBandBit : uint8_t {
    LOCKOUT_BAND_X     = 1 << 0,
    LOCKOUT_BAND_K     = 1 << 1,
    LOCKOUT_BAND_KA    = 1 << 2,
    LOCKOUT_BAND_LASER = 1 << 3,
};
constexpr uint8_t LOCKOUT_BANDS_DEFAULT = LOCKOUT_BAND_X | LOCKOUT_BAND_K;
constexpr uint8_t LOCKOUT_BANDS_ALL = LOCKOUT_BAND_X | LOCKOUT_BAND_K | LOCKOUT_BAND_KA | LOCKOUT_BAND_LASER;

// A lockout matches an alert on the same band within lockoutSettings.freqTolerance MHz
// (laser has no frequency). The choices offered on the Lockouts page:
constexpr int LOCKOUT_FREQ_TOLERANCES[] = {5, 10, 15, 20};
constexpr int LOCKOUT_FREQ_TOLERANCE_DEFAULT = 10;
bool isLockoutFreqTolerance(int mhz);  // one of LOCKOUT_FREQ_TOLERANCES

// Auto lockouts. Bands that are learned: X and K, plus Ka if lockoutSettings.learnKa is on (off by
// default: Ka is far more likely to be police). Never laser. Each also has to be in
// lockoutSettings.bands.
constexpr uint8_t LOCKOUT_LEARN_BANDS = LOCKOUT_BAND_X | LOCKOUT_BAND_K;
uint8_t lockoutLearnBands();  // LOCKOUT_LEARN_BANDS, plus Ka if learnKa, within lockoutSettings.bands
// Learning Time: the gap after which seeing a source again counts as another pass. 5 minutes is
// for trying it out.
constexpr int LOCKOUT_LEARN_MINUTES[] = {5, 60, 120, 240, 480, 720, 1440};
constexpr int LOCKOUT_LEARN_MINUTES_DEFAULT = 120;
bool isLockoutLearnMinutes(int minutes);  // one of LOCKOUT_LEARN_MINUTES
// Keep Learning For: a source still being learned that is not heard again for this many days is
// dropped (and starts over if it comes back).
constexpr int LOCKOUT_LEARN_KEEP_DAYS[] = {7, 30, 60, 90};
constexpr int LOCKOUT_LEARN_KEEP_DAYS_DEFAULT = 30;
bool isLockoutLearnKeepDays(int days);  // one of LOCKOUT_LEARN_KEEP_DAYS

// The bit for a Band (v1_packet.h); 0 for bands that are never locked out (Ku, none).
uint8_t lockoutBandBit(uint8_t band);
const char *lockoutBandName(uint8_t band);

// Load the saved lockouts from flash; call once at boot, after LittleFS is mounted.
void loadLockouts();

// A copy of the list, for the web pages.
std::vector<LockoutEntry> copyLockouts();
size_t lockoutCount();

// Most lockouts kept, and the most a restore accepts. Far more than anyone collects; it keeps
// the Lockouts page and each save of the whole list small.
static const size_t LOCKOUT_MAX = 2000;

enum class AddLockoutResult { Added, ListFull };
// Add a lockout; it is saved in the background a moment later. ListFull: LOCKOUT_MAX reached,
// nothing added.
AddLockoutResult addLockout(const LockoutEntry &entry);

// Auto lockouts: learning. Each alert that is not locked out, with a GPS fix (BLE task). An alert
// first seen somewhere becomes a candidate: a record with active false and entryType auto, which
// does not mute; counter holds its passes. Seen again in the same place (radius, frequency
// window) after at least Learning Time without it, it counts another pass; after Required Alerts
// passes it becomes an active auto lockout. Only lockoutLearnBands(), only above 5 mph (8 km/h), and only
// while auto lockouts are enabled. Candidates not seen for Keep Learning For (days) are dropped.
struct LockoutFix;  // below
void learnLockoutHit(uint8_t band, uint16_t freqMhz, uint8_t strength, int direction,
                     const LockoutFix &fix, uint32_t gpsTime);

// Save now if there are unsaved changes; call before a planned restart.
void flushLockouts();

// Delete the lockout at index, if it is still the one created at timestamp (the list may
// have changed since the page was loaded). Saved in the background. False if no such lockout.
bool deleteLockout(size_t index, uint32_t timestamp);

// Keep an auto lockout: it becomes a manual one, never forgotten. Same identification as
// deleteLockout. NotFound: no such lockout; NotAuto: it is manual already, or still learning.
enum class KeepLockoutResult { Kept, NotFound, NotAuto };
KeepLockoutResult keepLockout(size_t index, uint32_t timestamp);

// Is there an active lockout for this band, within toleranceMhz of this frequency and within
// radiusMeters of the position? seenAt (GPS time), for an alert the V1 reports: each matching
// lockout was heard then (its lastSeen, and its quiet passes start again from 0).
bool isLockedOut(double latitude, double longitude, uint8_t band, uint16_t freqMhz,
                 int radiusMeters, int toleranceMhz, uint32_t seenAt = 0);

// Backup and restore (Update page). A backup is the /lockouts.bin image: header and records.
std::vector<uint8_t> lockoutBackup();
// Largest backup a restore accepts.
size_t lockoutBackupMaxBytes();
// Replace every lockout with the ones in a backup image (saved in the background). On failure nothing changes
// and error says why. count: how many lockouts were restored.
bool restoreLockouts(const uint8_t *data, size_t length, String &error, size_t &count);

// Placing a new manual lockout. A long-press saves the lockout where the car is; the alert is
// then followed until it ends, and the lockout is moved to the middle of the stretch where the
// alert was strongest, which is closer to the source.
struct LockoutFix {
    double latitude;
    double longitude;
    int speed;
    int course;
};
// Start following a lockout just added with addLockout.
void trackNewLockout(const LockoutEntry &entry);
// Each alert table, with the current alerts (CurrentAlert, v1_packet.h); fix is null without GPS.
void updateLockoutTracking(uint8_t band, uint16_t freqMhz, uint8_t strength, const LockoutFix *fix);
// From the main loop: finish tracking that is done (alert gone for a while, alerts ended, or too
// long) and save any lockout that moved. alertsEnded: no alerts on the V1 any more.
void serviceLockoutTracking(bool alertsEnded);

#endif
