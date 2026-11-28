#include "halo_ui.h"
#include "monogram_icon.h"
#include "status_icons.h"

#include <Arduino.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "aqi.h"
#include "event_log.h"
#include "board_pins.h"
#include "halo_version.h"
#include "network_service.h"
#include "sensor_hub.h"
#include "settings.h"
#include "touch_in.h"

namespace {
HaloUi g_ui;

constexpr uint32_t kCard = 0x141820;
constexpr uint32_t kText = 0xF4F7FB;
constexpr uint32_t kMuted = 0x93A0B5;
constexpr uint32_t kGood = 0x3DDC97;
constexpr uint32_t kMod = 0xE6C85C;
constexpr uint32_t kUsg = 0xF0A04B;
constexpr uint32_t kBad = 0xF07167;
constexpr uint32_t kWorse = 0xC084FC;
constexpr uint32_t kWorst = 0xC43B4E;

lv_color_t hex(uint32_t c) { return lv_color_hex(c); }

void styleTile(lv_obj_t* tile) {
  lv_obj_set_style_bg_color(tile, hex(0x000000), 0);
  lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(tile, 0, 0);
  lv_obj_set_style_pad_left(tile, 8, 0);
  lv_obj_set_style_pad_right(tile, 8, 0);
  lv_obj_set_style_pad_top(tile, 8, 0);
  lv_obj_set_style_pad_bottom(tile, 14, 0);
  lv_obj_set_style_pad_row(tile, 6, 0);
  lv_obj_set_flex_flow(tile, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(tile, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
}

lv_obj_t* card(lv_obj_t* parent, lv_coord_t height) {
  lv_obj_t* obj = lv_obj_create(parent);
  lv_obj_set_width(obj, lv_pct(100));
  lv_obj_set_height(obj, height);
  lv_obj_set_style_bg_color(obj, hex(kCard), 0);
  lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(obj, 0, 0);
  lv_obj_set_style_radius(obj, 16, 0);
  lv_obj_set_style_pad_all(obj, 8, 0);
  lv_obj_set_style_shadow_width(obj, 0, 0);
  lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
  return obj;
}

lv_obj_t* statusRail(lv_obj_t* parent) {
  lv_obj_t* bar = lv_obj_create(parent);
  lv_obj_set_size(bar, 4, lv_pct(68));
  lv_obj_add_flag(bar, LV_OBJ_FLAG_IGNORE_LAYOUT);
  // Sit in the left padding, clear of the text that starts at the content edge.
  lv_obj_align(bar, LV_ALIGN_LEFT_MID, -12, 0);
  lv_obj_set_style_radius(bar, 3, 0);
  lv_obj_set_style_border_width(bar, 0, 0);
  lv_obj_set_style_bg_color(bar, hex(kMuted), 0);
  lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
  return bar;
}

void pinLeft(lv_obj_t* obj, lv_coord_t y) {
  lv_obj_add_flag(obj, LV_OBJ_FLAG_IGNORE_LAYOUT);
  lv_obj_align(obj, LV_ALIGN_LEFT_MID, 6, y);
}

lv_obj_t* text(lv_obj_t* parent, const char* value, const lv_font_t* font, uint32_t color) {
  lv_obj_t* label = lv_label_create(parent);
  lv_label_set_text(label, value);
  lv_obj_set_style_text_font(label, font, 0);
  lv_obj_set_style_text_color(label, hex(color), 0);
  return label;
}

lv_color_t aqiColor(int aqi, bool evacuate) {
  if (evacuate || aqi > 300) return hex(kWorst);
  if (aqi <= 50) return hex(kGood);
  if (aqi <= 100) return hex(kMod);
  if (aqi <= 150) return hex(kUsg);
  if (aqi <= 200) return hex(kBad);
  return hex(kWorse);
}

lv_color_t upperBand(float v, float green, float yellow, float orange) {
  if (v <= green) return hex(kGood);
  if (v <= yellow) return hex(kMod);
  if (orange >= 0 && v <= orange) return hex(kUsg);
  return hex(kBad);
}

lv_color_t tempColor(float c) {
  if (c >= 18 && c <= 24) return hex(kGood);
  if ((c > 24 && c <= 27) || (c >= 16 && c < 18)) return hex(kMod);
  if ((c > 27 && c <= 30) || (c >= 10 && c < 16)) return hex(kUsg);
  return hex(kBad);
}

lv_color_t humColor(float h) {
  if (h >= 30 && h <= 50) return hex(kGood);
  if ((h > 50 && h <= 60) || (h >= 20 && h < 30)) return hex(kMod);
  if ((h > 60 && h <= 70) || (h >= 10 && h < 20)) return hex(kUsg);
  return hex(kBad);
}

float shownTemp(float celsius, uint8_t unit) {
  if (unit == TEMP_C) return celsius;
  if (unit == TEMP_K) return celsius + 273.15f;
  return celsius * 9.0f / 5.0f + 32.0f;
}

const char* unitSuffix(uint8_t unit) {
  if (unit == TEMP_C) return "C";
  if (unit == TEMP_K) return "K";
  return "F";
}

void setReading(lv_obj_t* label, const char* text) {
  lv_label_set_text(label, text);
  // Six characters ("100.00", "6924.92") run into the name and unit at 28px.
  lv_obj_set_style_text_font(label, strlen(text) >= 6 ? &lv_font_montserrat_18 : &lv_font_montserrat_28, 0);
}

void placeVoc(lv_obj_t* word, lv_obj_t* tag, const char* quality) {
  // "Very abnormal" and "Extremely abnormal" break onto two lines so the 28px index keeps its size.
  char label[32];
  snprintf(label, sizeof(label), "%s", quality != nullptr ? quality : "--");
  char* space = strchr(label, ' ');
  if (space != nullptr) *space = '\n';
  lv_label_set_text(word, label);
  lv_obj_align(tag, LV_ALIGN_LEFT_MID, 6, space != nullptr ? -25 : -9);
  lv_obj_align(word, LV_ALIGN_LEFT_MID, 6, 9);
}

float clampStep(float value, float lo, float hi) {
  if (value < lo) return lo;
  if (value > hi) return hi;
  return value;
}
}  // namespace

HaloUi& ui() { return g_ui; }

void HaloUi::updateDots() {
  for (int i = 0; i < kPages; i++) {
    if (dots_[i] == nullptr) continue;
    lv_obj_set_style_bg_color(dots_[i], hex(i == page_ ? kText : 0x2C3544), 0);
  }
}

void HaloUi::showPage(int page, const char* why) {
  if (page < 0) page = kPages - 1;
  if (page >= kPages) page = 0;
  // Neighbors slide. Wrapping from the last page to the first would travel
  // through the page in between, so that jump stays a snap.
  int distance = page - page_;
  if (distance < 0) distance = -distance;
  if (page != page_) evlog("PAGE %d->%d by %s", page_, page, why);
  page_ = page;
  if (tv_) lv_obj_set_tile_id(tv_, page_, 0, distance == 1 ? LV_ANIM_ON : LV_ANIM_OFF);
  lastAutoMs_ = millis();
  updateDots();
}

void HaloUi::swapDataPages() {
  // Air and gases rotate. The weather and device pages stay out of the rotation.
  showPage(page_ == kAirPage ? kGasPage : kAirPage, "auto-rotate");
}

void HaloUi::nextPage() {
  const Settings& cfg = settings();
  if (cfg.pageRotation && cfg.pageIntervalS > 0) swapDataPages();
  else showPage(page_ + 1, "swipe-left");
}

void HaloUi::prevPage() {
  const Settings& cfg = settings();
  if (cfg.pageRotation && cfg.pageIntervalS > 0) swapDataPages();
  else showPage(page_ - 1, "swipe-right");
}

void HaloUi::begin() {
  lv_obj_t* screen = lv_scr_act();
  lv_obj_set_style_bg_color(screen, hex(0x000000), 0);
  lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
  lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

  tv_ = lv_tileview_create(screen);
  lv_obj_set_size(tv_, HALO_LCD_W, HALO_LCD_H);
  lv_obj_align(tv_, LV_ALIGN_TOP_LEFT, 0, 0);
  lv_obj_set_style_bg_color(tv_, hex(0x000000), 0);
  lv_obj_set_style_border_width(tv_, 0, 0);
  lv_obj_set_style_pad_all(tv_, 0, 0);
  lv_obj_set_scrollbar_mode(tv_, LV_SCROLLBAR_MODE_OFF);
  lv_obj_add_event_cb(tv_, [](lv_event_t* e) {
    HaloUi* self = static_cast<HaloUi*>(lv_event_get_user_data(e));
    lv_obj_t* active = lv_tileview_get_tile_act(self->tv_);
    for (int i = 0; i < kPages; i++) {
      if (self->tiles_[i] == active && self->page_ != i) {
        evlog("PAGE %d->%d by tileview", self->page_, i);
        self->page_ = i;
      }
    }
    self->updateDots();
    self->lastAutoMs_ = millis();
  }, LV_EVENT_VALUE_CHANGED, this);

  // Finger drags are handled as a completed swipe. Live scrolling fights the
  // full-screen refresh, so the tiles do not scroll under the finger.
  for (int i = 0; i < kPages; i++) {
    tiles_[i] = lv_tileview_add_tile(tv_, i, 0, LV_DIR_NONE);
    styleTile(tiles_[i]);
  }

  buildWeather(tiles_[kWeatherPage]);
  buildAir(tiles_[kAirPage]);
  buildGases(tiles_[kGasPage]);
  buildDevice(tiles_[kPages - 1]);
  lv_obj_set_tile_id(tv_, kAirPage, 0, LV_ANIM_OFF);

  lv_obj_t* dock = lv_obj_create(lv_layer_top());
  lv_obj_set_size(dock, 52, 7);
  lv_obj_align(dock, LV_ALIGN_BOTTOM_MID, 0, 0);
  lv_obj_set_style_bg_opa(dock, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(dock, 0, 0);
  lv_obj_set_style_pad_all(dock, 0, 0);
  lv_obj_set_flex_flow(dock, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(dock, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(dock, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
  for (int i = 0; i < kPages; i++) {
    dots_[i] = lv_obj_create(dock);
    lv_obj_set_size(dots_[i], 7, 7);
    lv_obj_set_style_radius(dots_[i], LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(dots_[i], 0, 0);
    lv_obj_clear_flag(dots_[i], LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
  }
  updateDots();
  lastAutoMs_ = millis();
}

void HaloUi::buildMenu(lv_obj_t* tile, int slot) {
  lv_obj_t* header = lv_obj_create(tile);
  lv_obj_set_width(header, lv_pct(100));
  lv_obj_set_height(header, 26);
  lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(header, 0, 0);
  lv_obj_set_style_pad_all(header, 0, 0);
  lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(header, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(header, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* brand = lv_obj_create(header);
  lv_obj_set_height(brand, 26);
  lv_obj_set_width(brand, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_opa(brand, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(brand, 0, 0);
  lv_obj_set_style_pad_all(brand, 0, 0);
  lv_obj_set_flex_flow(brand, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(brand, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(brand, 6, 0);
  lv_obj_clear_flag(brand, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t* monogram = lv_img_create(brand);
  lv_img_set_src(monogram, &kMonogramIcon);
  lv_obj_set_style_img_recolor_opa(monogram, LV_OPA_COVER, 0);
  lv_obj_set_style_img_recolor(monogram, hex(kText), 0);
  lv_obj_clear_flag(monogram, LV_OBJ_FLAG_CLICKABLE);
  wifiIcon_[slot] = lv_img_create(brand);
  lv_img_set_src(wifiIcon_[slot], &kWifiIcon);
  lv_obj_set_style_img_recolor_opa(wifiIcon_[slot], LV_OPA_COVER, 0);
  lv_obj_set_style_img_recolor(wifiIcon_[slot], hex(kBad), 0);
  lv_obj_clear_flag(wifiIcon_[slot], LV_OBJ_FLAG_CLICKABLE);
  mqttIcon_[slot] = lv_img_create(brand);
  lv_img_set_src(mqttIcon_[slot], &kMqttOffIcon);
  lv_obj_clear_flag(mqttIcon_[slot], LV_OBJ_FLAG_CLICKABLE);
  timeLabel_[slot] = text(header, "--:--", &lv_font_montserrat_18, kText);
}

void HaloUi::buildWeather(lv_obj_t* tile) {
  lv_obj_set_flex_align(tile, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  buildMenu(tile, 2);
  weatherPage_.build(tile);
}

void HaloUi::buildAir(lv_obj_t* tile) {
  lv_obj_set_flex_align(tile, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_row(tile, 0, 0);
  buildMenu(tile, 0);

  lv_obj_t* aqi = card(tile, 74);
  lv_obj_set_style_pad_all(aqi, 4, 0);
  aqiRail_ = lv_obj_create(aqi);
  lv_obj_set_size(aqiRail_, 6, lv_pct(78));
  lv_obj_add_flag(aqiRail_, LV_OBJ_FLAG_IGNORE_LAYOUT);
  lv_obj_align(aqiRail_, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_set_style_radius(aqiRail_, 4, 0);
  lv_obj_set_style_border_width(aqiRail_, 0, 0);
  lv_obj_set_style_bg_color(aqiRail_, hex(kMuted), 0);
  lv_obj_set_flex_flow(aqi, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(aqi, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_row(aqi, 0, 0);
  text(aqi, "AIR QUALITY", &lv_font_montserrat_12, kMuted);
  aqiValue_ = text(aqi, "--", &lv_font_montserrat_28, kText);
  aqiCat_ = text(aqi, "Waiting for air", &lv_font_montserrat_14, kMuted);

  lv_obj_t* co2 = card(tile, 52);
  lv_obj_set_style_pad_left(co2, 16, 0);
  co2Rail_ = statusRail(co2);
  pinLeft(text(co2, "CO2", &lv_font_montserrat_14, kMuted), -9);
  pinLeft(text(co2, "ppm", &lv_font_montserrat_12, kMuted), 9);
  co2Value_ = text(co2, "--", &lv_font_montserrat_28, kText);
  lv_obj_add_flag(co2Value_, LV_OBJ_FLAG_IGNORE_LAYOUT);
  lv_obj_align(co2Value_, LV_ALIGN_RIGHT_MID, -2, 0);

  lv_obj_t* climate = lv_obj_create(tile);
  lv_obj_set_width(climate, lv_pct(100));
  lv_obj_set_height(climate, 74);
  lv_obj_set_style_bg_opa(climate, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(climate, 0, 0);
  lv_obj_set_style_pad_all(climate, 0, 0);
  lv_obj_set_style_pad_column(climate, 6, 0);
  lv_obj_set_flex_flow(climate, LV_FLEX_FLOW_ROW);
  lv_obj_clear_flag(climate, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* temp = card(climate, 74);
  lv_obj_set_width(temp, 80);
  lv_obj_set_style_pad_left(temp, 16, 0);
  tempRail_ = statusRail(temp);
  lv_obj_set_height(tempRail_, 22);  // same length as the PRES and PM rails
  lv_obj_set_flex_flow(temp, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(temp, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_t* tempTag = text(temp, "TEMP", &lv_font_montserrat_12, kMuted);
  lv_obj_set_style_translate_y(tempTag, 8, 0);
  tempValue_ = text(temp, "--", &lv_font_montserrat_28, kText);
  tempUnit_ = text(temp, "F", &lv_font_montserrat_12, kMuted);
  lv_obj_set_style_translate_y(tempValue_, 3, 0);
  lv_obj_set_style_translate_y(tempUnit_, -5, 0);
  watchTap(temp, 0);

  lv_obj_t* hum = card(climate, 74);
  lv_obj_set_width(hum, 78);
  lv_obj_set_style_pad_left(hum, 16, 0);
  humRail_ = statusRail(hum);
  lv_obj_set_height(humRail_, 22);  // same length as the PRES and PM rails
  lv_obj_set_flex_flow(hum, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(hum, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_t* humTag = text(hum, "HUMIDITY", &lv_font_montserrat_12, kMuted);
  lv_obj_set_style_translate_y(humTag, 8, 0);
  humValue_ = text(hum, "--", &lv_font_montserrat_28, kText);
  lv_obj_set_style_translate_y(humValue_, 3, 0);
  lv_obj_t* humUnit = text(hum, "%", &lv_font_montserrat_12, kMuted);
  lv_obj_set_style_translate_y(humUnit, -5, 0);
  watchTap(hum, 1);

  lv_obj_t* pressure = card(tile, 50);
  lv_obj_set_style_pad_left(pressure, 16, 0);
  presRail_ = statusRail(pressure);
  pinLeft(text(pressure, "PRES", &lv_font_montserrat_14, kMuted), -9);
  pinLeft(text(pressure, "hPa", &lv_font_montserrat_12, kMuted), 9);
  pressureValue_ = text(pressure, "--", &lv_font_montserrat_28, kText);
  lv_obj_add_flag(pressureValue_, LV_OBJ_FLAG_IGNORE_LAYOUT);
  lv_obj_align(pressureValue_, LV_ALIGN_RIGHT_MID, -2, 0);

  const char* pmNames[] = {"PM1", "PM2.5", "PM4", "PM10"};
  for (int i = 0; i < 4; i++) {
    lv_obj_t* row = card(tile, 48);
    lv_obj_set_style_pad_left(row, 16, 0);
    pmRail_[i] = statusRail(row);
    pinLeft(text(row, pmNames[i], &lv_font_montserrat_14, kMuted), -9);
    pinLeft(text(row, "ug/m3", &lv_font_montserrat_12, kMuted), 9);
    pmValue_[i] = text(row, "--", &lv_font_montserrat_28, kText);
    lv_obj_add_flag(pmValue_[i], LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_align(pmValue_[i], LV_ALIGN_RIGHT_MID, -2, 0);
  }

  lv_obj_t* voc = card(tile, 76);
  lv_obj_set_style_pad_left(voc, 16, 0);
  vocRail_ = statusRail(voc);
  vocTag_ = text(voc, "VOC IDX", &lv_font_montserrat_12, kMuted);
  pinLeft(vocTag_, -9);
  vocWord_ = text(voc, "--", &lv_font_montserrat_14, kMuted);
  pinLeft(vocWord_, 9);
  vocValue_ = text(voc, "--", &lv_font_montserrat_28, kText);
  lv_obj_add_flag(vocValue_, LV_OBJ_FLAG_IGNORE_LAYOUT);
  lv_obj_align(vocValue_, LV_ALIGN_RIGHT_MID, -2, 0);
}

void HaloUi::buildGases(lv_obj_t* tile) {
  lv_obj_set_flex_align(tile, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_row(tile, 0, 0);

  buildMenu(tile, 1);

  const char* names[] = {"CO", "NO2", "H2", "CH4", "Ethanol", "NH3", "NOx", "HCHO"};
  const char* units[] = {"ppm", "ppm", "ppm", "ppm", "ppm", "ppm", "idx", "ppb"};
  for (int i = 0; i < 8; i++) {
    lv_obj_t* row = card(tile, 58);
    lv_obj_set_style_pad_left(row, 16, 0);
    gasPip_[i] = lv_obj_create(row);
    lv_obj_set_size(gasPip_[i], 4, lv_pct(68));
    lv_obj_add_flag(gasPip_[i], LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_align(gasPip_[i], LV_ALIGN_LEFT_MID, -12, 0);
    lv_obj_set_style_radius(gasPip_[i], 3, 0);
    lv_obj_set_style_border_width(gasPip_[i], 0, 0);
    lv_obj_set_style_bg_color(gasPip_[i], hex(0x2C3544), 0);
    text(row, names[i], &lv_font_montserrat_12, kMuted);
    lv_obj_align(lv_obj_get_child(row, 1), LV_ALIGN_LEFT_MID, 6, -10);
    text(row, units[i], &lv_font_montserrat_12, kMuted);
    lv_obj_align(lv_obj_get_child(row, 2), LV_ALIGN_LEFT_MID, 6, 10);
    gasValue_[i] = text(row, "--", &lv_font_montserrat_28, kText);
    lv_obj_align(gasValue_[i], LV_ALIGN_RIGHT_MID, -4, 0);
    watchTap(row, 2 + i);
  }
}

void HaloUi::buildDevice(lv_obj_t* tile) {
  text(tile, "DEVICE", &lv_font_montserrat_14, kMuted);

  // Temperature unit: two buttons that behave as a radio group.
  lv_obj_t* units = card(tile, 78);
  lv_obj_set_flex_flow(units, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(units, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_row(units, 6, 0);
  text(units, "TEMPERATURE UNIT", &lv_font_montserrat_12, kMuted);
  lv_obj_t* unitRow = lv_obj_create(units);
  lv_obj_set_width(unitRow, lv_pct(100));
  lv_obj_set_height(unitRow, 36);
  lv_obj_set_style_bg_opa(unitRow, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(unitRow, 0, 0);
  lv_obj_set_style_pad_all(unitRow, 0, 0);
  lv_obj_set_flex_flow(unitRow, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(unitRow, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(unitRow, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  const char* unitNames[2] = {"\xC2\xB0" "F", "\xC2\xB0" "C"};
  const uint8_t unitIds[2] = {TEMP_F, TEMP_C};
  for (int i = 0; i < 2; i++) {
    lv_obj_t* btn = lv_obj_create(unitRow);
    lv_obj_set_size(btn, 66, 34);
    lv_obj_set_style_radius(btn, 17, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(btn, HaloUi::onUnitTap, LV_EVENT_CLICKED, (void*)(intptr_t)unitIds[i]);
    lv_obj_t* mark = text(btn, unitNames[i], &lv_font_montserrat_18, kText);
    lv_obj_center(mark);
    lv_obj_clear_flag(mark, LV_OBJ_FLAG_CLICKABLE);
    unitBtn_[i] = btn;
  }
  updateUnitButtons();

  lv_obj_t* body = card(tile, 430);
  lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(body, 8, 0);
  devBody_ = text(body, "Starting", &lv_font_montserrat_14, kText);
  lv_label_set_long_mode(devBody_, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(devBody_, lv_pct(100));
  text(body, "Swipe left for the next page, right for the previous. Hold a temperature, humidity, or gas row to adjust its offset. Hold BOOT for 5 seconds to forget Wi-Fi.",
       &lv_font_montserrat_12, kMuted);
  lv_label_set_long_mode(lv_obj_get_child(body, -1), LV_LABEL_LONG_WRAP);
  lv_obj_set_width(lv_obj_get_child(body, -1), lv_pct(100));
}

void HaloUi::refreshClock(const UiStatus& status) {
  char buf[16];
  time_t now = time(nullptr);
  if (now < 1700000000) {
    snprintf(buf, sizeof(buf), "--:--");
  } else {
    struct tm local;
    localtime_r(&now, &local);
    if (status.clock24h) strftime(buf, sizeof(buf), "%H:%M", &local);
    else {
      int hour = local.tm_hour % 12;
      if (hour == 0) hour = 12;
      snprintf(buf, sizeof(buf), "%d:%02d%s", hour, local.tm_min, local.tm_hour >= 12 ? "PM" : "AM");
    }
  }
  for (int i = 0; i < 3; i++) {
    if (timeLabel_[i] == nullptr) continue;
    lv_label_set_text(timeLabel_[i], buf);
    lv_obj_set_style_img_recolor(wifiIcon_[i], hex(status.wifi ? kGood : kBad), 0);
    lv_img_set_src(mqttIcon_[i], status.mqtt ? &kMqttOnIcon : &kMqttOffIcon);
  }
}

void HaloUi::refresh(const UiStatus& status) {
  const Readings& r = *status.readings;
  if (r.aqiOk) {
    char buf[16];
    if (r.aqiEvac) snprintf(buf, sizeof(buf), "EVAC");
    else snprintf(buf, sizeof(buf), "%d", r.aqi);
    setReading(aqiValue_, buf);
    lv_label_set_text(aqiCat_, aqiCategory(r.aqi, r.aqiEvac));
    lv_color_t color = aqiColor(r.aqi, r.aqiEvac);
    lv_obj_set_style_text_color(aqiValue_, color, 0);
    lv_obj_set_style_text_color(aqiCat_, color, 0);
    lv_obj_set_style_bg_color(aqiRail_, color, 0);
  } else {
    setReading(aqiValue_, "--");
    lv_label_set_text(aqiCat_, r.senPresent ? "Warming up" : "SEN66 missing");
    lv_obj_set_style_text_color(aqiValue_, hex(kText), 0);
    lv_obj_set_style_text_color(aqiCat_, hex(kMuted), 0);
    lv_obj_set_style_bg_color(aqiRail_, hex(kMuted), 0);
  }

  lv_label_set_text(tempUnit_, unitSuffix(status.tempUnit));
  if (r.senOk) {
    char buf[16];
    lv_color_t temp = tempColor(r.senTempC);
    snprintf(buf, sizeof(buf), "%.1f", shownTemp(r.senTempC, status.tempUnit));
    setReading(tempValue_, buf);
    lv_obj_set_style_text_color(tempValue_, temp, 0);
    lv_obj_set_style_bg_color(tempRail_, temp, 0);
    lv_color_t hum = humColor(r.senHum);
    snprintf(buf, sizeof(buf), "%.0f", r.senHum);
    setReading(humValue_, buf);
    lv_obj_set_style_text_color(humValue_, hum, 0);
    lv_obj_set_style_bg_color(humRail_, hum, 0);
    const float pmValues[] = {r.pm1, r.pm25, r.pm4, r.pm10};
    const float pmGreen[] = {12, 12, 25, 54};
    const float pmYellow[] = {35, 35, 50, 154};
    const float pmOrange[] = {55, 55, 75, 254};
    for (int i = 0; i < 4; i++) {
      snprintf(buf, sizeof(buf), "%.1f", pmValues[i]);
      setReading(pmValue_[i], buf);
      lv_color_t pm = (i == 1 && r.aqiOk) ? aqiColor(r.aqi, r.aqiEvac)
                                          : upperBand(pmValues[i], pmGreen[i], pmYellow[i], pmOrange[i]);
      lv_obj_set_style_text_color(pmValue_[i], pm, 0);
      lv_obj_set_style_bg_color(pmRail_[i], pm, 0);
    }
    snprintf(buf, sizeof(buf), "%.0f", r.voc);
    setReading(vocValue_, buf);
    placeVoc(vocWord_, vocTag_, r.vocQuality);
    lv_color_t vocColor = upperBand(r.voc, 150, 250, 400);
    lv_obj_set_style_text_color(vocValue_, vocColor, 0);
    lv_obj_set_style_text_color(vocWord_, vocColor, 0);
    lv_obj_set_style_bg_color(vocRail_, vocColor, 0);
  } else {
    lv_obj_set_style_bg_color(tempRail_, hex(kMuted), 0);
    lv_obj_set_style_bg_color(humRail_, hex(kMuted), 0);
    lv_obj_set_style_bg_color(vocRail_, hex(kMuted), 0);
    for (int i = 0; i < 4; i++) lv_obj_set_style_bg_color(pmRail_[i], hex(kMuted), 0);
  }

  if (r.co2Ok) {
    char buf[16];
    lv_color_t co2 = upperBand(r.co2, 1200, 2000, 3000);
    snprintf(buf, sizeof(buf), "%.0f", r.co2);
    setReading(co2Value_, buf);
    lv_obj_set_style_text_color(co2Value_, co2, 0);
    lv_obj_set_style_bg_color(co2Rail_, co2, 0);
  } else {
    lv_obj_set_style_bg_color(co2Rail_, hex(kMuted), 0);
  }

  if (r.bmpOk) {
    char buf[16];
    snprintf(buf, sizeof(buf), "%.0f", r.bmpPressureHpa);
    setReading(pressureValue_, buf);
    lv_obj_set_style_text_color(pressureValue_, hex(kText), 0);
    lv_obj_set_style_bg_color(presRail_, hex(kText), 0);
  } else {
    setReading(pressureValue_, "--");
    lv_obj_set_style_text_color(pressureValue_, hex(kMuted), 0);
    lv_obj_set_style_bg_color(presRail_, hex(kMuted), 0);
  }

  // Formaldehyde bands (ppb): ~8 is the long-term guideline, ~81 the WHO 30-minute limit.
  const float gasValues[] = {r.co, r.no2, r.h2, r.ch4, r.ethanol, r.nh3, r.nox, r.hcho};
  const bool gasOk[] = {r.micsOk, r.micsOk, r.micsOk, r.micsOk, r.micsOk, r.micsOk, r.senOk && r.noxOk, r.sfaOk};
  const float g1[] = {15, 0.03f, 0.4f, 2, 0.5f, 0.5f, 150, 8};
  const float g2[] = {30, 0.06f, 1, 10, 1.5f, 1, 250, 30};
  const float g3[] = {36, 0.1f, 2, -1, 3, 2, 400, 81};
  for (int i = 0; i < 8; i++) {
    if (!gasOk[i]) {
      setReading(gasValue_[i], "--");
      lv_obj_set_style_text_color(gasValue_[i], hex(kMuted), 0);
      lv_obj_set_style_bg_color(gasPip_[i], hex(0x2C3544), 0);
      continue;
    }
    char buf[16];
    snprintf(buf, sizeof(buf), (i >= 6) ? "%.1f" : "%.2f", gasValues[i]);
    setReading(gasValue_[i], buf);
    lv_color_t color = upperBand(gasValues[i], g1[i], g2[i], g3[i]);
    lv_obj_set_style_text_color(gasValue_[i], color, 0);
    lv_obj_set_style_bg_color(gasPip_[i], color, 0);
  }

  char uptime[32];
  unsigned long sec = status.uptimeSec;
  unsigned long days = sec / 86400UL;
  unsigned long hours = (sec % 86400UL) / 3600UL;
  unsigned long mins = (sec % 3600UL) / 60UL;
  if (days) snprintf(uptime, sizeof(uptime), "%lud %luh %lum", days, hours, mins);
  else snprintf(uptime, sizeof(uptime), "%luh %lum", hours, mins);

  const char* mics = "missing";
  if (r.micsPresent && r.micsReady) mics = r.micsOk ? "live" : "calibrating";
  else if (r.micsPresent) mics = "warming";

  lv_label_set_text_fmt(devBody_,
                        "Name  %s\nFirmware  " HALO_FW_VERSION
                        "\nWi-Fi  %s\nIP  %s\nMQTT  %s\nUptime  %s\n\n"
                        "%s  %s\nBMP580  %s\nSFA40  %s\nMiCS-4514  %s",
                        status.hostname ? status.hostname : "--", status.wifi ? "connected" : "offline",
                        status.ip ? status.ip : "--",
                        status.mqtt ? "connected" : (status.mqttConfigured ? "waiting" : "not set"), uptime,
                        r.senName[0] ? r.senName : "SEN66", r.senPresent ? "ok" : "missing",
                        r.bmpPresent ? "ok" : "missing", r.sfaPresent ? (r.sfaOk ? "ok" : "warming") : "missing", mics);
  if (biasEdit_ >= 0) showBiasValue();
}

void HaloUi::updateUnitButtons() {
  const uint8_t unit = settings().tempUnit;
  const uint8_t ids[2] = {TEMP_F, TEMP_C};
  for (int i = 0; i < 2; i++) {
    if (unitBtn_[i] == nullptr) continue;
    bool on = unit == ids[i];
    lv_obj_set_style_bg_color(unitBtn_[i], hex(on ? kGood : 0x2C3544), 0);
    lv_obj_set_style_bg_opa(unitBtn_[i], LV_OPA_COVER, 0);
    lv_obj_t* mark = lv_obj_get_child(unitBtn_[i], 0);
    if (mark != nullptr) lv_obj_set_style_text_color(mark, hex(on ? 0x04140C : kText), 0);
  }
}

void HaloUi::setUnit(uint8_t unit) {
  Settings& cfg = settings();
  if (cfg.tempUnit == unit) return;
  cfg.tempUnit = unit;
  cfg.save();
  evlog("UNIT set to %s", unit == TEMP_C ? "C" : "F");
  updateUnitButtons();
  network().publishTelemetry();  // keeps the Home Assistant select in step
}

void HaloUi::onUnitTap(lv_event_t* e) {
  if (touchDragged()) return;
  ui().setUnit((uint8_t)(intptr_t)lv_event_get_user_data(e));
}

void HaloUi::watchTap(lv_obj_t* obj, int id) {
  lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(obj, HaloUi::onTileTap, LV_EVENT_LONG_PRESSED, (void*)(intptr_t)id);
  uint32_t count = lv_obj_get_child_cnt(obj);
  for (uint32_t i = 0; i < count; i++) lv_obj_clear_flag(lv_obj_get_child(obj, i), LV_OBJ_FLAG_CLICKABLE);
}

void HaloUi::onTileTap(lv_event_t* e) {
  if (touchDragged()) return;
  ui().openBias((int)(intptr_t)lv_event_get_user_data(e));
}

void HaloUi::onBiasStep(lv_event_t* e) {
  ui().stepBias((int)(intptr_t)lv_event_get_user_data(e));
}

void HaloUi::onBiasClose(lv_event_t* e) {
  if (lv_event_get_target(e) != lv_event_get_current_target(e)) return;
  ui().closeBias();
}

void HaloUi::closeBias() {
  if (biasEdit_ >= 0) evlog("BIAS close %d", biasEdit_);
  biasEdit_ = -1;
  if (biasShade_ != nullptr) lv_obj_add_flag(biasShade_, LV_OBJ_FLAG_HIDDEN);
}

void HaloUi::showBiasValue() {
  if (biasValue_ == nullptr || biasEdit_ < 0) return;
  const Settings& cfg = settings();
  char buf[24];
  if (biasEdit_ == 0) {
    float shown = cfg.tempUnit == TEMP_F ? cfg.tempBias * 9.0f / 5.0f : cfg.tempBias;
    snprintf(buf, sizeof(buf), "%+.1f %s", shown, unitSuffix(cfg.tempUnit));
  } else if (biasEdit_ == 1) {
    snprintf(buf, sizeof(buf), "%+.0f %%", cfg.humBias);
  } else if (biasEdit_ == 3 || biasEdit_ == 6) {
    snprintf(buf, sizeof(buf), "%+.2f", cfg.gasBias[biasEdit_ - 2]);
  } else {
    snprintf(buf, sizeof(buf), "%+.1f", cfg.gasBias[biasEdit_ - 2]);
  }
  lv_label_set_text(biasValue_, buf);
}

void HaloUi::openBias(int id) {
  if (id < 0 || id > 9) return;
  evlog("BIAS open %d", id);
  biasEdit_ = id;
  biasOpenMs_ = millis();
  if (biasShade_ == nullptr) {
    biasShade_ = lv_obj_create(lv_layer_top());
    lv_obj_set_size(biasShade_, HALO_LCD_W, HALO_LCD_H);
    lv_obj_set_style_bg_color(biasShade_, hex(0x000000), 0);
    lv_obj_set_style_bg_opa(biasShade_, LV_OPA_70, 0);
    lv_obj_set_style_border_width(biasShade_, 0, 0);
    lv_obj_set_style_pad_all(biasShade_, 0, 0);
    lv_obj_clear_flag(biasShade_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(biasShade_, onBiasClose, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* panel = lv_obj_create(biasShade_);
    lv_obj_set_size(panel, 156, 150);
    lv_obj_align(panel, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(panel, hex(kCard), 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_radius(panel, 16, 0);
    lv_obj_set_style_pad_all(panel, 8, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(panel, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    biasTitle_ = text(panel, "BIAS", &lv_font_montserrat_14, kMuted);
    biasValue_ = text(panel, "0", &lv_font_montserrat_28, kText);

    lv_obj_t* row = lv_obj_create(panel);
    lv_obj_set_size(row, 140, 44);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    const char* marks[] = {"-", "+"};
    const int dirs[] = {-1, 1};
    for (int i = 0; i < 2; i++) {
      lv_obj_t* btn = lv_obj_create(row);
      lv_obj_set_size(btn, 60, 40);
      lv_obj_set_style_bg_color(btn, hex(0x2C3544), 0);
      lv_obj_set_style_border_width(btn, 0, 0);
      lv_obj_set_style_radius(btn, 12, 0);
      lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
      lv_obj_t* mark = text(btn, marks[i], &lv_font_montserrat_28, kText);
      lv_obj_center(mark);
      lv_obj_clear_flag(mark, LV_OBJ_FLAG_CLICKABLE);
      lv_obj_add_event_cb(btn, onBiasStep, LV_EVENT_CLICKED, (void*)(intptr_t)dirs[i]);
    }
  }
  const char* titles[] = {"TEMP", "HUMIDITY", "CO", "NO2", "H2", "CH4", "ETHANOL", "NH3", "NOX", "HCHO"};
  lv_label_set_text(biasTitle_, titles[id]);
  showBiasValue();
  lv_obj_clear_flag(biasShade_, LV_OBJ_FLAG_HIDDEN);
  lv_obj_move_foreground(biasShade_);
}

void HaloUi::stepBias(int dir) {
  Settings& cfg = settings();
  if (biasEdit_ == 0) {
    float step = cfg.tempUnit == TEMP_F ? 0.1f * 5.0f / 9.0f : 0.1f;
    cfg.tempBias = clampStep(cfg.tempBias + dir * step, -20.0f, 20.0f);
  } else if (biasEdit_ == 1) {
    cfg.humBias = clampStep(cfg.humBias + dir, -30.0f, 30.0f);
  } else if (biasEdit_ >= 2 && biasEdit_ <= 9) {
    float& bias = cfg.gasBias[biasEdit_ - 2];
    float step = (biasEdit_ == 3 || biasEdit_ == 6) ? 0.01f : 0.1f;
    bias = clampStep(bias + dir * step, -50.0f, 50.0f);
  } else {
    return;
  }
  cfg.save();
  sensors().syncBias();
  network().publishTelemetry();
  showBiasValue();
}

void HaloUi::loop(const UiStatus& status) {
  // A phantom press can long-press a row and open the offset editor, which
  // then blocks swiping. Close an editor that opened during that press.
  if (touchTakeStuck() && biasEdit_ >= 0 && millis() - biasOpenMs_ < 8000) {
    evlog("BIAS closed: opened by a phantom press");
    closeBias();
  }
  int swipe = touchTakeSwipe();
  if (biasEdit_ < 0) {
    if (swipe > 0) nextPage();
    else if (swipe < 0) prevPage();
  }
  if (status.readings == nullptr) return;
  uint32_t now = millis();
  bool readingChanged = status.readings->updatedMs != lastReadingMs_;
  bool unitChanged = status.tempUnit != lastUnit_;
  bool linkChanged = status.wifi != lastWifi_ || status.mqtt != lastMqtt_;
  if (now - lastClockMs_ >= 1000 || linkChanged) {
    refreshClock(status);
    weatherPage_.refresh(status.tempUnit, status.clock24h, status.ip);
    lastClockMs_ = now;
    lastWifi_ = status.wifi;
    lastMqtt_ = status.mqtt;
  }
  if (readingChanged || unitChanged || linkChanged || lastReadingMs_ == 0) {
    refresh(status);
    lastReadingMs_ = status.readings->updatedMs == 0 ? 1 : status.readings->updatedMs;
    lastUnit_ = status.tempUnit;
  }

  const Settings& cfg = settings();
  uint32_t quiet = touchLastActivityMs();
  uint32_t intervalMs = (uint32_t)cfg.pageIntervalS * 1000UL;
  if (!cfg.pageRotation || cfg.pageIntervalS == 0) {
    if (!heldMain_) {
      if (page_ != kAirPage) showPage(kAirPage, "hold-main");
      heldMain_ = true;
    }
  } else {
    heldMain_ = false;
    if ((now - quiet) > intervalMs && (now - lastAutoMs_) > intervalMs) swapDataPages();
  }
  lv_timer_handler();
}
