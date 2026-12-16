#include "ble.h"
#include "v1_packet.h"
#include "v1_config.h"
#include "utils.h"
#include "ui/blinking.h"

bool serialReceived = false;
bool versionReceived = false;
bool volumeReceived = false;
bool userBytesReceived = false;
bool sweepSectionsReceived = false;
bool maxSweepIndexReceived = false;
bool allSweepDefinitionsReceived = false;

std::vector<uint8_t> latestRawData;
std::vector<uint8_t> previousRawData;

SemaphoreHandle_t bleMutex;
SemaphoreHandle_t bleNotifyMutex;

static constexpr uint32_t scanTimeMs = 5 * 1000;

bool bleInit = true;
bool newDataAvailable = false;
static bool notifySubscribed = false;
bool needsMode = true;

NimBLERemoteService* dataRemoteService = nullptr;
NimBLERemoteCharacteristic* infDisplayDataCharacteristic = nullptr;
NimBLERemoteCharacteristic* clientWriteCharacteristic = nullptr;
NimBLEClient* pClient = nullptr;
NimBLEScan* pBLEScan = nullptr;

NimBLEServer* pServer;
NimBLEService* pRadarService;
NimBLECharacteristic* pAlertNotifyChar;
NimBLECharacteristic* pAlertNotifyLongChar;
NimBLECharacteristic* pAlertNotifyAlt;
NimBLECharacteristic* pCommandWriteChar;
NimBLECharacteristic* pCommandWriteLongChar;
NimBLECharacteristic* pCommandWritewithout;

const uint8_t notificationOn[] = {0x1, 0x0};

void restartAdvertisingTask(void* param) {
  vTaskDelay(pdMS_TO_TICKS(150));
  NimBLEDevice::startAdvertising();
  vTaskDelete(NULL);
}

void printAdvertisingDetails() {
  Serial.println("\n========== ADVERTISING DETAILS ==========");
  
  NimBLEAdvertising* pAdvertising = NimBLEDevice::getAdvertising();
  Serial.printf("Advertising active: %s\n", pAdvertising->isAdvertising() ? "YES" : "NO");
  
  std::vector<uint8_t> advPayload = pAdvertising->getAdvertisementData().getPayload();
  
  Serial.printf("Adv Data Size: %d bytes (max 31)\n", advPayload.size());
  Serial.print("Adv Data (hex): ");
  for (uint8_t b : advPayload) {
    Serial.printf("%02X ", b);
  }
  Serial.println();
  
  if (pRadarService) {
    Serial.printf("\nService UUID: %s\n", pRadarService->getUUID().toString().c_str());
    Serial.printf("Service started: %s\n", pRadarService->isStarted() ? "YES" : "NO");
    
    // Print all characteristics
    std::vector<NimBLECharacteristic*> chars = pRadarService->getCharacteristics();
    Serial.printf("Characteristics count: %d\n", chars.size());
    for (auto* pChar : chars) {
      Serial.printf("  - %s (properties: 0x%02X)\n", 
        pChar->getUUID().toString().c_str(),
        pChar->getProperties());
    }
  }
  
  Serial.println("=========================================\n");
}

void onProxyReady() {
  if (!NimBLEDevice::getAdvertising()->isAdvertising()) {
    xTaskCreate(restartAdvertisingTask, "adv_restart", 2048, NULL, 1, NULL);

    if (NimBLEDevice::startAdvertising()) {
      Serial.println("Advertising started after client connection.");
    }
  }
}

class ClientCallbacks : public NimBLEClientCallbacks {
  void onConnect(NimBLEClient* pClient) override {
    Serial.printf("BLE Connected to: %s on core %d\n", pClient->getPeerAddress().toString().c_str(), xPortGetCoreID());
    bt_connected = true;
    bleInit = true;
    if (!bleNotifyMutex) bleNotifyMutex = xSemaphoreCreateMutex(); // once: tasks may be holding it
  }

  void onDisconnect(NimBLEClient* pClient, int reason) override {
    Serial.printf("%s Disconnected, reason = %d - Restarting scan in 2s\n", 
                  pClient->getPeerAddress().toString().c_str(), reason);

    bt_connected = false;
    // The reconnect deletes this connection's service and characteristic objects
    // (connect(deleteAttributes = true)). Drop the pointers now, so nothing writes through
    // a freed object before displayReader() finds the new ones.
    clientWriteCharacteristic = nullptr;
    infDisplayDataCharacteristic = nullptr;
    dataRemoteService = nullptr;
    if (settings.proxyBLE) {
      NimBLEDevice::stopAdvertising();
    }

    xTaskCreate([](void*){
      vTaskDelay(pdMS_TO_TICKS(2000));
      NimBLEDevice::getScan()->start(scanTimeMs);
      vTaskDelete(NULL);
    }, "BLEScanRestart", 2048, NULL, 1, NULL);
  }

  void onConnectFail(NimBLEClient* pClient, int reason) override {
    Serial.printf("%s Connect failed, reason = %d\n", 
      pClient->getPeerAddress().toString().c_str(), reason);
    // The scan was stopped for this connect: start it again, or nothing would ever connect.
    NimBLEDevice::getScan()->start(scanTimeMs);
  }
} clientCallbacks;
  
// "Use V1C LE" off: a V1G is used when one advertises, and a V1C LE is used when a scan ends
// without one (a V1 Gen1 has no Bluetooth of its own: the V1C LE is its only way in).
static bool v1gSeen = false;
static bool v1cSeen = false;
static NimBLEAddress v1cAddress;

// Connect to a V1G (V1 Gen2) or a V1C LE (V1connection LE, which also serves a V1 Gen1).
static bool connectToV1(const NimBLEAddress& address, bool viaV1C) {
  v1gSeen = false;
  v1cSeen = false;
  pClient = NimBLEDevice::getClientByPeerAddress(address);
  if (!pClient) {
    pClient = NimBLEDevice::createClient(address);
    if (!pClient) {
      Serial.printf("Failed to create client\n");
      return false;
    }
  }

  if (!pClient->connect(true, true, false)) {
    Serial.println("Failed to connect, deleting client...");
    NimBLEDevice::deleteClient(pClient);
    pClient = nullptr;
    return false;
  }
  v1le = viaV1C;
  pClient->setClientCallbacks(&clientCallbacks, false);
  return true;
}

class ScanCallbacks : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* advertisedDevice) override {

    if (advertisedDevice->haveServiceUUID() && advertisedDevice->isAdvertisingService(bmeServiceUUID)) {
      std::string deviceName = advertisedDevice->getName(); // common name
      std::string deviceAddrStr = advertisedDevice->getAddress().toString(); // mac

      if (deviceName.length() < 3) return;
      std::string devicePrefix = deviceName.substr(0,3);

      if (devicePrefix == "V1C") {
        Serial.printf("%s found: %s | MAC: %s\n", devicePrefix.c_str(), deviceName.c_str(), deviceAddrStr.c_str());
        if (settings.useV1LE && !bt_connected) {
          Serial.println("Attempting to connect to V1C LE");
          NimBLEDevice::getScan()->stop();
          connectToV1(advertisedDevice->getAddress(), true);
        } else if (!v1cSeen) {
          Serial.println("V1C LE found; using it if no V1G shows up in this scan");
          v1cSeen = true;
          v1cAddress = advertisedDevice->getAddress();
        }
      }
      else if (devicePrefix == "V1G") {
        Serial.printf("%s found: %s | MAC: %s\n", devicePrefix.c_str(), deviceName.c_str(), deviceAddrStr.c_str());
        v1gSeen = true;
        if (!settings.useV1LE && !bt_connected) {
          Serial.println("Attempting to connect to V1G");
          NimBLEDevice::getScan()->stop();
          connectToV1(advertisedDevice->getAddress(), false);
        }
      }
    }
  }

  void onScanEnd(const NimBLEScanResults& results, int reason) override {
      bt_connected = false;
      bool useV1C = v1cSeen && !v1gSeen && !settings.useV1LE;
      v1gSeen = false;
      v1cSeen = false;
      if (useV1C) {
        Serial.println("No V1G found; attempting to connect to V1C LE");
        if (connectToV1(v1cAddress, true)) return;
      }
      NimBLEDevice::getScan()->start(scanTimeMs);
  }
} scanCallbacks;

class CommandWriteCallback : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pCharacteristic, NimBLEConnInfo& connInfo) override {
    std::string cmd = pCharacteristic->getValue();

    if (clientWriteCharacteristic) {
      if (clientWriteCharacteristic->writeValue(cmd)) {
        /*
        Serial.print("Command forwarded to V1G2: ");
        for (char c : cmd) Serial.printf("%02X ", (uint8_t)c);
        Serial.println();
        */
      } else {
        Serial.println("Failed to forward command.");
      }
    } else {
      Serial.println("Write characteristic not ready.");
    }
  }
};

class ProxyServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo) override {
    unsigned long proxyConnect = millis() - bootMillis;
    Serial.printf(
      "BLE client connected after %.2f s\n"
      "  Address: %s\n"
      "  ConnHandle: %d\n"
      "  MTU: %d\n"
      "  Encrypted: %s\n"
      "  Authenticated: %s\n"
      "  Bonded: %s\n",
      proxyConnect / 1000.0,
      connInfo.getAddress().toString().c_str(),
      connInfo.getConnHandle(),
      connInfo.getMTU(),
      connInfo.isEncrypted() ? "yes" : "no",
      connInfo.isAuthenticated() ? "yes" : "no",
      connInfo.isBonded() ? "yes" : "no"
    ); 
    proxyConnected = true;
  }

  void onDisconnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo, int reason) override {
    proxyConnected = false;

    Serial.printf("BLE client disconnected. Reason=0x%02X (%d)\n", reason, reason);
    if (bt_connected) {
      Serial.println("BLE client disconnected, restart advertising");
      delay(50);
      pServer->getAdvertising()->start();
    }
  }

  void onMTUChange(uint16_t MTU, ble_gap_conn_desc* desc) {
    Serial.printf("MTU Changed to: %d for connection %d\n", MTU, desc->conn_handle);
  }
};

class NotifyCharCallbacks : public NimBLECharacteristicCallbacks {
  void onSubscribe(NimBLECharacteristic* pChar,
                   NimBLEConnInfo& connInfo,
                   uint16_t subValue) override {

    notifySubscribed = (subValue & 0x01);

    Serial.printf(
      "Client SUBSCRIBE event\n"
      "  Char UUID: %s\n"
      "  subValue: 0x%02X\n"
      "  Address: %s\n",
      pChar->getUUID().toString().c_str(),
      subValue,
      notifySubscribed ? "yes" : "no",
      connInfo.getAddress().toString().c_str()
    );
  }
};

static void notifyDisplayCallbackv2(NimBLERemoteCharacteristic* pCharacteristic, uint8_t* pData, size_t length, bool isNotify) {
  if (!pData) return;

  if (pAlertNotifyChar && settings.proxyBLE) {
    if (xSemaphoreTake(bleNotifyMutex, pdMS_TO_TICKS(50))) {
      pAlertNotifyChar->setValue(pData, length);
      if (notifySubscribed) {
        pAlertNotifyChar->notify();
      }
      xSemaphoreGive(bleNotifyMutex);
    }
  }

  bool hasAlerts = false;
  uint8_t packetId = pData[3];
  noteEspFrame(pData, length);

  if (packetId == 0x31) {
    // A V1 Gen1 never puts laser in the alert table: laser shows only here, as the laser bit of the
    // band image. Decode those packets, and the first one after the laser goes, so the decoder can
    // start and end the laser alert.
    static bool laserWasShown = false;
    bool laserShown = length > 9 && ((pData[8] | pData[9]) & 0x01);
    hasAlerts = (pData[7] != 0x00) || laserShown || laserWasShown;  // 0x31: bar graph (byte 7) or laser
    laserWasShown = laserShown;
    // A Gen1 shows its mode only as the idle bogey counter letter: decode when it changes, so a mode
    // change made on the V1 itself shows here too.
    static uint8_t lastIdleDigit = 0;
    if (!hasAlerts && length > 5 && pData[5] != lastIdleDigit) {
      lastIdleDigit = pData[5];
      if (isV1Gen1()) hasAlerts = true;
    }
    // Idle status packets are not decoded, so pick up the mute indicator clearing here. Muted is the
    // MUTE LED (band image bit 4) or the soft mute (aux0 bit 0).
    if (!hasAlerts && !alertPresent && muted && length > 8 && !(pData[8] & 0x10) &&
        !(length > 10 && (pData[10] & 0x01))) set_var_muted(false);
  } 
  else if (packetId == 0x43) {
    hasAlerts = (pData[5] & 0x0F) != 0; // Low nibble is the alert count.
    // The last alert stays on screen for ALERT_HOLD_MS after the table empties.
    if (hasAlerts) noteAlertTableActive();
    else noteAlertTableEmpty();
    // muted = false;
    // Preserve the complete table while its replacement arrives.
    // Existing band timeouts handle inactivity without per-packet LVGL timers.
  }
  else {
    hasAlerts = true;
  }

  if (hasAlerts || needsMode) {
    //latestRawData.assign(pData, pData + length);
    newDataAvailable = true;
    std::vector<uint8_t> packetCopy(pData, pData + length);
    PacketDecoder decoder(packetCopy);
    decoder.decode_v2(settings.lowSpeedThreshold, currentSpeed);
  }
}

void displayReader(NimBLEClient* pClient) {
  dataRemoteService = pClient->getService(bmeServiceUUID);
  if (!dataRemoteService) {
      Serial.println("Failed to find bmeServiceUUID!");
      return;
  }
  
  infDisplayDataCharacteristic = dataRemoteService->getCharacteristic(infDisplayDataUUID);
  if (!infDisplayDataCharacteristic) {
      Serial.println("Failed to find infDisplayDataCharacteristic.");
      return;
  }
  
  if (infDisplayDataCharacteristic->canNotify()) {
    infDisplayDataCharacteristic->subscribe(true, notifyDisplayCallbackv2);
    Serial.println("Subscribed to alert notifications.");
  } else {
    Serial.println("Characteristic does not support notifications.");
    return;
  }
  
  clientWriteCharacteristic = dataRemoteService->getCharacteristic(clientWriteUUID);
  if (!clientWriteCharacteristic) {
    Serial.println("Failed to find clientWriteCharacteristic.");
    return;
  }
  
  NimBLERemoteDescriptor* pDesc = infDisplayDataCharacteristic->getDescriptor(BLEUUID((uint16_t)0x2902));
  if (pDesc) {
    pDesc->writeValue((uint8_t*)notificationOn, 2, true);
  }
  
  vTaskDelay(pdMS_TO_TICKS(50));
  noteV1Connected();
  
  if (settings.turnOffDisplay) {
    uint8_t value = settings.onlyDisplayBTIcon ? 0x01 : 0x00;
    clientWriteCharacteristic->writeValue(
        (uint8_t*)Packet::reqTurnOffMainDisplay(value), 8, false
    );
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  
  clientWriteCharacteristic->writeValue(
    (uint8_t*)Packet::reqStartAlertData(), 7, false
  );
  
  if (settings.proxyBLE) {
    onProxyReady();
  }
}

void queryDeviceInfo(NimBLEClient* pClient) {
    NimBLERemoteService* pService = pClient->getService(deviceInfoUUID);
  
    if (pService == nullptr) {
      Serial.println("Device Information Service not found.");
      return;
    }
  
    struct CharacteristicMapping {
      const char* name;
      const char* uuid;
      std::string* storage;
    } characteristics[] = {
      {"Manufacturer Name", "2A29", &manufacturerName},
      {"Model Number", "2A24", &modelNumber},
      //{"Serial Number", "2A25", &serialNumber},
      //{"Hardware Revision", "2A27", &hardwareRevision},
      //{"Firmware Revision", "2A26", &firmwareRevision},
      //{"Software Revision", "2A28", &softwareRevision}
    };
  
    for (const auto& charInfo : characteristics) {
      NimBLERemoteCharacteristic* pCharacteristic = pService->getCharacteristic(NimBLEUUID(charInfo.uuid));
      if (pCharacteristic != nullptr) {
        *charInfo.storage = pCharacteristic->readValue();
  
        size_t pos = charInfo.storage->find('\0');
        if (pos != std::string::npos) {
          charInfo.storage->erase(pos);
        }
        Serial.printf("%s: %s\n", charInfo.name, charInfo.storage->c_str());
      } else {
        Serial.printf("%s not found.\n", charInfo.name);
      }
    }
  }

void requestSerialNumber() {
      clientWriteCharacteristic->writeValue((uint8_t*)Packet::reqSerialNumber(), 7, false);
      delay(10);
  }
  
void requestVersion() {
    clientWriteCharacteristic->writeValue((uint8_t*)Packet::reqVersion(), 7, false);
    delay(10);
}

void requestVolume() {
  if (xSemaphoreTake(bleMutex, pdMS_TO_TICKS(100))) {
    clientWriteCharacteristic->writeValue((uint8_t*)Packet::reqCurrentVolume(), 7, false);
    vTaskDelay(10);
    xSemaphoreGive(bleMutex);
  }
}

void requestUserBytes() {
    clientWriteCharacteristic->writeValue((uint8_t*)Packet::reqUserBytes(), 7, false);
    vTaskDelay(10);
}

void requestSweepSections() {
  if (bt_connected && clientWriteCharacteristic) {
    clientWriteCharacteristic->writeValue((uint8_t*)Packet::reqSweepSections(), 7, false);
    vTaskDelay(10);
  }
}

void requestMaxSweepIndex() {
  if (bt_connected && clientWriteCharacteristic) {
    clientWriteCharacteristic->writeValue((uint8_t*)Packet::reqMaxSweepIndex(), 7, false);
    vTaskDelay(10);
  }
}

void requestAllSweepDefinitions() {
  if (bt_connected && clientWriteCharacteristic) {
    clientWriteCharacteristic->writeValue((uint8_t*)Packet::reqAllSweepDefinitions(), 7, false);
    vTaskDelay(10);
  }
}

void reqBatteryVoltage() {
  if (bt_connected && clientWriteCharacteristic && !alertPresent) {
    if (xSemaphoreTake(bleMutex, pdMS_TO_TICKS(100))) {
      clientWriteCharacteristic->writeValue((uint8_t*)Packet::reqBatteryVoltage(), 7, false);
      vTaskDelay(10);
      xSemaphoreGive(bleMutex);
    }
  }
}

void batteryTask(void *p) {
  const TickType_t delay = pdMS_TO_TICKS(10000);

  while (true) {
    reqBatteryVoltage();
    vTaskDelay(delay);
  }
}

void reqVolume() {
  if (bt_connected && clientWriteCharacteristic && !alertPresent) {
    if (xSemaphoreTake(bleMutex, pdMS_TO_TICKS(100))) {
      clientWriteCharacteristic->writeValue((uint8_t*)Packet::reqCurrentVolume(), 7, false);
      vTaskDelay(10);
      xSemaphoreGive(bleMutex);
    }
  }
}

void volumeTask(void *p) {
  const TickType_t delay = pdMS_TO_TICKS(61000);

  while (true) {
      reqVolume();
      vTaskDelay(delay);
  }
}

void requestMute() {
  if (!settings.displayTest && clientWriteCharacteristic && bt_connected) {
    clientWriteCharacteristic->writeValue((uint8_t*)Packet::reqMuteOn(), 7, false);
  }
}

void reqMuteOff() {
  if (!settings.displayTest && clientWriteCharacteristic && bt_connected) {
    clientWriteCharacteristic->writeValue((uint8_t*)Packet::reqMuteOff(), 7, false);
  }
}

// Turn the V1's own display off or on to match "Turn Off V1 Display" (on-screen "BLANK V1"), right
// away instead of at the next connect. A Gen1 got reqTurnOffMainDisplay with no data byte from
// V1connection (bench, V3.8945, 10:41:41): the "keep the BT icon" byte is only sent to a Gen2.
void applyV1MainDisplay() {
  if (settings.displayTest || !clientWriteCharacteristic || !bt_connected) return;
  if (!settings.turnOffDisplay) {
    clientWriteCharacteristic->writeValue((uint8_t*)Packet::reqTurnOnMainDisplay(), 7, false);
  } else if (isV1Gen1()) {
    clientWriteCharacteristic->writeValue((uint8_t*)Packet::reqTurnOffMainDisplayNoIcon(), 7, false);
  } else {
    clientWriteCharacteristic->writeValue(
        (uint8_t*)Packet::reqTurnOffMainDisplay(settings.onlyDisplayBTIcon ? 0x01 : 0x00), 8, false);
  }
}

void initBLE() {
  bleMutex = xSemaphoreCreateMutex();
  if (settings.proxyBLE) {
    Serial.println("initializing as BLE Proxy");
    NimBLEDevice::init("V1 Proxy");
    NimBLEDevice::setDeviceName("V1C-LE-T4S3");
    NimBLEDevice::setPower(ESP_PWR_LVL_P9);
    initBLEServer();
  } else {
    Serial.println("initializing as BLE client only");
    NimBLEDevice::init("V1G2 Client");
    NimBLEDevice::setPower(ESP_PWR_LVL_P9);
  }

  NimBLEScan* pScan = NimBLEDevice::getScan();
  pScan->setScanCallbacks(&scanCallbacks);
  pScan->setInterval(100);
  pScan->setWindow(75);
  pScan->setActiveScan(true);
  pScan->start(scanTimeMs);
}

void initBLEServer() {
  pServer = NimBLEDevice::createServer();
  pServer->setCallbacks(new ProxyServerCallbacks());

  pRadarService = pServer->createService(bmeServiceUUID);

  pAlertNotifyChar = pRadarService->createCharacteristic(
    infDisplayDataUUID,
    NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY
  );

  pAlertNotifyLongChar = pRadarService->createCharacteristic(
    clientLongOutUUID,
    NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY
  );

  pAlertNotifyAlt = pRadarService->createCharacteristic(
    infDisplayDataAltUUID,
    NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY
  );

  pCommandWriteChar = pRadarService->createCharacteristic(
    clientWriteUUID,
    NIMBLE_PROPERTY::WRITE_NR // V1 Companion validates this is a no-response property
  );

  pCommandWriteLongChar = pRadarService->createCharacteristic(
    clientWriteLongUUID,
    NIMBLE_PROPERTY::WRITE_NR
  );

  pCommandWritewithout = pRadarService->createCharacteristic(
    writewithoutUUID,
    NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR
  );

  NotifyCharCallbacks* notifyCallbacks = new NotifyCharCallbacks();
  pAlertNotifyChar->setCallbacks(notifyCallbacks);
  pAlertNotifyLongChar->setCallbacks(notifyCallbacks);
  pAlertNotifyAlt->setCallbacks(notifyCallbacks);

  CommandWriteCallback* writeCallbacks = new CommandWriteCallback();
  pCommandWriteChar->setCallbacks(writeCallbacks);
  pCommandWriteLongChar->setCallbacks(writeCallbacks);
  pCommandWritewithout->setCallbacks(writeCallbacks);
  pRadarService->start();

  //pServer->setCallbacks(new ProxyServerCallbacks());

  NimBLEAdvertising* pAdvertising = NimBLEDevice::getAdvertising();
  // Advertising data
  NimBLEAdvertisementData advData;
  advData.setFlags(0x06);
  advData.setCompleteServices(pRadarService->getUUID());
  advData.setAppearance(0x0C80);

  pAdvertising->setAdvertisementData(advData);
  
  // Scan response data
  NimBLEAdvertisementData scanRespData;
  scanRespData.setName("V1C-LE-S3");
  pAdvertising->setScanResponseData(scanRespData);

  pAdvertising->setMinInterval(0x80);
  pAdvertising->setMaxInterval(0xC0);
  pAdvertising->start();
  vTaskDelay(100);

  printAdvertisingDetails();
}
