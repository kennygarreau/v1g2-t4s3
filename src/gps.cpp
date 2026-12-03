#include <Arduino.h>
#include <atomic>
#include "gps.h"
#include "v1_config.h"
#include <TinyGPS++.h>

HardwareSerial gpsSerial(1);
TinyGPSPlus gps;
GPSData gpsData;
Timezone tz;
uint8_t currentSpeed = 0;
unsigned long lastValidGPSUpdate = 0;
bool firstFixRecorded;

SemaphoreHandle_t gpsDataMutex;

// ---- Timezone ----
// The settings page stores an Olson name. ezTime's setLocation() would look it up
// online, which fails on the device's own hotspot, so map each choice to its POSIX
// rule instead (US daylight saving: second Sunday in March to first Sunday in November).
static const char *posixForTimezone(const String &name) {
  struct Entry { const char *name; const char *posix; };
  static const Entry entries[] = {
    {"UTC",                 "UTC"},
    {"America/New_York",    "EST5EDT,M3.2.0,M11.1.0"},
    {"America/Chicago",     "CST6CDT,M3.2.0,M11.1.0"},
    {"America/Denver",      "MST7MDT,M3.2.0,M11.1.0"},
    {"America/Los_Angeles", "PST8PDT,M3.2.0,M11.1.0"},
    {"America/Anchorage",   "AKST9AKDT,M3.2.0,M11.1.0"},
    {"Pacific/Honolulu",    "HST10"},
  };
  for (const auto &e : entries) {
    if (name == e.name) return e.posix;
  }
  return "UTC";
}

static std::atomic<const char *> pendingPosix{nullptr};

void applyTimezone() {
  const char *posix = posixForTimezone(settings.timezone);
  tz.setPosix(posix);
  Serial.printf("Timezone: %s (%s)\n", settings.timezone.c_str(), posix);
}

void requestTimezoneApply() {
  pendingPosix.store(posixForTimezone(settings.timezone));
}

// ---- Time formatting ----
static time_t gpsUtcTime(TinyGPSPlus &gps) {
  tmElements_t tm;
  tm.Hour   = gps.time.hour();
  tm.Minute = gps.time.minute();
  tm.Second = gps.time.second();
  tm.Day    = gps.date.day();
  tm.Month  = gps.date.month();
  tm.Year   = gps.date.year() - 1970;
  return makeTime(tm);
}

void formatLocalTime(TinyGPSPlus &gps, char *buffer, size_t bufSize)
{
  if (!gps.time.isValid())
  {
    snprintf(buffer, bufSize, "00:00:00");
    return;
  }
  // UTC_TIME: the input is UTC and the result is local time.
  time_t localTime = tz.tzTime(gpsUtcTime(gps), UTC_TIME);
  snprintf(buffer, bufSize, "%02d:%02d:%02d", hour(localTime), minute(localTime), second(localTime));
}

void formatLocalDate(TinyGPSPlus &gps, char *buffer, size_t bufSize)
{
  if (!gps.date.isValid())
  {
    snprintf(buffer, bufSize, "00/00/0000");
    return;
  }
  time_t localTime = tz.tzTime(gpsUtcTime(gps), UTC_TIME);
  snprintf(buffer, bufSize, "%02d/%02d/%04d", month(localTime), day(localTime), year(localTime));
}

uint32_t convertToUnixTimestamp(TinyGPSPlus &gps)
{
  TinyGPSDate gpsDate = gps.date;
  TinyGPSTime gpsTime = gps.time;

  tm timeInfo = {};

  timeInfo.tm_year = gpsDate.year() - 1900;
  timeInfo.tm_mon = gpsDate.month() - 1;
  timeInfo.tm_mday = gpsDate.day();
  timeInfo.tm_hour = gpsTime.hour();
  timeInfo.tm_min = gpsTime.minute();
  timeInfo.tm_sec = gpsTime.second();

  uint32_t unixTimestamp = mktime(&timeInfo);

  return unixTimestamp;
}

// ---- Receiver diagnostics ----
static constexpr uint32_t NO_DATA_AFTER_MS = 3000;   // no characters for this long = "no data"
static constexpr uint32_t DIAG_INTERVAL_MS = 250;

static const char *qualityForHdop(float hdop) {
  if (hdop < 2) return "excellent";
  if (hdop <= 5) return "good";
  if (hdop <= 10) return "moderate";
  return "poor";
}

// ---- Sky view: per-satellite data from GSV and GSA sentences ----
// TinyGPSPlus only reports the number of satellites used, so gpsTask also feeds
// every character through this small parser.
//   GSV (one per constellation, up to 4 satellites each): ID, elevation, azimuth, SNR
//   GSA: fix type and the IDs of the satellites used in the fix
static constexpr uint32_t SAT_STALE_MS = 5000;  // drop a satellite not reported for this long
static constexpr uint32_t SAT_USED_MS = 2500;   // "used" if listed in a GSA this recently

struct TrackedSat {
  SkySat sat;
  uint32_t seenAt;
  uint32_t usedAt;
};

// Only gpsTask touches these; the web server reads skyShared under gpsDataMutex.
static TrackedSat tracked[MAX_SKY_SATS];
static SkySat skyShared[MAX_SKY_SATS];
static uint8_t skySharedCount = 0;
static uint8_t gsaFixType = 0;

const char *gnssSystemName(uint8_t system) {
  switch (system) {
    case GNSS_GPS:     return "GPS";
    case GNSS_GLONASS: return "GLONASS";
    case GNSS_GALILEO: return "Galileo";
    case GNSS_BEIDOU:  return "BeiDou";
    case GNSS_QZSS:    return "QZSS";
    case GNSS_SBAS:    return "SBAS";
    case GNSS_NAVIC:   return "NavIC";
    default:           return "Other";
  }
}

// Constellation from the NMEA talker ID ("GP", "GL", ...). "GN" (combined) is unknown here.
static uint8_t systemForTalker(const char *talker) {
  if (!strncmp(talker, "GP", 2)) return GNSS_GPS;
  if (!strncmp(talker, "GL", 2)) return GNSS_GLONASS;
  if (!strncmp(talker, "GA", 2)) return GNSS_GALILEO;
  if (!strncmp(talker, "GB", 2) || !strncmp(talker, "BD", 2)) return GNSS_BEIDOU;
  if (!strncmp(talker, "GQ", 2) || !strncmp(talker, "QZ", 2)) return GNSS_QZSS;
  if (!strncmp(talker, "GI", 2)) return GNSS_NAVIC;
  return GNSS_UNKNOWN;
}

// NMEA satellite ID ranges, for combined ("GN") sentences and SBAS inside GP sentences.
static uint8_t systemForPrn(uint8_t system, int prn) {
  if (system == GNSS_GPS && prn >= 33 && prn <= 64) return GNSS_SBAS;
  if (system != GNSS_UNKNOWN) return system;
  if (prn >= 1 && prn <= 32) return GNSS_GPS;
  if (prn >= 33 && prn <= 64) return GNSS_SBAS;
  if (prn >= 65 && prn <= 96) return GNSS_GLONASS;
  return GNSS_UNKNOWN;
}

// NMEA 4.10 GSA system ID field
static uint8_t systemForGsaId(int id) {
  switch (id) {
    case 1: return GNSS_GPS;
    case 2: return GNSS_GLONASS;
    case 3: return GNSS_GALILEO;
    case 4: return GNSS_BEIDOU;
    case 5: return GNSS_QZSS;
    case 6: return GNSS_NAVIC;
    default: return GNSS_UNKNOWN;
  }
}

static void updateSatellite(uint8_t system, int prn, int el, int az, int snr, uint32_t now) {
  TrackedSat *slot = nullptr, *oldest = nullptr;
  for (auto &t : tracked) {
    if (t.seenAt && t.sat.system == system && t.sat.prn == prn) { slot = &t; break; }
    if (!oldest || t.seenAt < oldest->seenAt) oldest = &t;
  }
  bool fresh = slot == nullptr;
  if (fresh) {
    slot = oldest;  // an empty slot (seenAt 0) or the one heard from longest ago
    slot->usedAt = 0;
  }
  // Receivers that track two signals (e.g. L1 and L5) report a satellite twice per
  // second; keep the stronger one within the same burst.
  bool sameBurst = !fresh && now - slot->seenAt < 500;
  slot->sat.system = system;
  slot->sat.prn = (uint8_t)prn;
  slot->sat.elevation = (int8_t)el;
  slot->sat.azimuth = (int16_t)az;
  slot->sat.snr = sameBurst ? max<int>(slot->sat.snr, snr) : snr;
  slot->seenAt = now ? now : 1;
}

static void parseGsv(char **f, int n, uint8_t talkerSystem, uint32_t now) {
  // $xxGSV,msgs,msgNum,inView,{id,el,az,snr}x1..4[,signalId]
  for (int i = 4; i + 3 < n; i += 4) {
    if (!*f[i]) continue;
    int prn = atoi(f[i]);
    if (prn <= 0 || prn > 255) continue;
    int el = *f[i + 1] ? constrain(atoi(f[i + 1]), 0, 90) : -1;
    int az = *f[i + 2] ? constrain(atoi(f[i + 2]), 0, 359) : -1;
    int snr = *f[i + 3] ? constrain(atoi(f[i + 3]), 0, 99) : 0;
    updateSatellite(systemForPrn(talkerSystem, prn), prn, el, az, snr, now);
  }
}

static void parseGsa(char **f, int n, uint8_t talkerSystem, uint32_t now) {
  // $xxGSA,mode,fixType,id x12,PDOP,HDOP,VDOP[,systemId]
  if (n < 15) return;
  if (*f[2]) gsaFixType = (uint8_t)atoi(f[2]);
  uint8_t system = talkerSystem;
  if (n >= 19 && *f[18]) system = systemForGsaId(atoi(f[18]));
  for (int i = 3; i <= 14; i++) {
    if (!*f[i]) continue;
    int prn = atoi(f[i]);
    uint8_t sys = systemForPrn(system, prn);
    for (auto &t : tracked) {
      if (!t.seenAt || t.sat.prn != prn) continue;
      // With no system to go on, mark every constellation's satellite with this ID.
      if (sys == GNSS_UNKNOWN || t.sat.system == sys) t.usedAt = now ? now : 1;
    }
  }
}

static void parseSentence(char *line, uint32_t now) {
  // line is "$...*hh" with no line ending; check the checksum first.
  char *star = strrchr(line, '*');
  if (!star || star[1] == '\0' || star[2] == '\0') return;
  uint8_t sum = 0;
  for (char *p = line + 1; p < star; p++) sum ^= (uint8_t)*p;
  if (sum != (uint8_t)strtoul(star + 1, nullptr, 16)) return;
  *star = '\0';

  char *f[24];
  int n = 0;
  char *p = line + 1;
  f[n++] = p;
  while (*p && n < 24) {
    if (*p == ',') { *p = '\0'; f[n++] = p + 1; }
    p++;
  }
  if (strlen(f[0]) != 5) return;

  uint8_t talkerSystem = systemForTalker(f[0]);
  const char *type = f[0] + 2;
  if (!strcmp(type, "GSV")) parseGsv(f, n, talkerSystem, now);
  else if (!strcmp(type, "GSA")) parseGsa(f, n, talkerSystem, now);
}

static void feedSkyParser(char c, uint32_t now) {
  static char line[100];
  static size_t len = 0;
  static bool overflow = false;

  if (c == '$') { len = 0; overflow = false; }
  if (c == '\r' || c == '\n') {
    if (len > 0 && !overflow && line[0] == '$') {
      line[len] = '\0';
      parseSentence(line, now);
    }
    len = 0;
    return;
  }
  if (len < sizeof(line) - 1) line[len++] = c;
  else overflow = true;
}

// Copies the live satellites into skyShared (sorted by constellation, then ID).
// Called with gpsDataMutex held. Returns the number of satellites in view.
static uint8_t publishSky(uint32_t now) {
  uint8_t count = 0;
  for (auto &t : tracked) {
    if (!t.seenAt) continue;
    if (now - t.seenAt > SAT_STALE_MS) { t.seenAt = 0; continue; }
    SkySat s = t.sat;
    s.used = t.usedAt && now - t.usedAt < SAT_USED_MS;
    // insertion sort; at most MAX_SKY_SATS entries
    int j = count++;
    while (j > 0 && (skyShared[j - 1].system > s.system ||
                     (skyShared[j - 1].system == s.system && skyShared[j - 1].prn > s.prn))) {
      skyShared[j] = skyShared[j - 1];
      j--;
    }
    skyShared[j] = s;
  }
  skySharedCount = count;
  return count;
}

// ---- Obstruction map ----
// Average signal strength by direction relative to the car (0° = straight ahead)
// and elevation. RAM only: fixed size, never written to flash, cleared at reboot.
// No position or time is stored, only "signal from this direction is usually X".
static ObstructionCell obstruction[OBST_AZ_BINS][OBST_EL_BINS];
static uint32_t obstructionSamples = 0;
static bool obstructionRecording = false;
static constexpr uint32_t OBST_INTERVAL_MS = 1000;   // one reading per satellite per second
static constexpr float OBST_MIN_WEIGHT = 1.0f / 50;  // after ~50 readings a cell follows recent ones

// Called once a second from gpsTask with gpsDataMutex held.
static void recordObstruction(uint32_t now) {
  // Heading is meaningless when stopped, and parked readings (garages) would skew the map.
  obstructionRecording = gpsAvailable && gps.speed.isValid() && gps.speed.mph() >= OBST_MIN_SPEED_MPH
                         && gps.course.isValid() && gps.course.age() < 2000;
  if (!obstructionRecording) return;

  float heading = gps.course.deg();
  for (auto &t : tracked) {
    if (!t.seenAt || now - t.seenAt > 1500) continue;
    if (t.sat.elevation < 0 || t.sat.azimuth < 0) continue;
    float rel = fmodf(t.sat.azimuth - heading + 360.0f, 360.0f);
    int a = min((int)(rel / OBST_STEP_DEG), OBST_AZ_BINS - 1);
    int e = min(t.sat.elevation / OBST_STEP_DEG, OBST_EL_BINS - 1);
    ObstructionCell &c = obstruction[a][e];
    // A satellite in view but not received (SNR 0) counts as 0: that is the obstruction.
    float weight = max(1.0f / (c.samples + 1), OBST_MIN_WEIGHT);
    c.snr += (t.sat.snr - c.snr) * weight;
    if (c.samples < UINT16_MAX) c.samples++;
    obstructionSamples++;
  }
}

int copyObstructionMap(ObstructionCell *out, uint32_t *samples, bool *recording, TickType_t wait) {
  if (!gpsDataMutex) return 0;
  if (!xSemaphoreTake(gpsDataMutex, wait)) return -1;
  memcpy(out, obstruction, sizeof(obstruction));
  *samples = obstructionSamples;
  *recording = obstructionRecording;
  xSemaphoreGive(gpsDataMutex);
  return OBST_AZ_BINS * OBST_EL_BINS;
}

bool resetObstructionMap(TickType_t wait) {
  if (!gpsDataMutex || !xSemaphoreTake(gpsDataMutex, wait)) return false;
  memset(obstruction, 0, sizeof(obstruction));
  obstructionSamples = 0;
  xSemaphoreGive(gpsDataMutex);
  return true;
}

int copySkySatellites(SkySat *out, size_t maxCount, TickType_t wait) {
  if (!gpsDataMutex) return 0;
  if (!xSemaphoreTake(gpsDataMutex, wait)) return -1;
  size_t n = min<size_t>(skySharedCount, maxCount);
  memcpy(out, skyShared, n * sizeof(SkySat));
  xSemaphoreGive(gpsDataMutex);
  return (int)n;
}

void gpsTask(void *parameter)
{
  uint32_t gpsStartMs = millis();
  uint32_t lastCharMs = 0;
  bool anyChars = false;
  uint32_t lastDiagMs = 0;
  uint32_t lastObstructionMs = 0;

  for (;;)
  {
    const char *posix = pendingPosix.exchange(nullptr);
    if (posix) {
      tz.setPosix(posix);
      Serial.printf("Timezone changed: %s\n", posix);
    }

    if (settings.enableGPS)
    {
      while (gpsSerial.available() > 0)
      {
        char c = gpsSerial.read();
        // Serial.print(c);
        gps.encode(c);
        lastCharMs = millis();
        feedSkyParser(c, lastCharMs);
        anyChars = true;
      }

      uint32_t now = millis();

      if (gps.location.isUpdated() && gps.location.isValid()) {
        if (!firstFixRecorded) {
          firstFixRecorded = true;
          gpsData.ttffMs = millis() - gpsStartMs;
          Serial.printf("Time to first GPS fix: %lu ms\n", gpsData.ttffMs);
        }

        if (xSemaphoreTake(gpsDataMutex, portMAX_DELAY)) {
          gpsData.latitude = gps.location.lat();
          gpsData.longitude = gps.location.lng();
          gpsData.course = gps.course.deg();
          gpsData.rawTime = convertToUnixTimestamp(gps);

          char dateBuf[11];
          formatLocalDate(gps, dateBuf, sizeof(dateBuf));
          strncpy(gpsData.date, dateBuf, sizeof(gpsData.date));

          char timeBuf[16];
          formatLocalTime(gps, timeBuf, sizeof(timeBuf));
          strncpy(gpsData.time, timeBuf, sizeof(gpsData.time));
          gpsData.time[sizeof(gpsData.time) - 1] = '\0';

          if (gps.time.isValid() && gps.date.isValid()) {
            String name = tz.getTimezoneName(gpsUtcTime(gps), UTC_TIME);
            strncpy(gpsData.tzName, name.c_str(), sizeof(gpsData.tzName) - 1);
            gpsData.tzName[sizeof(gpsData.tzName) - 1] = '\0';
          }

          if (settings.unitSystem == METRIC)
          {
            gpsData.speed = static_cast<uint8_t>(round(gps.speed.kmph()));
            gpsData.altitude = gps.altitude.meters();
            currentSpeed = gpsData.speed;
          }
          else
          {
            gpsData.speed = static_cast<uint8_t>(round(gps.speed.mph()));
            gpsData.altitude = gps.altitude.feet();
            currentSpeed = gpsData.speed;
          }
          xSemaphoreGive(gpsDataMutex);
        }
        gpsAvailable = true;
        lastValidGPSUpdate = millis();
      }

      if (millis() - lastValidGPSUpdate > 5000)
      {
        gpsAvailable = false;
      }

      // Satellites, HDOP and receiver health are refreshed continuously, with or
      // without a fix, so the status page can show progress while searching.
      if (now - lastDiagMs >= DIAG_INTERVAL_MS) {
        lastDiagMs = now;

        const char *status;
        if (!anyChars || now - lastCharMs > NO_DATA_AFTER_MS) status = "no data";
        else if (gpsAvailable) status = "fix";
        else status = "searching";

        if (xSemaphoreTake(gpsDataMutex, pdMS_TO_TICKS(20))) {
          gpsData.satellitesInView = publishSky(now);
          if (now - lastObstructionMs >= OBST_INTERVAL_MS) {
            lastObstructionMs = now;
            recordObstruction(now);
          }
          gpsData.fixType = gsaFixType;
          gpsData.satelliteCount = gps.satellites.isValid() ? gps.satellites.value() : 0;
          gpsData.hdop = gps.hdop.isValid() ? gps.hdop.hdop() : 0;
          strncpy(gpsData.signalQuality, gpsAvailable && gps.hdop.isValid() ? qualityForHdop(gpsData.hdop) : "no fix",
                  sizeof(gpsData.signalQuality) - 1);
          gpsData.signalQuality[sizeof(gpsData.signalQuality) - 1] = '\0';
          gpsData.fixAgeMs = gps.location.isValid() ? gps.location.age() : UINT32_MAX;
          gpsData.charsProcessed = gps.charsProcessed();
          gpsData.passedChecksum = gps.passedChecksum();
          gpsData.failedChecksum = gps.failedChecksum();
          gpsData.sentencesWithFix = gps.sentencesWithFix();
          strncpy(gpsData.status, status, sizeof(gpsData.status) - 1);
          gpsData.status[sizeof(gpsData.status) - 1] = '\0';
          xSemaphoreGive(gpsDataMutex);
        }
      }
    }
    vTaskDelay(pdMS_TO_TICKS(50));
    //Serial.printf("GPS Stack High Water: %u\n", uxTaskGetStackHighWaterMark(NULL));
  }
}
