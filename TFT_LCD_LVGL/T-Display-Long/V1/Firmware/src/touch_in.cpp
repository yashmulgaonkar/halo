#include "touch_in.h"

#include <Arduino.h>
#include <Wire.h>
#include <lvgl.h>

#include "board_pins.h"
#include "event_log.h"

namespace {
// The T-Display-S3-Long ships with one of two touch controllers on the same bus
// (SDA 15, SCL 10, IRQ 11): the AXS15231B at 0x3B on earlier boards, and a
// Hynitron CST3530 at 0x58 on boards made from about mid 2026.
enum class TouchChip : uint8_t { None, Axs, Cst };
TouchChip g_chip = TouchChip::None;
uint8_t g_addr = 0;
constexpr uint8_t kAxsAddr = 0x3B;
constexpr uint8_t kCstAddr = 0x58;
// The CST3530 has a reset line on GPIO2. On AXS boards GPIO2 senses the battery
// voltage instead, so it is only driven after the AXS has failed to answer.
constexpr int kCstResetPin = 2;
int g_cstResX = 0;
int g_cstResY = 0;
uint8_t g_cstRawLogs = 0;
int g_lastX = 0;
int g_lastY = 0;
int g_startX = 0;
int g_startY = 0;
bool g_tracking = false;
int g_swipe = 0;
uint32_t g_lastActivity = 0;
bool g_dragged = false;
int g_runX = 0;
int g_runY = 0;
int g_candX = 0;
int g_candY = 0;
uint8_t g_stable = 0;
volatile bool g_irqSeen = false;
uint32_t g_irqMs = 0;
uint32_t g_contactMs = 0;
uint32_t g_samples = 0;
bool g_heldLogged = false;
TouchStats g_stats;
constexpr int kSwipePx = 36;
constexpr int kStablePx = 24;
constexpr int kJumpPx = 70;
constexpr uint8_t kNeedStable = 3;
constexpr uint32_t kIrqFreshMs = 120;
// A press that does not move for this long is not a finger. A phantom contact
// was seen sitting at one spot for the whole run and, because a held contact
// ignores any jump away from it, it also blocked every real touch.
constexpr uint32_t kStuckMs = 3000;
constexpr int kDeadPx = 30;
constexpr uint32_t kDeadClearMs = 2000;
bool g_dead = false;
bool g_stuckPending = false;
int g_deadX = 0;
int g_deadY = 0;
uint32_t g_deadSeenMs = 0;

bool inDeadZone(int x, int y) {
  int dx = x - g_deadX;
  int dy = y - g_deadY;
  if (dx < 0) dx = -dx;
  if (dy < 0) dy = -dy;
  return dx <= kDeadPx && dy <= kDeadPx;
}

void IRAM_ATTR onTouchIrq() { g_irqSeen = true; }

// The IRQ line pulses low when a new point is ready. It does not stay low for
// the whole press, so a polled level check misses it. A recent pulse, or the
// line being low right now, means the following I2C read is a real contact.
bool contactHint() {
  if (g_irqSeen) {
    g_irqSeen = false;
    g_irqMs = millis();
  }
  if (digitalRead(PIN_TOUCH_IRQ) == LOW) g_irqMs = millis();
  return g_irqMs != 0 && (millis() - g_irqMs) < kIrqFreshMs;
}

bool axsPresent(uint8_t addr) {
  static const uint8_t cmd[11] = {0xB5, 0xAB, 0xA5, 0x5A, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00};
  Wire1.beginTransmission(addr);
  Wire1.write(cmd, sizeof(cmd));
  if (Wire1.endTransmission(false) != 0) return false;
  return Wire1.requestFrom(addr, (uint8_t)8) == 8;
}

// CST3530 registers are 32-bit, sent most significant byte first. These
// commands follow LilyGO's hyn_driver_for_esp32 (cst66xx family).
bool cstCmd(uint32_t reg) {
  Wire1.beginTransmission(kCstAddr);
  for (int shift = 24; shift >= 0; shift -= 8) Wire1.write((uint8_t)(reg >> shift));
  return Wire1.endTransmission() == 0;
}

bool cstRead(uint32_t reg, uint8_t* buf, uint8_t len) {
  if (!cstCmd(reg)) return false;
  if (Wire1.requestFrom(kCstAddr, len) != len) return false;
  for (uint8_t i = 0; i < len; i++) buf[i] = Wire1.read();
  return true;
}

bool cstNormalMode() {
  bool ok = cstCmd(0xD0000400);  // leave low-power I2C mode
  delay(1);
  ok = cstCmd(0xD0000400);
  ok &= cstCmd(0xD0000000);
  ok &= cstCmd(0xD0000C00);
  ok &= cstCmd(0xD0000100);
  return ok;
}

// Reset the chip, then read its info block. A valid block starts with 0xCACA,
// so a device that only acknowledges the address is not taken for a CST3530.
bool cstProbe() {
  pinMode(kCstResetPin, OUTPUT);
  digitalWrite(kCstResetPin, LOW);
  delay(8);
  digitalWrite(kCstResetPin, HIGH);
  delay(50);
  uint8_t info[50];
  for (int attempt = 0; attempt < 5; attempt++) {
    cstNormalMode();
    if (cstRead(0xD0030000, info, sizeof(info)) && info[2] == 0xCA && info[3] == 0xCA) {
      g_cstResX = (info[29] << 8) | info[28];
      g_cstResY = (info[31] << 8) | info[30];
      uint32_t ver = ((uint32_t)info[35] << 24) | ((uint32_t)info[34] << 16) | (info[33] << 8) | info[32];
      cstNormalMode();
      Serial.printf("Touch CST3530 at 0x%02X, %dx%d, fw %08lx\n", kCstAddr, g_cstResX, g_cstResY, (unsigned long)ver);
      evlog("TOUCH chip CST3530 res=%dx%d fw=%08lx", g_cstResX, g_cstResY, (unsigned long)ver);
      return true;
    }
    delay(1);
    cstCmd(0xD0000400);
  }
  pinMode(kCstResetPin, INPUT);  // not a CST board: hand GPIO2 back
  return false;
}

bool readPointCst(int& x, int& y) {
  uint8_t b[29];
  if (!cstRead(0xD0070000, b, 9)) return false;
  uint8_t type = b[2];
  uint8_t fingers = b[3] & 0x0F;
  uint8_t keys = b[3] >> 4;
  uint8_t n = fingers + keys;
  bool ok = n <= 5;
  // Further points follow in a continuation read, and the checksum covers all of them.
  if (ok && n > 1) {
    uint8_t more = (n - 1) * 5;
    ok = Wire1.requestFrom(kCstAddr, more) == more;
    for (uint8_t i = 0; ok && i < more; i++) b[9 + i] = Wire1.read();
  }
  if (ok && n > 0) {
    uint16_t sum = 0x55;
    for (int i = 0; i < n * 5; i++) sum += b[4 + i];
    ok = sum == (uint16_t)(b[0] | (b[1] << 8));
  }
  cstCmd(0xD00002AB);  // acknowledge the report so the chip sends the next one
  if (!ok || type != 0xFF || fingers == 0) return false;
  int at = keys * 5;
  if ((b[at + 8] >> 4) == 0) return false;  // finger lifted
  int rawX = b[at + 4] | ((b[at + 7] & 0x0F) << 8);
  int rawY = b[at + 5] | ((b[at + 7] & 0xF0) << 4);
  // LilyGO's driver uses the chip's coordinates as-is for the 180x640 portrait
  // panel. Scale in case the chip reports a different resolution.
  x = (g_cstResX > 0) ? rawX * HALO_LCD_W / g_cstResX : rawX;
  y = (g_cstResY > 0) ? rawY * HALO_LCD_H / g_cstResY : rawY;
  if (g_cstRawLogs < 8 && !g_tracking && g_stable == 0) {
    g_cstRawLogs++;
    evlog("TOUCH cst raw %d,%d -> %d,%d", rawX, rawY, x, y);
  }
  if (x < 0) x = 0;
  if (y < 0) y = 0;
  if (x >= HALO_LCD_W) x = HALO_LCD_W - 1;
  if (y >= HALO_LCD_H) y = HALO_LCD_H - 1;
  return true;
}

bool readPoint(int& x, int& y) {
  if (g_chip == TouchChip::Cst) return readPointCst(x, y);
  if (g_chip != TouchChip::Axs || g_addr == 0) return false;
  static const uint8_t cmd[11] = {0xB5, 0xAB, 0xA5, 0x5A, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00};
  Wire1.beginTransmission(g_addr);
  Wire1.write(cmd, sizeof(cmd));
  if (Wire1.endTransmission(false) != 0) return false;
  if (Wire1.requestFrom(g_addr, (uint8_t)8) != 8) return false;
  uint8_t d[8];
  for (int i = 0; i < 8; i++) d[i] = Wire1.read();
  if (d[0] != 0 || d[1] == 0 || d[1] > 2) return false;
  // The controller's X runs along the 640px glass and starts at the bottom.
  // Y runs across the 180px width. Swapping only when X is past 180 left the
  // lower part of the glass reporting a point near the top of the screen.
  int rawX = ((d[2] & 0x0F) << 8) | d[3];
  int rawY = ((d[4] & 0x0F) << 8) | d[5];
  x = rawY;
  y = (HALO_LCD_H - 1) - rawX;
  if (x < 0) x = 0;
  if (y < 0) y = 0;
  if (x >= HALO_LCD_W) x = HALO_LCD_W - 1;
  if (y >= HALO_LCD_H) y = HALO_LCD_H - 1;
  return true;
}

void noteSwipe() {
  int dx = g_lastX - g_startX;
  int dy = g_lastY - g_startY;
  int adx = dx < 0 ? -dx : dx;
  int ady = dy < 0 ? -dy : dy;
  if (adx < kSwipePx || adx < ady) return;
  g_swipe = dx < 0 ? 1 : -1;
}

void holdPoint(lv_indev_data_t* data, bool pressed) {
  data->state = pressed ? LV_INDEV_STATE_PR : LV_INDEV_STATE_REL;
  data->point.x = g_lastX;
  data->point.y = g_lastY;
}

void releaseContact() {
  if (g_tracking) {
    int before = g_swipe;
    noteSwipe();
    g_stats.contacts++;
    if (g_swipe != 0 && g_swipe != before) g_stats.swipes++;
    evlog("TOUCH end %lums n=%lu dx=%d dy=%d swipe=%d", (unsigned long)(millis() - g_contactMs), (unsigned long)g_samples,
          g_lastX - g_startX, g_lastY - g_startY, g_swipe);
  } else if (g_stable > 0) {
    g_stats.ghosts++;  // some reads, but never a steady contact
  }
  g_tracking = false;
  g_stable = 0;
  g_heldLogged = false;
}

void readCb(lv_indev_drv_t*, lv_indev_data_t* data) {
  // The ignored spot is forgotten once nothing has been seen inside it for a
  // while, so a real finger there works again after the phantom goes away.
  if (g_dead && millis() - g_deadSeenMs > kDeadClearMs) {
    g_dead = false;
    evlog("TOUCH dead spot %d,%d cleared", g_deadX, g_deadY);
  }
  // Keep reading through a press. The chip only pulses IRQ, and a gap between
  // pulses used to look like a lift before three samples could agree.
  if (!g_tracking && !contactHint()) {
    g_stable = 0;
    holdPoint(data, false);
    return;
  }
  int x = 0;
  int y = 0;
  if (!readPoint(x, y)) {
    releaseContact();
    holdPoint(data, false);
    return;
  }
  if (g_dead && inDeadZone(x, y)) {
    g_deadSeenMs = millis();
    g_tracking = false;
    g_stable = 0;
    holdPoint(data, false);
    return;
  }
  if (!g_tracking) {
    int dx = x - g_candX;
    int dy = y - g_candY;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    // Compare with the previous sample, not the first one. A quick swipe moves
    // well over kStablePx per sample along X, which used to restart the count
    // so the swipe was never tracked. Stray reads still jump in Y or reverse
    // by more than a finger can travel in one sample.
    if (g_stable == 0 || dx > kJumpPx || dy > kStablePx) {
      g_runX = x;
      g_runY = y;
      g_stable = 1;
    } else {
      g_stable++;
    }
    g_candX = x;
    g_candY = y;
    if (g_stable < kNeedStable) {
      holdPoint(data, false);
      return;
    }
    g_tracking = true;
    g_contactMs = millis();
    g_samples = 0;
    g_dragged = false;
    // Measure the swipe from where the finger landed.
    g_startX = g_runX;
    g_startY = g_runY;
  } else {
    int jx = x - g_lastX;
    int jy = y - g_lastY;
    if (jx < 0) jx = -jx;
    if (jy < 0) jy = -jy;
    if (jx > kJumpPx || jy > kJumpPx) {
      holdPoint(data, true);
      return;
    }
  }
  g_lastX = x;
  g_lastY = y;
  g_samples++;
  if (!g_heldLogged && millis() - g_contactMs > 4000) {
    g_heldLogged = true;
    evlog("TOUCH held %lums x=%d y=%d start=%d,%d", (unsigned long)(millis() - g_contactMs), x, y, g_startX, g_startY);
  }
  int dx = x - g_startX;
  int dy = y - g_startY;
  if (dx < 0) dx = -dx;
  if (dy < 0) dy = -dy;
  if (dx > 14 || dy > 14) g_dragged = true;
  if (!g_dragged && millis() - g_contactMs > kStuckMs) {
    g_dead = true;
    g_deadX = x;
    g_deadY = y;
    g_deadSeenMs = millis();
    g_stats.stuck++;
    g_stuckPending = true;
    evlog("TOUCH stuck %lums at %d,%d, ignoring that spot", (unsigned long)(millis() - g_contactMs), x, y);
    g_tracking = false;
    g_stable = 0;
    g_heldLogged = false;
    holdPoint(data, false);
    return;
  }
  g_lastActivity = millis();
  data->state = LV_INDEV_STATE_PR;
  data->point.x = x;
  data->point.y = y;
}
}  // namespace

void touchNoteActivity() { g_lastActivity = millis(); }

int touchTakeSwipe() {
  int swipe = g_swipe;
  g_swipe = 0;
  return swipe;
}

bool touchDragged() { return g_dragged; }

bool touchTakeStuck() {
  bool pending = g_stuckPending;
  g_stuckPending = false;
  return pending;
}

TouchStats touchStats() { return g_stats; }

uint32_t touchLastActivityMs() { return g_lastActivity; }

void touchBegin() {
  Wire1.begin(PIN_TOUCH_SDA, PIN_TOUCH_SCL);
  Wire1.setClock(100000);
  pinMode(PIN_TOUCH_IRQ, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_TOUCH_IRQ), onTouchIrq, FALLING);

  Serial.println("Touch bus scan:");
  for (uint8_t addr = 1; addr < 127; addr++) {
    Wire1.beginTransmission(addr);
    if (Wire1.endTransmission() == 0) Serial.printf("  0x%02X\n", addr);
  }

  // AXS15231B first: it answers at 0x3B, and probing it leaves GPIO2 alone.
  if (axsPresent(kAxsAddr)) {
    g_addr = kAxsAddr;
    g_chip = TouchChip::Axs;
  } else if (cstProbe()) {
    g_addr = kCstAddr;
    g_chip = TouchChip::Cst;
  } else {
    // Older fallback for an AXS at another address. Skip the PMU and the CST3530's
    // addresses: anything that merely acknowledges would otherwise be taken for an
    // AXS and read with the wrong protocol, leaving touch dead.
    for (uint8_t addr = 1; addr < 127; addr++) {
      if (addr == 0x6A || addr == kCstAddr || addr == 0x5A) continue;
      if (axsPresent(addr)) {
        g_addr = addr;
        g_chip = TouchChip::Axs;
        break;
      }
    }
  }
  if (g_chip == TouchChip::Axs) {
    Serial.printf("Touch AXS15231 at 0x%02X\n", g_addr);
    evlog("TOUCH chip AXS15231B at 0x%02X", g_addr);
  } else if (g_chip == TouchChip::None) {
    Serial.println("Touch controller not found");
    evlog("TOUCH no controller found");
  }

  static lv_indev_drv_t indev;
  lv_indev_drv_init(&indev);
  indev.type = LV_INDEV_TYPE_POINTER;
  indev.read_cb = readCb;
  indev.long_press_time = 600;
  lv_indev_drv_register(&indev);
}
