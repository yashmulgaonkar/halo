// BLE peripheral for ESPHome bluetooth proxies. NimBLE/Bluedroid GATT service
// carrying every reading, plus an advertisement with a packed snapshot so a
// passive proxy (the HA Bluetooth integration) sees live values without
// connecting. Toggled by settings().bleEnabled: portal checkbox
// "BLE broadcast" and the Home Assistant switch "BLE Broadcast".
#include "ble_hub.h"

#include <BLEDevice.h>
#include <WiFi.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "event_log.h"
#include "network_service.h"
#include "sensor_hub.h"
#include "settings.h"

namespace {
// HALO air service. Characteristic UUIDs share this base and differ only in
// the low 16 bits (0x0001..0x0015), so a scanner can tell them apart at a glance.
constexpr char kServiceUuid[] = "aa9ecd19-052a-4e1a-93a7-8fffba1db16a";
constexpr int kValueCount = 19;
constexpr int kSnapIndex = 19;  // index into chr_: packed snapshot, readable + notify
constexpr int kStatusIndex = 20;

std::string charUuid(int low) {
  char buf[37];
  snprintf(buf, sizeof(buf), "aa9ecd19-052a-4e1a-93a7-8fffba1d%04x", low);
  return std::string(buf);
}

#define GF(name) \
  float g_##name(const Readings& r) { return (float)r.name; }
GF(co2) GF(pm1) GF(pm25) GF(pm4) GF(pm10) GF(senTempC) GF(senHum)
GF(bmeTempC) GF(bmeHum) GF(bmePressureHpa) GF(voc) GF(nox) GF(aqi)
GF(co) GF(no2) GF(h2) GF(ch4) GF(ethanol) GF(nh3)
#undef GF

bool okCo2(const Readings& r) { return r.co2Ok; }
bool okSen(const Readings& r) { return r.senOk; }
bool okBme(const Readings& r) { return r.bmeOk; }
bool okMics(const Readings& r) { return r.micsOk; }
bool okNox(const Readings& r) { return r.noxOk; }
bool okAqi(const Readings& r) { return r.aqiOk; }

struct ValDef {
  float (*get)(const Readings&);
  float scale;
  bool signedValue;
  bool (*ok)(const Readings&);
};

// Order matches characteristic UUIDs 0x0001..0x0013. Scales: particles,
// temperatures and humidity carry one decimal; CO, NO2, H2, CH4, ethanol and
// NH3 follow the ESPHome ppm resolution; VOC/NOx indices and AQI are whole.
const ValDef kVals[kValueCount] = {
    {g_co2, 1.0f, false, okCo2},
    {g_pm1, 10.0f, false, okSen},
    {g_pm25, 10.0f, false, okSen},
    {g_pm4, 10.0f, false, okSen},
    {g_pm10, 10.0f, false, okSen},
    {g_senTempC, 10.0f, true, okSen},
    {g_senHum, 10.0f, false, okSen},
    {g_bmeTempC, 10.0f, true, okBme},
    {g_bmeHum, 10.0f, false, okBme},
    {g_bmePressureHpa, 10.0f, true, okBme},
    {g_voc, 1.0f, false, okSen},
    {g_nox, 1.0f, false, okNox},
    {g_aqi, 1.0f, false, okAqi},
    {g_co, 10.0f, false, okMics},
    {g_no2, 100.0f, false, okMics},
    {g_h2, 10.0f, false, okMics},
    {g_ch4, 10.0f, false, okMics},
    {g_ethanol, 100.0f, false, okMics},
    {g_nh3, 100.0f, false, okMics},
};

// halo-<mac3>, same shape as the network service hostname. Computed here so
// BLE can initialise before Wi-Fi (the BT controller aborts in
// coex_core_enable when it is enabled after Wi-Fi is already up).
void haloBleName(char out[20]) {
  uint8_t mac[6] = {};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(out, 20, "halo-%02x%02x%02x", mac[3], mac[4], mac[5]);
}

uint8_t statusBits(const Readings& r) {
  uint8_t b = 0;
  if (r.scdPresent) b |= 1;
  if (r.senPresent) b |= 2;
  if (r.bmePresent) b |= 4;
  if (r.micsPresent) b |= 8;
  if (r.micsReady) b |= 16;
  return b;
}

// 0xFFFF means "no reading": 65535 unsigned, -1 signed.
void putScaled(uint8_t* out, float value, float scale, bool signedValue, bool ok) {
  int32_t iv;
  if (!ok) {
    iv = -1;
  } else {
    float v = value * scale;
    iv = (int32_t)lroundf(v);
    if (signedValue) {
      if (iv > 32767) iv = 32767;
      if (iv < -32768) iv = -32768;
    } else {
      if (iv < 0) iv = 0;
      if (iv > 65535) iv = 65535;
    }
  }
  out[0] = (uint8_t)(iv & 0xFF);
  out[1] = (uint8_t)((iv >> 8) & 0xFF);
}

// Advertisement payload: 10 bytes, little-endian. CO2 ppm, PM2.5 x10,
// SEN temperature x10 C, SEN humidity x10 %, AQI, then the status bits.
void packSnapshot(const Readings& r, uint8_t out[10]) {
  putScaled(out, r.co2, 1.0f, false, r.co2Ok);
  putScaled(out + 2, r.pm25, 10.0f, false, r.senOk);
  putScaled(out + 4, r.senTempC, 10.0f, true, r.senOk);
  putScaled(out + 6, r.senHum, 10.0f, false, r.senOk);
  out[8] = r.aqiOk ? (uint8_t)(r.aqi > 255 ? 255 : r.aqi) : 255;
  out[9] = statusBits(r);
}

// Snapshot characteristic: every value in kVals order (2 bytes each, little-
// endian, same scaling) followed by the status byte. 39 bytes.
void packFull(const Readings& r, uint8_t out[39]) {
  for (int i = 0; i < kValueCount; i++) {
    const ValDef& d = kVals[i];
    putScaled(out + i * 2, d.get(r), d.scale, d.signedValue, d.ok(r));
  }
  out[38] = statusBits(r);
}
}  // namespace

BleHub& ble() {
  static BleHub g_ble;
  return g_ble;
}

void BleHub::startStack() {
  char name[20];
  haloBleName(name);
  BLEDevice::init(name);
  server_ = BLEDevice::createServer();
  BLEServer* srv = static_cast<BLEServer*>(server_);

  // The library auto-creates GAP/GATT and seeds the device-name
  // characteristic from BLEDevice::init; creating GAP again only logs
  // "Duplicate Service start". The scan response carries the name too.

  svc_ = srv->createService(kServiceUuid);
  BLEService* svc = static_cast<BLEService*>(svc_);
  for (int i = 0; i < kValueCount; i++) {
    chr_[i] = svc->createCharacteristic(charUuid(i + 1).c_str(), BLECharacteristic::PROPERTY_READ);
  }
  chr_[kSnapIndex] = svc->createCharacteristic(
      charUuid(kSnapIndex + 1).c_str(),
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  chr_[kStatusIndex] = svc->createCharacteristic(
      charUuid(kStatusIndex + 1).c_str(),
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  svc->start();

  pushReadings(sensors().latest());
  stackUp_ = true;
  evlog("BLE stack up, service %s", kServiceUuid);
}

void BleHub::startAdv() {
  adv_ = BLEDevice::getAdvertising();
  BLEAdvertising* advertising = static_cast<BLEAdvertising*>(adv_);
  uint8_t snap[10];
  packSnapshot(sensors().latest(), snap);
  // flags (3) + 128-bit service data (18 + 10) = exactly 31 bytes.
  BLEAdvertisementData advData;
  advData.setFlags(ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT);
  advData.setServiceData(BLEUUID(kServiceUuid), std::string((const char*)snap, sizeof(snap)));
  advertising->setAdvertisementData(advData);
  BLEAdvertisementData scan;
  char name[20];
  haloBleName(name);
  scan.setName(name);
  advertising->setScanResponseData(scan);
  advertising->start();
  advOn_ = true;
  evlog("BLE advertising as %s", name);
}

void BleHub::pushReadings(const Readings& r) {
  if (!stackUp_) return;
  for (int i = 0; i < kValueCount; i++) {
    const ValDef& d = kVals[i];
    uint8_t buf[2];
    putScaled(buf, d.get(r), d.scale, d.signedValue, d.ok(r));
    static_cast<BLECharacteristic*>(chr_[i])->setValue(buf, 2);
  }
  uint8_t full[39];
  packFull(r, full);
  BLECharacteristic* snap = static_cast<BLECharacteristic*>(chr_[kSnapIndex]);
  snap->setValue(full, sizeof(full));
  snap->notify();
  uint8_t st = statusBits(r);
  BLECharacteristic* stat = static_cast<BLECharacteristic*>(chr_[kStatusIndex]);
  stat->setValue(&st, 1);
  stat->notify();

  // Refresh the advertised snapshot so passive proxies see fresh values.
  if (advOn_ && adv_ != nullptr) {
    BLEAdvertising* advertising = static_cast<BLEAdvertising*>(adv_);
    uint8_t snapAdv[10];
    packSnapshot(r, snapAdv);
    BLEAdvertisementData advData;
    advData.setFlags(ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT);
    advData.setServiceData(BLEUUID(kServiceUuid), std::string((const char*)snapAdv, sizeof(snapAdv)));
    advertising->stop();
    advertising->setAdvertisementData(advData);
    advertising->start();
  }
}

void BleHub::begin() { poll(); }

void BleHub::apply() { poll(); }

void BleHub::poll() {
  bool want = settings().bleEnabled;
  if (want && !stackUp_) {
    startStack();
    startAdv();
    lastSeenMs_ = sensors().latest().updatedMs;
    lastPushMs_ = millis();
    return;
  }
  if (!want && advOn_ && adv_ != nullptr) {
    static_cast<BLEAdvertising*>(adv_)->stop();
    advOn_ = false;
    evlog("BLE advertising stopped");
  }
  if (want && stackUp_) {
    const Readings& r = sensors().latest();
    uint32_t now = millis();
    if (r.updatedMs != lastSeenMs_ && now - lastPushMs_ >= 15000) {
      lastSeenMs_ = r.updatedMs;
      lastPushMs_ = now;
      pushReadings(r);
    }
  }
}