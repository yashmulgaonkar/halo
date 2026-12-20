#pragma once

#include <stdint.h>

#include "readings.h"

// BLE peripheral for ESPHome bluetooth proxies and any central that finds
// HALO by advertisement. NimBLE runs a GATT service that carries every
// reading, and the advertisement itself carries a packed snapshot so a
// passive proxy (HA Bluetooth integration) sees live values without
// connecting. Toggled by settings().bleEnabled: the portal checkbox
// "BLE broadcast" and the Home Assistant switch "BLE Broadcast".
class BleHub {
 public:
  void begin();
  void poll();
  void apply();  // reconcile the running adapter with the setting
  bool advertising() const { return advOn_; }

 private:
  void startStack();
  void startAdv();
  void pushReadings(const Readings& r);

  bool stackUp_ = false;
  bool advOn_ = false;
  uint32_t lastPushMs_ = 0;
  uint32_t lastSeenMs_ = 0;
  void* server_ = nullptr;  // BLEServer*
  void* svc_ = nullptr;     // BLEService*
  void* adv_ = nullptr;     // BLEAdvertising*
  void* chr_[21] = {};      // BLECharacteristic*, 19 values + snapshot + status
};

BleHub& ble();