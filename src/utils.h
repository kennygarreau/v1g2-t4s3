#ifndef UTILS_H
#define UTILS_H

#ifdef __cplusplus

#include <vector>

#define BRIGHTNESS_SAVE_DELAY_MS 1500
void serviceBrightnessSave();

extern "C" {
#endif

#include "lvgl.h"

extern uint8_t activeBands;
extern volatile bool statusBarUpdateRequested;

void statusBarTimerTask(void *pv);
void displayTestTask(void *pvParameters);
void processingTask(void *pvParameters);
void processMuteFeedback();

const char *getVersion();
void main_press_handler(lv_event_t * e);
bool get_var_proxyConnected();
bool get_var_customFreqEnabled();
void set_var_bt_connected(bool value);
bool get_var_muted();
void set_var_muted(bool value);
bool get_var_gpsEnabled();
bool get_var_gpsAvailable();
const char *get_var_lowspeedthreshold();
const char *get_var_ssid();
const char *get_var_password();
const char *get_var_ipAddress();
bool get_var_usev1cle();
void set_var_usev1cle(bool switch_state);
bool get_var_v1clePresent();
bool get_var_wifiConnected();
uint8_t get_var_rawMode();
bool get_var_wifiEnabled();
void set_var_wifiEnabled(bool enable);
bool get_var_localWifi();
void set_var_brightness(uint8_t value);
uint8_t get_var_brightness();
int getBluetoothSignalStrength();
int getWifiRSSI();
extern unsigned long getMillis();
void disconnectCurrentDevice();
const char *get_var_logicmode(bool value);
const char *get_var_photoType();
void set_var_photoType(const char *value);
bool get_var_wifiClientConnected();
bool get_var_useProxy();
void set_var_useProxy(bool value);

bool get_var_muteToGray();
void set_var_muteToGray(bool value);

bool get_var_colorBars();
void set_var_colorBars(bool value);

bool get_var_useDefaultV1Mode();
void set_var_useDefaultV1Mode(bool value);

bool get_var_showBogeys();
void set_var_showBogeys(bool value);

bool get_var_blankDisplay();
void set_var_blankDisplay(bool value);

bool get_var_dispBTIcon();
void set_var_dispBTIcon(bool value);

bool get_var_useImperial();
void set_var_useImperial(bool value);

int get_var_speedThreshold();
void set_var_speedThreshold(int value);

void set_var_prioBars(int value);
int get_var_prioBars();
void set_var_prio_alert_freq(const char *value);
bool get_showAlertTable();
void set_var_showAlertTable(bool value);
void set_var_alertCount(int value);
uint8_t get_var_alertCount();
void set_var_alertTableSize(int value);
int get_var_alertTableSize();
const char** get_var_frequencies();
const char** get_var_directions();
bool get_var_lockoutDisplay();     // every current alert is locked out: draw in the lockout color
uint32_t get_var_lockoutColor();   // 0xRRGGBB
uint8_t get_var_rowLockMask();     // bit i: alert table row i is locked out

bool get_var_kAlert();
bool get_var_kaAlert();
bool get_var_xAlert();
bool get_var_laserAlert();
bool get_var_alertPresent();
void set_var_photoAlertPresent(bool value);
bool get_var_photoAlertPresent();

bool get_var_arrowPrioFront();
bool get_var_arrowPrioSide();
bool get_var_arrowPrioRear();

//pins
#define PIN_SD_CMD                   13
#define PIN_SD_CLK                   11
#define PIN_SD_D0                    12
#define PIN_D9   44  //              RXD0
#define PIN_D10  43  //              TXD0
#define RXD 44
#define TXD 43
#define PIN_IIC_SCL                  12
#define PIN_IIC_SDA                  11

#ifdef __cplusplus
}
void set_var_frequencies(const std::vector<AlertTableData>& alertDataList);
bool detectorReportsMuted();  // the mute state the V1 last reported

#endif

#endif // UTILS_H
