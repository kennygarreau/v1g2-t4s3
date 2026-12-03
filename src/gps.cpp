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
// Satellites in view come from GSV sentences, sent separately by each constellation
// (GPS, GLONASS, Galileo, BeiDou x2, QZSS); field 3 is that constellation's total.
static const char *GSV_SENTENCES[] = {"GPGSV", "GLGSV", "GAGSV", "GBGSV", "BDGSV", "GQGSV"};
static constexpr size_t GSV_COUNT = sizeof(GSV_SENTENCES) / sizeof(GSV_SENTENCES[0]);
static TinyGPSCustom gsvInView[GSV_COUNT];
// GSA field 2 is the fix type: 1 = none, 2 = 2D, 3 = 3D.
static TinyGPSCustom gsaFixType[2];

static constexpr uint32_t NO_DATA_AFTER_MS = 3000;   // no characters for this long = "no data"
static constexpr uint32_t IN_VIEW_STALE_MS = 5000;   // drop a constellation not reported for this long
static constexpr uint32_t DIAG_INTERVAL_MS = 250;

static const char *qualityForHdop(float hdop) {
  if (hdop < 2) return "excellent";
  if (hdop <= 5) return "good";
  if (hdop <= 10) return "moderate";
  return "poor";
}

void gpsTask(void *parameter)
{
  for (size_t i = 0; i < GSV_COUNT; i++) gsvInView[i].begin(gps, GSV_SENTENCES[i], 3);
  gsaFixType[0].begin(gps, "GPGSA", 2);
  gsaFixType[1].begin(gps, "GNGSA", 2);

  uint32_t gpsStartMs = millis();
  uint32_t lastCharMs = 0;
  bool anyChars = false;
  uint8_t inView[GSV_COUNT] = {0};
  uint32_t inViewAt[GSV_COUNT] = {0};
  uint8_t fixType = 0;
  uint32_t lastDiagMs = 0;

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
        anyChars = true;
      }

      uint32_t now = millis();
      for (size_t i = 0; i < GSV_COUNT; i++) {
        if (gsvInView[i].isUpdated()) {
          inView[i] = (uint8_t)atoi(gsvInView[i].value());
          inViewAt[i] = now;
        }
      }
      for (auto &gsa : gsaFixType) {
        if (gsa.isUpdated()) fixType = (uint8_t)atoi(gsa.value());
      }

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

        uint8_t totalInView = 0;
        for (size_t i = 0; i < GSV_COUNT; i++) {
          if (inViewAt[i] && now - inViewAt[i] < IN_VIEW_STALE_MS) totalInView += inView[i];
        }

        const char *status;
        if (!anyChars || now - lastCharMs > NO_DATA_AFTER_MS) status = "no data";
        else if (gpsAvailable) status = "fix";
        else status = "searching";

        if (xSemaphoreTake(gpsDataMutex, pdMS_TO_TICKS(20))) {
          gpsData.satellitesInView = totalInView;
          gpsData.fixType = fixType;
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
