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

extern Timezone tz;
extern HardwareSerial gpsSerial;
extern TinyGPSPlus gps;

#endif
