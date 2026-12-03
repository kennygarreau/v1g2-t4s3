#ifndef GPS_H
#define GPS_H

#include <ezTime.h>
#include <TinyGPSPlus.h>

void formatLocalTime(TinyGPSPlus &gps, char *buffer, size_t bufSize);
void formatLocalDate(TinyGPSPlus &gps, char *buffer, size_t bufSize);
uint32_t convertToUnixTimestamp(TinyGPSPlus &gps);
void gpsTask(void *parameter);

// Timezone: applyTimezone() sets `tz` from settings.timezone (call before gpsTask starts).
// requestTimezoneApply() is for other tasks (the web server): gpsTask applies it on its
// next pass, so `tz` is only ever touched by one task while it is running.
void applyTimezone();
void requestTimezoneApply();

// ---- Sky view (per-satellite data for the GPS page) ----
enum GnssSystem : uint8_t {
  GNSS_UNKNOWN = 0, GNSS_GPS, GNSS_GLONASS, GNSS_GALILEO, GNSS_BEIDOU, GNSS_QZSS, GNSS_SBAS, GNSS_NAVIC
};

struct SkySat {
  uint8_t system;     // GnssSystem
  uint8_t prn;        // satellite ID as reported in NMEA
  int8_t elevation;   // degrees above the horizon, -1 if not reported yet
  int16_t azimuth;    // degrees from true north, -1 if not reported yet
  uint8_t snr;        // dB-Hz, 0 = in view but not tracked
  bool used;          // used in the current fix
};

static constexpr size_t MAX_SKY_SATS = 64;

const char *gnssSystemName(uint8_t system);
// Copies the satellites in view into out. Returns the count, or -1 if the GPS data
// lock could not be taken within `wait`.
int copySkySatellites(SkySat *out, size_t maxCount, TickType_t wait);

// ---- Obstruction map (RAM only, cleared at reboot) ----
static constexpr int OBST_STEP_DEG = 10;
static constexpr int OBST_AZ_BINS = 360 / OBST_STEP_DEG;  // direction relative to the car, 0 = ahead
static constexpr int OBST_EL_BINS = 90 / OBST_STEP_DEG;   // elevation, 0 = horizon band
static constexpr float OBST_MIN_SPEED_MPH = 10;

struct ObstructionCell {
  float snr;          // average SNR, dB-Hz
  uint16_t samples;
};

// Copies the [OBST_AZ_BINS][OBST_EL_BINS] grid into out. Returns the cell count, or -1 if busy.
int copyObstructionMap(ObstructionCell *out, uint32_t *samples, bool *recording, TickType_t wait);
bool resetObstructionMap(TickType_t wait);

extern Timezone tz;
extern HardwareSerial gpsSerial;
extern TinyGPSPlus gps;

#endif
