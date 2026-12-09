#include "sensor_hub.h"

#include <Arduino.h>
#include <Wire.h>
#include <math.h>
#include <string.h>

#include <Adafruit_BMP5xx.h>
#include <SensirionI2cSen66.h>
#include <SensirionI2cSfa4x.h>

#include "aqi.h"
#include "board_pins.h"

namespace {
SensorHub g_sensors;
SensirionI2cSen66 g_sen;
SensirionI2cSfa4x g_sfa;
Adafruit_BMP5xx g_bmp;
uint8_t g_bmpAddr = BMP5XX_DEFAULT_ADDRESS;
constexpr uint8_t kMicsAddr = 0x75;

float clampHum(float h) {
  if (h < 0) return 0;
  if (h > 100) return 100;
  return h;
}
}  // namespace

SensorHub& sensors() { return g_sensors; }

bool SensorHub::probe(uint8_t address) {
  Wire1.beginTransmission(address);
  return Wire1.endTransmission() == 0;
}

bool SensorHub::micsWrite(uint8_t reg, uint8_t value) {
  Wire1.beginTransmission(kMicsAddr);
  Wire1.write(reg);
  Wire1.write(value);
  return Wire1.endTransmission() == 0;
}

bool SensorHub::micsRead(uint8_t reg, uint8_t* data, size_t len) {
  Wire1.beginTransmission(kMicsAddr);
  Wire1.write(reg);
  if (Wire1.endTransmission(false) != 0) return false;
  if (Wire1.requestFrom(kMicsAddr, (uint8_t)len) != (int)len) return false;
  for (size_t i = 0; i < len; i++) data[i] = Wire1.read();
  return true;
}

void SensorHub::begin() {
  // Shared with the touch controller and SY6970 PMU. touchBegin() already
  // started it at 100 kHz; begin() again is harmless and keeps this standalone.
  Wire1.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  Wire1.setClock(100000);

  Serial.println("Sensor bus scan:");
  for (uint8_t addr = 1; addr < 127; addr++) {
    if (probe(addr)) Serial.printf("  0x%02X\n", addr);
  }

  readings_.senPresent = probe(SEN66_I2C_ADDR_6B);
  readings_.sfaPresent = probe(SFA40_I2C_ADDR_5D);
  readings_.bmpPresent = probe(BMP5XX_DEFAULT_ADDRESS) || probe(BMP5XX_ALTERNATIVE_ADDRESS);

  if (readings_.senPresent) {
    g_sen.begin(Wire1, SEN66_I2C_ADDR_6B);
    int16_t err = g_sen.deviceReset();
    delay(1200);
    int8_t rawName[32] = {};
    err = g_sen.getProductName(rawName, sizeof(rawName) - 1);
    if (!err && rawName[0]) {
      strncpy(readings_.senName, (const char*)rawName, sizeof(readings_.senName) - 1);
      Serial.printf("Air sensor %s\n", readings_.senName);
    } else {
      Serial.printf("Air sensor name failed: %d\n", err);
    }
    // Sensirion engineering-guide defaults, same as the V1 SEN55 profile.
    err = g_sen.setVocAlgorithmTuningParameters(100, 72, 72, 180, 50, 230);
    if (err) Serial.printf("SEN66 VOC tuning failed: %d\n", err);
    err = g_sen.setCo2SensorAutomaticSelfCalibration(settings().co2Asc ? 1 : 0);
    if (err) Serial.printf("SEN66 ASC write failed: %d\n", err);
    err = g_sen.startContinuousMeasurement();
    if (err) {
      Serial.printf("SEN66 start failed: %d\n", err);
      readings_.senPresent = false;
    } else {
      Serial.printf("SEN66 measuring, ASC %s\n", settings().co2Asc ? "on" : "off");
    }
  } else {
    Serial.println("SEN66 not found");
  }

  if (readings_.sfaPresent) {
    g_sfa.begin(Wire1, SFA40_I2C_ADDR_5D);
    g_sfa.stopContinuousMeasurement();
    delay(50);
    int16_t err = g_sfa.startContinuousMeasurement();
    if (err) {
      Serial.printf("SFA40 start failed: %d\n", err);
      readings_.sfaPresent = false;
    } else {
      Serial.println("SFA40 measuring");
    }
  } else {
    Serial.println("SFA40 not found");
  }

  if (readings_.bmpPresent) {
    g_bmpAddr = probe(BMP5XX_DEFAULT_ADDRESS) ? BMP5XX_DEFAULT_ADDRESS : BMP5XX_ALTERNATIVE_ADDRESS;
    if (!g_bmp.begin(g_bmpAddr, &Wire1)) {
      readings_.bmpPresent = false;
      Serial.println("BMP580 begin failed");
    } else {
      Serial.printf("BMP580 at 0x%02X\n", g_bmpAddr);
    }
  } else {
    Serial.println("BMP580 not found");
  }

  readings_.micsPresent = probe(kMicsAddr);
  if (readings_.micsPresent) {
    uint8_t mode = 0;
    if (!micsRead(0x0A, &mode, 1)) {
      readings_.micsPresent = false;
      Serial.println("MiCS-4514 read failed");
    } else if (mode == 0x00) {
      micsWrite(0x0A, 0x01);
      micsReadyAtMs_ = millis() + 180000;
      Serial.println("MiCS-4514 waking, 3 min warmup");
    } else {
      micsReadyAtMs_ = millis();
      Serial.println("MiCS-4514 already awake");
    }
  } else {
    Serial.println("MiCS-4514 not found");
  }

  started_ = true;
}

void SensorHub::requestAsc(bool enable) {
  ascValue_ = enable;
  ascPending_ = true;
}

void SensorHub::requestCalibration(uint16_t ppm) {
  if (ppm < 400) ppm = 400;
  if (ppm > 2000) ppm = 2000;
  calPpm_ = ppm;
  calPending_ = true;
}

void SensorHub::requestFanClean() { cleanPending_ = true; }

void SensorHub::applyPending() {
  // ASC and forced recalibration are only accepted in idle mode on the SEN66.
  if (ascPending_ && readings_.senPresent) {
    ascPending_ = false;
    g_sen.stopMeasurement();
    delay(1000);
    int16_t err = g_sen.setCo2SensorAutomaticSelfCalibration(ascValue_ ? 1 : 0);
    delay(10);
    g_sen.startContinuousMeasurement();
    Serial.printf("SEN66 ASC %s (%d)\n", ascValue_ ? "on" : "off", err);
  } else if (ascPending_) {
    ascPending_ = false;
  }

  if (calPending_ && readings_.senPresent) {
    calPending_ = false;
    g_sen.stopMeasurement();
    delay(1000);
    uint16_t correction = 0;
    int16_t err = g_sen.performForcedCo2Recalibration(calPpm_, correction);
    delay(400);
    g_sen.startContinuousMeasurement();
    Serial.printf("SEN66 forced cal to %u ppm, correction %u, err %d\n", calPpm_, correction, err);
  } else if (calPending_) {
    calPending_ = false;
  }

  if (cleanPending_ && readings_.senPresent) {
    cleanPending_ = false;
    int16_t err = g_sen.startFanCleaning();
    Serial.printf("SEN66 fan clean (%d)\n", err);
  } else if (cleanPending_) {
    cleanPending_ = false;
  }
}

void SensorHub::readClimate() {
  readings_.bmpOk = false;
  if (!readings_.bmpPresent) return;
  if (!g_bmp.performReading()) return;
  float t = g_bmp.temperature;
  float pHpa = g_bmp.pressure;
  if (isnan(t) || isnan(pHpa)) return;
  readings_.bmpTempC = t;
  readings_.bmpPressureHpa = pHpa;
  readings_.bmpOk = true;
  // The BMP580 is the better barometer: feed it to the SEN66's CO2 compensation.
  if (readings_.senPresent && pHpa >= 700.0f && pHpa <= 1200.0f) {
    g_sen.setAmbientPressure((uint16_t)(pHpa + 0.5f));
  }
}

void SensorHub::readParticles() {
  readings_.co2Ok = false;
  readings_.senOk = false;
  readings_.noxOk = false;
  readings_.aqiOk = false;
  readings_.aqiEvac = false;
  if (!readings_.senPresent) return;

  // Read the raw integers: the SEN66 library scales them without checking, so its "no data
  // yet" codes would come out as 6553.5 ug/m3, 163.8 C, 327.67 %RH and 3276.7 index points.
  // The sensor sends 0xFFFF (PM, CO2) or 0x7FFF (humidity, temperature, VOC, NOx) until it
  // has a value, which is the first several seconds after start.
  constexpr uint16_t kNoneU16 = 0xFFFF;
  constexpr int16_t kNoneS16 = 0x7FFF;
  uint16_t pm1Raw = 0, pm25Raw = 0, pm4Raw = 0, pm10Raw = 0, co2 = 0;
  int16_t humRaw = 0, tempRaw = 0, vocRaw = 0, noxRaw = 0;
  int16_t err = g_sen.readMeasuredValuesAsIntegers(pm1Raw, pm25Raw, pm4Raw, pm10Raw, humRaw, tempRaw, vocRaw, noxRaw, co2);
  if (err) return;
  if (pm1Raw == kNoneU16 || pm25Raw == kNoneU16 || pm4Raw == kNoneU16 || pm10Raw == kNoneU16 ||
      humRaw == kNoneS16 || tempRaw == kNoneS16) {
    return;  // not measuring yet: leave every reading unset
  }
  const float pm1 = pm1Raw / 10.0f;
  const float pm25 = pm25Raw / 10.0f;
  const float pm4 = pm4Raw / 10.0f;
  const float pm10 = pm10Raw / 10.0f;
  const float hum = humRaw / 100.0f;
  const float temp = tempRaw / 200.0f;
  const bool vocValid = vocRaw != kNoneS16;
  const float voc = vocValid ? vocRaw / 10.0f : 0.0f;
  const float nox = noxRaw != kNoneS16 ? noxRaw / 10.0f : NAN;

  const Settings& cfg = settings();
  readings_.pm1 = pm1;
  readings_.pm25 = pm25;
  readings_.pm4 = pm4;
  readings_.pm10 = pm10;
  readings_.senTempC = temp - cfg.senTempOffset + cfg.tempBias;
  readings_.senHum = clampHum(hum - cfg.senHumOffset + cfg.humBias);
  readings_.voc = voc;
  appliedTemp_ = cfg.tempBias;
  appliedHum_ = cfg.humBias;
  // NOx is unknown (NaN above) for the first ~10 s after start, and CO2 (0xFFFF) for the
  // first few seconds.
  if (!isnan(nox)) {
    readings_.nox = nox + cfg.gasBias[6];
    appliedGas_[6] = cfg.gasBias[6];
    readings_.noxOk = true;
  }
  if (co2 > 0 && co2 != 0xFFFF) {
    readings_.co2 = co2;
    readings_.co2Ok = true;
  }
  readings_.vocQuality = vocValid ? vocQualityLabel(voc) : "--";
  readings_.senOk = true;
  readings_.aqiOk = haloDisplayAqi(pm25, readings_.aqi, readings_.aqiEvac);
}

void SensorHub::readFormaldehyde() {
  readings_.sfaOk = false;
  if (!readings_.sfaPresent) return;
  float hcho = 0;
  float hum = 0;
  float temp = 0;
  uint16_t status = 0;
  int16_t err = g_sfa.readMeasurementData(hcho, hum, temp, status);
  if (err || isnan(hcho)) return;
  readings_.hcho = hcho + settings().gasBias[7];
  appliedGas_[7] = settings().gasBias[7];
  readings_.sfaTempC = temp;
  readings_.sfaHum = clampHum(hum);
  readings_.sfaOk = true;
}

void SensorHub::readGases() {
  readings_.micsOk = false;
  readings_.micsReady = false;
  if (!readings_.micsPresent) return;
  if ((int32_t)(millis() - micsReadyAtMs_) < 0) return;
  readings_.micsReady = true;

  uint8_t data[6];
  if (!micsRead(0x04, data, 6)) return;
  uint16_t ox = ((uint16_t)data[0] << 8) | data[1];
  uint16_t red = ((uint16_t)data[2] << 8) | data[3];
  uint16_t power = ((uint16_t)data[4] << 8) | data[5];

  if (!micsCalibrated_) {
    oxCal_ = (float)((int)power - (int)ox);
    redCal_ = (float)((int)power - (int)red);
    micsCalibrated_ = (oxCal_ != 0.0f && redCal_ != 0.0f);
    Serial.printf("MiCS cal ox=%.0f red=%.0f\n", oxCal_, redCal_);
    return;
  }

  float redF = (float)((int)power - (int)red) / redCal_;
  float oxF = (float)((int)power - (int)ox) / oxCal_;

  float co = 0;
  if (redF > 3.4f) co = 0;
  else if (redF < 0.01f) co = 1000;
  else co = 4.2f / powf(redF, 1.2f);

  float no2 = 0;
  if (oxF >= 0.3f) no2 = 0.164f * powf(oxF, 0.975f);
  no2 -= settings().no2Offset;

  float ch4 = 0;
  if (redF <= 0.9f && redF >= 0.5f) ch4 = 630.0f / powf(redF, 4.4f);

  float ethanol = 0;
  if (redF <= 1.0f && redF >= 0.02f) ethanol = 1.52f / powf(redF, 1.55f);

  float h2 = 0;
  if (redF <= 0.9f && redF >= 0.02f) h2 = 0.85f / powf(redF, 1.75f);

  float nh3 = 0;
  if (redF <= 0.98f && redF >= 0.2532f) nh3 = 0.9f / powf(redF, 4.6f);

  readings_.co = co + settings().gasBias[0];
  readings_.no2 = no2 + settings().gasBias[1];
  readings_.h2 = h2 + settings().gasBias[2];
  readings_.ch4 = ch4 + settings().gasBias[3];
  readings_.ethanol = ethanol + settings().gasBias[4];
  readings_.nh3 = nh3 + settings().gasBias[5];
  for (int i = 0; i < 6; i++) appliedGas_[i] = settings().gasBias[i];
  readings_.micsOk = true;
}

void SensorHub::syncBias() {
  const Settings& cfg = settings();
  if (readings_.senOk) {
    readings_.senTempC += cfg.tempBias - appliedTemp_;
    readings_.senHum = clampHum(readings_.senHum + (cfg.humBias - appliedHum_));
    if (readings_.noxOk) readings_.nox += cfg.gasBias[6] - appliedGas_[6];
  }
  if (readings_.sfaOk) readings_.hcho += cfg.gasBias[7] - appliedGas_[7];
  if (readings_.micsOk) {
    float* vals[] = {&readings_.co, &readings_.no2, &readings_.h2, &readings_.ch4, &readings_.ethanol, &readings_.nh3};
    for (int i = 0; i < 6; i++) *vals[i] += cfg.gasBias[i] - appliedGas_[i];
  }
  appliedTemp_ = cfg.tempBias;
  appliedHum_ = cfg.humBias;
  for (int i = 0; i < 8; i++) appliedGas_[i] = cfg.gasBias[i];
  if (readings_.senOk || readings_.sfaOk || readings_.micsOk) readings_.updatedMs = millis();
}

void SensorHub::updateNowcast() {
  if (!readings_.senOk) return;
  uint32_t key;
  time_t now = time(nullptr);
  if (now > 1700000000) key = (uint32_t)(now / 3600);
  else key = millis() / 3600000UL;

  if (!hourOpen_) {
    hourKey_ = key;
    hourOpen_ = true;
  }
  if (key != hourKey_) {
    if (hourSamples_ > 0) {
      float a25 = hourSum25_ / hourSamples_;
      float a10 = hourSum10_ / hourSamples_;
      if (hourCount_ < kHours) {
        hourPm25_[hourCount_] = a25;
        hourPm10_[hourCount_] = a10;
        hourCount_++;
      } else {
        for (int i = 1; i < kHours; i++) {
          hourPm25_[i - 1] = hourPm25_[i];
          hourPm10_[i - 1] = hourPm10_[i];
        }
        hourPm25_[kHours - 1] = a25;
        hourPm10_[kHours - 1] = a10;
      }
    }
    hourKey_ = key;
    hourSum25_ = 0;
    hourSum10_ = 0;
    hourSamples_ = 0;
  }
  hourSum25_ += readings_.pm25;
  hourSum10_ += readings_.pm10;
  hourSamples_++;

  if (hourCount_ >= kHours) {
    float newest25[kHours];
    float newest10[kHours];
    for (int i = 0; i < kHours; i++) {
      newest25[i] = hourPm25_[kHours - 1 - i];
      newest10[i] = hourPm10_[kHours - 1 - i];
    }
    readings_.nowcastOk = haloNowcastAqi(newest25, newest10, kHours, readings_.nowcast);
  }
}

void SensorHub::poll(bool mqttConnected) {
  if (!started_) return;
  bool command = ascPending_ || calPending_ || cleanPending_;
  if (command) applyPending();
  uint32_t now = millis();
  if (lastPollMs_ != 0 && (now - lastPollMs_) < 10000) return;
  lastPollMs_ = now;

  readClimate();
  readParticles();
  readFormaldehyde();
  readGases();
  updateNowcast();
  readings_.updatedMs = now;

  if (!mqttConnected) {
    time_t epoch = time(nullptr);
    const Settings& cfg = settings();
    history_.sample(readings_, (uint32_t)epoch, cfg.historyIntervalS, cfg.historyDays, cfg.historyEnabled);
  }
}
