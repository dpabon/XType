#include "App.h"

#include <Arduino.h>
#include <BleKeyboardHost.h>
#include <BoardConfig.h>
#include <SDCardManager.h>
#include <esp_mac.h>
#include <qrcode.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "Console.h"
#include "Keyboard.h"
#include "Net.h"
#include "Share.h"
#include "Version.h"
#include "xcore/Font.h"
#include "xcore/FontData.h"
#include "xcore/KeyLayout.h"
#include "xcore/Rtf.h"
#include "xcore/Util.h"

using xcore::Key;
using xcore::KeyEvent;
namespace ui = xcore::ui;

namespace {

constexpr uint32_t kBleIdleOffMs = 2UL * 60UL * 1000UL;  // turn BLE radio off if no keyboard connects for 2 min
constexpr uint32_t kClockCheckpointMs = 10UL * 60UL * 1000UL;
constexpr uint32_t kAutosaveIdleMs = 2500;   // save this long after the last keystroke
constexpr uint32_t kAutosaveMaxMs = 20000;   // ...or this long into continuous typing
constexpr uint32_t kSaveRetryMs = 15000;
// Largest note. Chosen so a full note still fits, with the reserve below, once
// Wi-Fi has been used: its network stack keeps about 22 KB for good.
constexpr size_t kNoteCapMax = 48 * 1024;
// Free heap the note buffer never eats into (BLE bursts, file I/O, menus).
constexpr size_t kHeapReserve = 20 * 1024;

bool heapAllowsAnotherBlock() { return hw::freeHeap() > kHeapReserve + xcore::TextBuffer::kBlockSize; }
constexpr uint32_t kWifiTimeoutMs = 20000;
// Sharing files turns itself off when no browser has asked for anything for
// this long: the radio is the most power-hungry thing the device does.
constexpr uint32_t kShareIdleMs = 10UL * 60UL * 1000UL;
constexpr uint32_t kWifiSwitchTimeoutMs = 10000;
constexpr uint32_t kPairTimeoutMs = 45000;
constexpr uint32_t kSwitchTimeoutMs = 15000;

const char* const kSizeNames[] = {"XS", "S", "M", "L", "XL", "XXL"};
static_assert(sizeof(kSizeNames) / sizeof(kSizeNames[0]) == xcore::kNumBodySizes, "kSizeNames size mismatch");

bool swapFrontUpDown() {
  const auto o = hw::canvas().orientation();
  return o == xcore::Orientation::Landscape || o == xcore::Orientation::PortraitFlipped;
}

bool swapSideUpDown() {
  const auto o = hw::canvas().orientation();
  return o == xcore::Orientation::PortraitFlipped || o == xcore::Orientation::LandscapeFlipped;
}

bool isUp(const KeyEvent& e) {
  return e.key == Key::Up || e.key == (swapSideUpDown() ? Key::BtnDown : Key::BtnUp) ||
         e.key == (swapFrontUpDown() ? Key::BtnRight : Key::BtnLeft);
}
bool isDown(const KeyEvent& e) {
  return e.key == Key::Down || e.key == (swapSideUpDown() ? Key::BtnUp : Key::BtnDown) ||
         e.key == (swapFrontUpDown() ? Key::BtnLeft : Key::BtnRight);
}
bool isSelect(const KeyEvent& e) {
  return e.key == Key::Enter || e.key == Key::BtnConfirm || e.key == Key::BtnConfirmLong;
}
bool isBack(const KeyEvent& e) {
  return e.key == Key::Escape || e.key == Key::BtnBack || e.key == Key::BtnBackLong;
}
bool isCmdChar(const KeyEvent& e, char lower) {
  if (e.key != Key::Char || !(e.ctrl || e.alt)) return false;
  const char c = (e.ch >= 'A' && e.ch <= 'Z') ? static_cast<char>(e.ch - 'A' + 'a') : e.ch;
  return c == lower;
}

void logHeap(const char* tag) {
  Serial.printf("[heap] %-22s free=%u largest=%u\n", tag, static_cast<unsigned>(hw::freeHeap()),
                static_cast<unsigned>(hw::largestFreeBlock()));
}

std::string bluetoothStatus() {
  if (!BleHid.isRunning()) return "Off";
  if (BleHid.isConnected()) {
    const char* name = BleHid.connectedName();
    if (name && *name) return name;
    const char* addr = BleHid.connectedAddr();
    return (addr && *addr) ? addr : "Connected";
  }
  return BleHid.pairedCount() > 0 ? "Searching..." : "Not paired";
}

ui::ConnState keyboardConnState() {
  if (BleHid.isConnected()) return ui::ConnState::Connected;
  if (BleHid.isRunning() && (BleHid.isConnecting() || BleHid.pairedCount() > 0)) return ui::ConnState::Searching;
  return ui::ConnState::Disconnected;
}

// Back button (or the console's "xt key btn-back") during blocking work.
bool backPressed() {
  KeyEvent ev;
  while (hw::pollButton(ev) || console::poll(ev)) {
    if (ev.key == Key::BtnBack || ev.key == Key::BtnBackLong) return true;
    if (ev.key == Key::BtnPower) {  // refresh works here too
      hw::show(hw::Refresh::Clean);
      hw::parkPanel();
    }
  }
  return false;
}

// Returns +1 for forward (swipe up or left), -1 for backward (swipe down or right).
int swipeDir(const xcore::Canvas& c, const hw::TouchEvent& tev) {
  int sx = 0, sy = 0, ex = 0, ey = 0;
  c.mapTouch(tev.nx, tev.ny, sx, sy);
  c.mapTouch(tev.endNx, tev.endNy, ex, ey);
  const int dx = ex - sx;
  const int dy = ey - sy;
  const int adx = dx < 0 ? -dx : dx;
  const int ady = dy < 0 ? -dy : dy;
  if (ady >= adx) return dy < 0 ? 1 : -1;
  return dx < 0 ? 1 : -1;
}

}  // namespace

// --- Startup ---------------------------------------------------------------------

void App::begin() {
  hw::confirmWake();  // back to sleep, without returning, unless the power button is being held
  hw::registerInputTask();
  const bool sd = hw::begin();
  // The look. true: the plain list UI on both devices (square buttons to tap on
  // the X4 Pro). `!hw::hasTouch()` instead gives the X4 Pro its rounded "Bubble
  // UI" back; the X4 is the list UI either way.
  ui::setPlainUi(true);
  // Undo history: generous where there is memory for it (PSRAM on X4 Pro and
  // X4 v2 ("Classic")), modest on X3 and X4 v1 (USB-C).
#if defined(BOARD_HAS_PSRAM)
  editor_.setUndoLimit(256 * 1024);
#else
  editor_.setUndoLimit(hw::hasTouch() ? 256 * 1024 : 12 * 1024);
#endif
  lastInputMs_ = millis();
  logHeap("after hw::begin");

  if (!sd || !storage::begin()) {
    // Nothing can be saved without the card, so do not let the user start writing.
    hw::canvas().setOrientation(xcore::Orientation::Landscape);
    progress("No SD card", "XType keeps notes on the SD card, and could not open it.\n\nInsert a FAT32-formatted "
                           "card and press any button to restart.",
             hw::Refresh::Clean);
    KeyEvent ev;
    for (;;) {
      if (hw::pollButton(ev)) hw::restart();
      delay(20);
    }
  }

  settings_ = storage::loadSettings();
  hw::canvas().setOrientation(settings_.orientation);
  hw::setFastFrames(hw::defaultFastFrames());
  if (settings_.typingRefresh >= 0) hw::setScanMode(settings_.typingRefresh == 1);
  keyboard::setLayout(xcore::keyLayoutIndex(settings_.keyboardLayout.c_str()));
  xcore::setFontFamily(settings_.fontFamily);
  hw::setFrontlight(settings_.backlightOn, settings_.backlightBrightness, settings_.backlightWarmth);
  editor_.setClockProvider([](bool wantTime, void*) -> std::string {
    const uint32_t now = storage::now();
    if (now == 0) return {};
    return wantTime ? storage::formatTime12(now) : storage::formatDate(now);
  });

  // Keep BLE off at boot on an unpaired X4 Pro (uses touch / OSK); X4 or paired devices start it immediately.
  if (!hw::hasTouch() || keyboard::hasPairedDevices()) {
    if (!keyboard::begin()) Serial.println("[bt] Bluetooth failed to start");
  }
  logHeap("after keyboard::begin");

  if (!settings_.lastNote.empty() && storage::noteExists(settings_.lastNote)) {
    wantEditor_ = openNote(settings_.lastNote, settings_.cursor);
  }
  logHeap("after note open");
}

void App::run() {
  for (;;) {
    if (wantEditor_ && !noteName_.empty()) editNote();
    wantEditor_ = false;
    mainMenu();
  }
}

// --- Event pump --------------------------------------------------------------------

bool App::nextEvent(KeyEvent& ev, uint32_t waitMs, hw::TouchEvent* touchOut) {
  constexpr uint32_t kIdlePowerSaveMs = 3000;
  const uint32_t start = millis();
  for (;;) {
    const uint32_t pollStart = millis();
    keyboard::poll();
    if (millis() - pollStart > 40) {
      Serial.printf("[bt] poll blocked for %u ms\n", static_cast<unsigned>(millis() - pollStart));
    }
    if (keyboard::pop(ev)) {
      hw::setPowerSaving(false);
      wakeBacklight();
      lastInputMs_ = millis();
      if (isCmdChar(ev, 'r')) {
        if (!ev.repeat) hw::show(hw::Refresh::Clean);
        continue;
      }
      return true;
    }
    hw::TouchEvent tev;
    if (hw::pollTouch(tev)) {
      hw::setPowerSaving(false);
      wakeBacklight();
      lastInputMs_ = millis();
      keyboard::cancelRepeat();
      if (hw::hasFrontlight() && !inBacklight_ && (tev.swipe || tev.holdEnd)) {
        xcore::Canvas& c = hw::canvas();
        int sx = 0, sy = 0, ex = 0, ey = 0;
        c.mapTouch(tev.nx, tev.ny, sx, sy);
        c.mapTouch(tev.endNx, tev.endNy, ex, ey);
        const int dx = ex - sx;
        const int dy = ey - sy;
        const int adx = dx < 0 ? -dx : dx;
        if (sy <= ui::statusBarHeight() + 84 && dy >= 40 && dy > adx) {
          backlightOverlay();
          continue;
        }
      }
      if (touchOut) {
        *touchOut = tev;
        ev = KeyEvent{};
        return true;
      }
      if (tev.holdMove || tev.holdEnd) continue;
      ev = KeyEvent{};
      ev.key = tev.longPress ? Key::BtnConfirmLong : Key::BtnConfirm;
      return true;
    }
    if (hw::pollButton(ev) || console::poll(ev)) {
      hw::setPowerSaving(false);
      wakeBacklight();
      lastInputMs_ = millis();
      keyboard::cancelRepeat();
      if (ev.key == Key::BtnLight && hw::hasFrontlight() && !inBacklight_) {
        backlightOverlay();
        continue;
      }
      if (ev.key == Key::BtnPower || isCmdChar(ev, 'r')) {
        // Short press or Cmd/Ctrl+R, on any screen: redraw what is showing with a
        // clean-up refresh. The canvas still holds the current screen.
        if (!ev.repeat) hw::show(hw::Refresh::Clean);
        continue;
      }
      if (ev.key == Key::BtnPowerLong) {
        sleep(true);
        continue;  // sleep was declined; the press itself is not passed on
      }
      return true;
    }
    if (settings_.autoSleepMin > 0 &&
        millis() - lastInputMs_ > static_cast<uint32_t>(settings_.autoSleepMin) * 60UL * 1000UL) {
      sleep(false);
    }
    if (!inBluetoothMenu_ && keyboard::running() && !keyboard::connected()) {
      if (bleDisconnectedSinceMs_ == 0) bleDisconnectedSinceMs_ = millis() ? millis() : 1;
      if (millis() - bleDisconnectedSinceMs_ >= kBleIdleOffMs) {
        if (keyboard::end()) {
          Serial.println("[bt] no keyboard after 2 min: radio off");
          bleDisconnectedSinceMs_ = 0;
        }
      }
    } else {
      bleDisconnectedSinceMs_ = 0;
    }
    if (hw::hasFrontlight() && !inBacklight_ && !backlightAutoOff_ && settings_.backlightOn &&
        settings_.backlightBrightness > 0 && settings_.backlightTimeoutMin > 0 &&
        millis() - lastInputMs_ >= static_cast<uint32_t>(settings_.backlightTimeoutMin) * 60UL * 1000UL) {
      hw::setFrontlight(false, settings_.backlightBrightness, settings_.backlightWarmth);
      backlightAutoOff_ = true;
    }
    if (millis() - start >= waitMs) return false;
    hw::idle();
    if (millis() - lastClockCheckpointMs_ > kClockCheckpointMs) {
      lastClockCheckpointMs_ = millis();
      storage::clockCheckpoint();
    }
    const bool idleMode = millis() - lastInputMs_ >= kIdlePowerSaveMs;
    hw::setPowerSaving(idleMode);
    const uint32_t elapsed = millis() - start;
    const uint32_t rem = elapsed < waitMs ? waitMs - elapsed : 0;
    hw::waitInput(idleMode ? std::min<uint32_t>(30, rem > 0 ? rem : 1) : 5);
  }
}

// --- Shared drawing ------------------------------------------------------------------

void App::drawStatus(const char* left, const char* page, bool kbButton, bool kbActive, bool backArrow,
                     uint8_t styleMask) {
  char notices[64];
  int n = 0;
  notices[0] = '\0';
  auto add = [&](const char* text) {
    n += snprintf(notices + n, sizeof(notices) - n, "%s%s", n ? "   " : "", text);
  };
  if (saveFailed_) add("NOT SAVED");
  if (keyboard::capsLock()) add("CAPS");
  if (!keyboard::connected() && !kbActive) add("No keyboard");
  char battery[8];
  snprintf(battery, sizeof(battery), "%d%%", hw::batteryPercent());
  ui::drawStatusBar(hw::canvas(), left, battery, notices, page, kbButton, kbActive, backArrow, styleMask);
}

void App::wakeBacklight() {
  if (!backlightAutoOff_) return;
  backlightAutoOff_ = false;
  if (hw::hasFrontlight()) {
    hw::setFrontlight(settings_.backlightOn, settings_.backlightBrightness, settings_.backlightWarmth);
  }
}

void App::backlightOverlay() {
  if (!hw::hasFrontlight() || inBacklight_) return;
  wakeBacklight();
  inBacklight_ = true;
  Serial.println("[light] open");
  std::vector<uint8_t> saved;
  if (const uint8_t* fb = hw::frameBuffer()) {
    saved.assign(fb, fb + xcore::Canvas::kBufferBytes);
  }
  xcore::Canvas& c = hw::canvas();
  const bool touch = hw::hasTouch();
  const bool hasWarm = hw::hasFrontlightWarmth();
  ui::BacklightLayout layout;
  bool changed = false;
  bool dirty = true;
  int adjustCount = 0;
  bool wantClean = true;
  ui::BacklightAction pressSlider = ui::BacklightAction::None;
  bool dragging = false;
  bool fingerWasDown = false;
  int pressStartX = 0;
  int pressStartY = 0;
  int lastTouchX = 0;
  int lastTouchY = 0;
  uint32_t dragLastMoveMs = 0;
  uint32_t dragLastRedrawMs = 0;
  int lastDrawnBri = -1;
  int lastDrawnWarm = -1;
  // What the arrow keys act on: 0 on/off, 1 brightness, 2 warmth, 3 Done (as
  // drawBacklightPanel numbers them); marked once a key has been used.
  const int kFocusDone = 3;
  std::vector<int> focusOrder = {0, 1};
  if (hasWarm) focusOrder.push_back(2);
  focusOrder.push_back(kFocusDone);
  const int focusRows = static_cast<int>(focusOrder.size());
  int focusAt = 0;  // index into focusOrder
  int focus = 0;
  bool focusShown = false;

  auto applyLight = [&]() {
    hw::setFrontlight(settings_.backlightOn, settings_.backlightBrightness, settings_.backlightWarmth);
    changed = true;
    dirty = true;
  };
  auto clampPct = [](int v) { return v < 0 ? 0 : (v > 100 ? 100 : v); };
  auto setSlider = [&](ui::BacklightAction slider, int v) {
    const int nv = clampPct(v);
    if (slider == ui::BacklightAction::BrightnessSet) {
      const bool non = nv > 0;
      if (nv == settings_.backlightBrightness && non == settings_.backlightOn) return false;
      settings_.backlightBrightness = nv;
      settings_.backlightOn = non;
      return true;
    }
    if (slider == ui::BacklightAction::WarmthSet) {
      if (nv == settings_.backlightWarmth) return false;
      settings_.backlightWarmth = nv;
      return true;
    }
    return false;
  };
  auto isCloseEvent = [&](const hw::TouchEvent& e) {
    if (e.swipe) {
      int sx = 0, sy = 0, ex = 0, ey = 0;
      c.mapTouch(e.nx, e.ny, sx, sy);
      c.mapTouch(e.endNx, e.endNy, ex, ey);
      const int dx = ex - sx;
      const int dy = sy - ey;
      if (dy >= 40 && dy > (dx < 0 ? -dx : dx)) return true;
      return layout.hitTest(sx, sy).action == ui::BacklightAction::Close;
    }
    if (!e.holdMove && !e.holdEnd) {
      int x = 0, y = 0;
      c.mapTouch(e.nx, e.ny, x, y);
      return layout.hitTest(x, y).action == ui::BacklightAction::Close;
    }
    return false;
  };
  auto drainAndCheckClose = [&]() {
    bool closeNow = false;
    hw::TouchEvent dump;
    while (hw::pollTouch(dump)) {
      if (isCloseEvent(dump)) closeNow = true;
    }
    return closeNow;
  };

  for (;;) {
    if (dirty) {
      if (!saved.empty()) {
        hw::restoreFrameBuffer(saved.data());
      } else {
        c.clear();
      }
      layout = ui::drawBacklightPanel(c, settings_.backlightOn, settings_.backlightBrightness,
                                      settings_.backlightWarmth, hasWarm, focusShown ? focus : -1);
      const bool initialOpen = (lastDrawnBri < 0);
      lastDrawnBri = settings_.backlightOn ? settings_.backlightBrightness : 0;
      lastDrawnWarm = settings_.backlightWarmth;
      if (!initialOpen && ++adjustCount >= 4) wantClean = true;
      const hw::Refresh refreshMode =
          initialOpen ? hw::Refresh::ForcePage : (wantClean ? hw::Refresh::Page : hw::Refresh::Fast);
      hw::show(refreshMode);
      if (wantClean) {
        adjustCount = 0;
        wantClean = false;
      }
      if (dragging) dragLastRedrawMs = millis();
      dirty = false;
    }
    if (touch) {
      float liveNx = 0, liveNy = 0;
      const bool isDown = hw::touchDown(liveNx, liveNy);
      if (isDown) {
        int lx = 0, ly = 0;
        c.mapTouch(liveNx, liveNy, lx, ly);
        lastTouchX = lx;
        lastTouchY = ly;
        lastInputMs_ = millis();
        if (!fingerWasDown) {
          fingerWasDown = true;
          pressStartX = lx;
          pressStartY = ly;
          pressSlider = layout.sliderAt(lx, ly);
          dragging = false;
        } else if (pressSlider != ui::BacklightAction::None) {
          const int dx = lx - pressStartX;
          const int dy = ly - pressStartY;
          const int adx = dx < 0 ? -dx : dx;
          const int ady = dy < 0 ? -dy : dy;
          if (!dragging) {
            if (adx >= 12 && adx >= ady * 2) {
              dragging = true;
              dragLastMoveMs = millis();
              dragLastRedrawMs = millis();
            } else if (pressStartY - ly >= 24 && (pressStartY - ly) > adx) {
              pressSlider = ui::BacklightAction::None;
            }
          }
          if (dragging) {
            const int v = layout.sliderValue(pressSlider, lx, 1);
            if (setSlider(pressSlider, v)) {
              hw::setFrontlight(settings_.backlightOn, settings_.backlightBrightness, settings_.backlightWarmth);
              changed = true;
              dragLastMoveMs = millis();
            }
            const int shownBri = settings_.backlightOn ? settings_.backlightBrightness : 0;
            if ((shownBri != lastDrawnBri || settings_.backlightWarmth != lastDrawnWarm) &&
                (millis() - dragLastMoveMs >= 140 || millis() - dragLastRedrawMs >= 300)) {
              dirty = true;
              continue;
            }
          }
        }
      } else if (fingerWasDown) {
        fingerWasDown = false;
        if (dragging) {
          dragging = false;
          pressSlider = ui::BacklightAction::None;
          if (drainAndCheckClose()) break;
          wantClean = true;
          dirty = true;
          continue;
        } else {
          pressSlider = ui::BacklightAction::None;
          const int upDy = pressStartY - lastTouchY;
          const int upDx = lastTouchX - pressStartX;
          const int upAdx = upDx < 0 ? -upDx : upDx;
          if ((upDy >= 40 && upDy > upAdx) ||
              layout.hitTest(pressStartX, pressStartY).action == ui::BacklightAction::Close) {
            hw::TouchEvent dump;
            while (hw::pollTouch(dump)) {}
            break;
          }
        }
      }
    }
    KeyEvent ev;
    hw::TouchEvent tev;
    if (!nextEvent(ev, touch ? 15 : 100, touch ? &tev : nullptr)) continue;
    if (ev.key == Key::None && touch) {
      if (dragging) continue;
      if (tev.holdMove || tev.holdEnd) continue;
      if (tev.swipe) {
        int sx = 0, sy = 0, ex = 0, ey = 0;
        c.mapTouch(tev.nx, tev.ny, sx, sy);
        c.mapTouch(tev.endNx, tev.endNy, ex, ey);
        const int dx = ex - sx;
        const int dy = sy - ey;  // positive = upward swipe
        if (dy >= 40 && dy > (dx < 0 ? -dx : dx)) break;
        if (layout.hitTest(sx, sy).action == ui::BacklightAction::Close) break;
        const ui::BacklightAction swSlider = layout.sliderAt(sx, sy);
        if (swSlider != ui::BacklightAction::None) {
          setSlider(swSlider, layout.sliderValue(swSlider, ex, 1));
          wantClean = true;
          applyLight();
        }
        continue;
      }
      int tx = 0, ty = 0;
      c.mapTouch(tev.nx, tev.ny, tx, ty);
      const ui::BacklightHit hit = layout.hitTest(tx, ty);
      if (hit.action == ui::BacklightAction::Close) break;
      if (hit.action == ui::BacklightAction::Toggle) {
        settings_.backlightOn = !settings_.backlightOn;
        if (settings_.backlightOn && settings_.backlightBrightness <= 0) settings_.backlightBrightness = 50;
        wantClean = true;
        applyLight();
      } else if (hit.action == ui::BacklightAction::BrightnessDelta) {
        const int base = settings_.backlightOn ? settings_.backlightBrightness : 0;
        setSlider(ui::BacklightAction::BrightnessSet, base + hit.value);
        wantClean = true;
        applyLight();
      } else if (hit.action == ui::BacklightAction::BrightnessSet) {
        setSlider(ui::BacklightAction::BrightnessSet, hit.value);
        wantClean = true;
        applyLight();
      } else if (hit.action == ui::BacklightAction::WarmthDelta) {
        setSlider(ui::BacklightAction::WarmthSet, settings_.backlightWarmth + hit.value);
        wantClean = true;
        applyLight();
      } else if (hit.action == ui::BacklightAction::WarmthSet) {
        setSlider(ui::BacklightAction::WarmthSet, hit.value);
        wantClean = true;
        applyLight();
      }
      continue;
    }
    if (isBack(ev) && !ev.repeat) break;
    auto toggleLight = [&]() {
      settings_.backlightOn = !settings_.backlightOn;
      if (settings_.backlightOn && settings_.backlightBrightness <= 0) settings_.backlightBrightness = 50;
      wantClean = true;
      applyLight();
    };
    const bool up = ev.key == Key::Up || ev.key == Key::BtnUp;
    const bool down = ev.key == Key::Down || ev.key == Key::BtnDown;
    const bool less = ev.key == Key::Left || ev.key == Key::BtnLeft;
    const bool more = ev.key == Key::Right || ev.key == Key::BtnRight;
    if ((isSelect(ev) || (ev.key == Key::Char && ev.ch == ' ')) && !ev.repeat) {
      if (focusShown && focus == kFocusDone) break;
      toggleLight();
    } else if (up || down) {
      // Up and Down move between on/off, brightness, warmth and Done.
      if (focusShown) focusAt = (focusAt + focusRows + (down ? 1 : -1)) % focusRows;
      focus = focusOrder[static_cast<size_t>(focusAt)];
      focusShown = true;
      wantClean = true;
      dirty = true;
    } else if (less || more) {
      // Left and Right change the row that has the focus.
      focusShown = true;
      if (focus == 0) {
        if (settings_.backlightOn != more) {
          toggleLight();
        } else {
          dirty = true;
        }
      } else if (focus == kFocusDone) {
        dirty = true;
      } else if (focus == 1) {
        const int base = settings_.backlightOn ? settings_.backlightBrightness : 0;
        settings_.backlightBrightness = clampPct(base + (more ? 10 : -10));
        settings_.backlightOn = settings_.backlightBrightness > 0;
        wantClean = true;
        applyLight();
      } else {
        settings_.backlightWarmth = clampPct(settings_.backlightWarmth + (more ? 10 : -10));
        wantClean = true;
        applyLight();
      }
    }
  }

  if (touch) {
    hw::TouchEvent dump;
    while (hw::pollTouch(dump)) {}
  }
  inBacklight_ = false;
  if (changed) storage::saveSettings(settings_);
  Serial.println("[light] close");
  if (!saved.empty()) {
    hw::restoreFrameBuffer(saved.data());
    hw::show(hw::Refresh::ForcePage);
  }
}

bool App::confirmAction(const std::string& title, const char* actionLabel, const char* note,
                        const std::string& body) {
  ui::Menu confirm;
  confirm.title = title;
  confirm.body = body;
  confirm.add("Cancel");
  confirm.add(actionLabel);
  return runMenu(confirm, "Select", note) == 1;
}

void App::progress(const char* title, const char* body, hw::Refresh mode) {
  xcore::Canvas& c = hw::canvas();
  c.clear();
  drawStatus("XType");
  ui::drawMessage(c, title, body);
  hw::show(mode);
  // Long work follows, in which idle() does not run: leave the panel powered down.
  hw::parkPanel();
}

void App::message(const char* title, const char* body) {
  xcore::Canvas& c = hw::canvas();
  c.clear();
  drawStatus("XType");
  ui::drawMessage(c, title, body);
  ui::drawHintBar(c, "Press any key to continue");
  hw::show(hw::Refresh::Clean);
  KeyEvent ev;
  for (;;) {
    // A key still held from before (auto-repeat) must not dismiss the message.
    if (nextEvent(ev, 200) && !ev.repeat) return;
  }
}

void App::drawControls(const char* back, const char* ok, bool upDown, const char* note) {
  xcore::Canvas& c = hw::canvas();
  const bool touch = hw::hasTouch();
  if (!touch) {
    const bool swap = swapFrontUpDown();
    const ui::ButtonIcon icons[4] = {
        (back && *back) ? ui::ButtonIcon::Back : ui::ButtonIcon::None,
        (ok && *ok) ? ui::ButtonIcon::Confirm : ui::ButtonIcon::None,
        upDown ? (swap ? ui::ButtonIcon::Down : ui::ButtonIcon::Up) : ui::ButtonIcon::None,
        upDown ? (swap ? ui::ButtonIcon::Up : ui::ButtonIcon::Down) : ui::ButtonIcon::None,
    };
    ui::drawButtonBar(c, icons);
  }
  if (note && *note) {
    const xcore::Font& f = ui::smallFont();
    const ui::TextArea area = ui::controlArea(c, !touch);
    const int y = touch
                      ? c.height() - f.lineHeight - 8 + f.ascent
                      : (c.orientation() == xcore::Orientation::Portrait
                             ? c.height() - ui::hintBarHeight() - f.lineHeight - 4 + f.ascent
                             : c.height() - ui::hintBarHeight() + 6 + f.ascent);
    c.drawTextEllipsis(f, area.x, y, note, area.width);
  }
}

int App::runMenu(ui::Menu& menu, const char* okLabel, const char* note, const std::function<bool(ui::Menu&)>& onIdle,
                 bool* longBackOut, hw::Refresh initialMode) {
  if (longBackOut) *longBackOut = false;
  xcore::Canvas& c = hw::canvas();
  const bool touch = hw::hasTouch();
  const bool showBack = menu.allowBack && menu.title != "XType";
  bool dirty = true;
  hw::Refresh mode = initialMode;
  bool wasConnected = keyboard::connected();
  uint32_t lastIdle = millis();
  ui::MenuLayout layout;
  int shownPage = -1;  // the page of a long list last put on the screen
  for (;;) {
    if (keyboard::connected() != wasConnected) {
      wasConnected = keyboard::connected();
      dirty = true;  // the notice in the bar: a change in place, so a quick update
    }
    if (dirty) {
      c.clear();
      // With buttons the menu draws its own title; with touch it goes in the bar.
      drawStatus(ui::plainUi() || menu.title.empty() ? "XType" : menu.title.c_str());
      layout = menu.draw(c, !touch, showBack);
      drawControls("Back", okLabel, true, note);
      // Moving along the rows is a quick update. Arriving on another page of a
      // long list changes the whole screen: that gets the whole-screen update
      // without the flash, as a page turn in a note does.
      if (shownPage >= 0 && layout.page != shownPage && mode != hw::Refresh::Clean) mode = hw::Refresh::ForcePage;
      shownPage = layout.page;
      hw::show(mode);
      mode = hw::Refresh::Fast;
      dirty = false;
    }
    KeyEvent ev;
    hw::TouchEvent tev;
    uint32_t wait = 100;
    while (nextEvent(ev, wait, touch ? &tev : nullptr)) {
      wait = 0;  // take everything pending, then redraw once
      if (ev.key == Key::None && touch) {
        if (tev.holdMove || tev.holdEnd) continue;
        if (tev.swipe) {
          if (layout.pages > 1) {
            menu.selected = swipeDir(c, tev) > 0 ? layout.nextPageIndex : layout.prevPageIndex;
            menu.backFocused = false;
            mode = hw::Refresh::ForcePage;
            dirty = true;
          }
          continue;
        }
        int tx = 0, ty = 0;
        c.mapTouch(tev.nx, tev.ny, tx, ty);
        if (showBack && layout.backW > 0 && tx >= layout.backX - 8 && tx < layout.backX + layout.backW + 12 &&
            ty >= layout.backY - 8 && ty < layout.backY + layout.backH + 12) {
          return -1;
        }
        const int hit = layout.hitTestRow(tx, ty);
        if (hit >= 0) {
          menu.selected = hit;
          return hit;
        }
        const int pageDir = layout.pageNav.hitTest(tx, ty);
        if (pageDir != 0 && layout.pages > 1) {
          menu.selected = pageDir > 0 ? layout.nextPageIndex : layout.prevPageIndex;
          menu.backFocused = false;
          mode = hw::Refresh::ForcePage;
          dirty = true;
          continue;
        }
        continue;
      }
      // Up and Down go round the rows and, where there is one, the Back button
      // (above the first row). Right opens or steps the row, like Enter; Left
      // goes back.
      const int count = static_cast<int>(menu.items.size());
      if (isUp(ev) || isDown(ev)) {
        const bool up = isUp(ev);
        if (menu.backFocused) {
          menu.backFocused = false;
          if (count > 0) menu.selected = up ? count - 1 : 0;
        } else if (showBack && (count == 0 || menu.selected == (up ? 0 : count - 1))) {
          menu.backFocused = true;
        } else if (up) {
          menu.moveUp();
        } else {
          menu.moveDown();
        }
        dirty = true;
      } else if ((isSelect(ev) || ev.key == Key::Right) && !ev.repeat) {
        if (menu.backFocused) {
          if (ev.key != Key::Right) return -1;
        } else if (count > 0) {
          return menu.selected;
        }
      } else if ((isBack(ev) || ev.key == Key::Left) && !ev.repeat) {
        if (longBackOut) *longBackOut = (ev.key == Key::BtnBackLong);
        return -1;
      } else if (isCmdChar(ev, 'o') && !ev.repeat) {
        rotateOrientation();
        for (auto& item : menu.items) {
          if (item.label == "Orientation") item.value = xcore::orientationName(settings_.orientation);
        }
        mode = hw::Refresh::Clean;
        dirty = true;
      }
    }
    constexpr uint32_t kIdlePollMs = 400;
    if (onIdle && millis() - lastIdle >= kIdlePollMs) {
      lastIdle = millis();
      if (onIdle(menu)) dirty = true;  // rows or values changed in place: a quick update
    }
  }
}

bool App::textEntry(const char* title, const char* prompt, ui::TextField& field, const char* okLabel) {
  xcore::Canvas& c = hw::canvas();
  const bool touch = hw::hasTouch();
  bool oskOpen = touch && !keyboard::connected();
  ui::TouchKeyboard osk;
  bool dirty = true;
  hw::Refresh mode = hw::Refresh::Clean;
  bool wasConnected = keyboard::connected();
  ui::TextEntryLayout layout;
  ui::TextEntryActionsLayout actions;

  for (;;) {
    if (keyboard::connected() != wasConnected) {
      wasConnected = keyboard::connected();
      dirty = true;
    }
    if (dirty) {
      c.clear();
      drawStatus(title && *title ? title : "XType");
      layout = ui::drawTextEntry(c, nullptr, prompt, field, nullptr, !touch);
      if (touch) {
        const int actY = layout.actionsY + 4;
        if (!oskOpen || actY + 56 <= osk.top(c)) {
          actions = ui::drawTextEntryActions(c, actY, okLabel, oskOpen, !touch);
        } else {
          actions = {};
        }
        if (oskOpen) osk.draw(c);
      } else {
        drawControls("Cancel", okLabel, false, nullptr);
      }
      hw::show(mode);
      mode = hw::Refresh::Fast;
      dirty = false;
    }
    KeyEvent ev;
    hw::TouchEvent tev;
    uint32_t wait = 100;
    while (nextEvent(ev, wait, touch ? &tev : nullptr)) {
      wait = 0;
      if (ev.key == Key::None && touch) {
        if (tev.holdMove || tev.holdEnd || tev.swipe) continue;
        int tx = 0, ty = 0;
        c.mapTouch(tev.nx, tev.ny, tx, ty);
        if (oskOpen && ty >= osk.top(c)) {
          const ui::OskResult res = osk.hitTest(c, tx, ty);
          if (res.action == ui::OskAction::Char) {
            dirty = field.insert(res.ch) || dirty;
          } else if (res.action == ui::OskAction::Backspace) {
            dirty = field.backspace() || dirty;
          } else if (res.action == ui::OskAction::Enter) {
            return true;
          } else if (res.action == ui::OskAction::Tab) {
            dirty = field.insert(' ') || dirty;
          } else if (res.action == ui::OskAction::StateChanged) {
            mode = hw::Refresh::Page;
            dirty = true;
          }
          continue;
        }
        const ui::TextEntryAction hit = actions.hitTest(tx, ty);
        if (hit == ui::TextEntryAction::Cancel) return false;
        if (hit == ui::TextEntryAction::Confirm) return true;
        if (hit == ui::TextEntryAction::Keyboard) {
          oskOpen = !oskOpen;
          mode = hw::Refresh::Page;
          dirty = true;
          continue;
        }
        if (!oskOpen && tx >= layout.boxX && tx < layout.boxX + layout.boxW && ty >= layout.boxY &&
            ty < layout.boxY + layout.boxH) {
          oskOpen = true;
          mode = hw::Refresh::Page;
          dirty = true;
        }
        continue;
      }
      if (ev.key == Key::Char && !ev.ctrl && !ev.alt) {
        if (ev.ch) {
          dirty = field.insert(ev.ch) || dirty;
        } else if (!field.masked) {
          // Names are kept in plain letters: an accented letter is written
          // without its accent ("e" for "é"). A password takes none.
          char plain[2];
          const size_t n = xcore::asciiFold(ev.cp, plain);
          for (size_t k = 0; k < n; ++k) dirty = field.insert(plain[k]) || dirty;
        }
      } else if (ev.key == Key::Backspace) {
        dirty = field.backspace() || dirty;
      } else if (isSelect(ev) && !ev.repeat) {
        return true;
      } else if (isBack(ev) && !ev.repeat) {
        return false;
      } else if (isCmdChar(ev, 'o') && !ev.repeat) {
        rotateOrientation();
        mode = hw::Refresh::Clean;
        dirty = true;
      }
    }
  }
}

// --- Notes -------------------------------------------------------------------------

// Where the note's text goes. With the top bar hidden the text starts near the
// top of the screen instead of under the bar.
ui::TextArea App::noteArea() const {
  ui::TextArea area = ui::noteTextArea(hw::canvas(), hw::hasTouch());
  if (barHidden_) {
    constexpr int kTop = 10;
    area.height += area.y - kTop;
    area.y = kTop;
  }
  return area;
}

void App::applyLayout(bool viewOnly) {
  xcore::Canvas& c = hw::canvas();
  c.setOrientation(settings_.orientation);
  xcore::setFontFamily(settings_.fontFamily);
  const xcore::Font& font = xcore::face(xcore::Face::Regular, settings_.fontSize);
  ui::TextArea area = noteArea();
  if (hw::hasTouch() && oskVisible_) {
    const int avail = osk_.top(c) - area.y - 4;
    area.height = avail > font.lineHeight ? avail : font.lineHeight;
  }
  if (selBarVisible_) {
    const int avail = area.height - ui::selectionBarHeight(c, !hw::hasTouch());
    area.height = avail > font.lineHeight ? avail : font.lineHeight;
  }
  const int lineH = font.lineHeight + font.px / 8;
  const int rows = area.height / lineH;
  if (viewOnly) {
    editor_.resizeView(rows < 1 ? 1 : rows, area.height);
    return;
  }
  if (rawMarkdownView()) {
    editor_.setLayout(&font, area.width, rows < 1 ? 1 : rows);
  } else {
    editor_.setLiveLayout(settings_.fontSize, area.width, area.height);
  }
}

bool App::toggleMarkdownView() {
  if (!noteIsMarkdown_) return false;
  const size_t oldCursor = editor_.cursor();
  const bool wasUnsaved = buf_.revision() != savedRevision_;
  if (!settings_.markdownRaw) {
    if (!xcore::exportMarkdown(buf_)) return false;
    settings_.markdownRaw = true;
  } else {
    xcore::importMarkdown(buf_);
    settings_.markdownRaw = false;
  }
  if (!wasUnsaved) savedRevision_ = buf_.revision();
  storage::saveSettings(settings_);
  editor_.clearUndo();
  applyLayout();
  editor_.reset(oldCursor < buf_.size() ? oldCursor : buf_.size());
  return true;
}

void App::rotateOrientation() {
  settings_.orientation =
      static_cast<xcore::Orientation>((static_cast<int>(settings_.orientation) + 1) % xcore::kOrientationCount);
  hw::canvas().setOrientation(settings_.orientation);
  storage::saveSettings(settings_);
}

bool App::openNote(const std::string& name, uint32_t cursor) {
  if (buf_.capacity() == 0) {
    buf_.allocate(kNoteCapMax);
    buf_.setGrowGuard(heapAllowsAnotherBlock);
  }
  noteIsMarkdown_ = storage::noteIsMarkdown(name);
  const storage::LoadResult r = storage::loadNote(name, buf_, rawMarkdownView());
  if (r != storage::LoadResult::Ok) {
    char body[200];
    if (r == storage::LoadResult::TooLarge) {
      snprintf(body, sizeof(body), "\"%s\" is larger than this device can hold in memory (about %u KB). Split it into "
                                   "smaller notes on a computer.",
               name.c_str(), static_cast<unsigned>(buf_.capacity() / 1024));
    } else {
      snprintf(body, sizeof(body), "\"%s\" could not be read from the SD card.", name.c_str());
    }
    buf_.release();
    noteName_.clear();
    noteIsMarkdown_ = false;
    message("Could not open note", body);
    return false;
  }
  noteName_ = name;
  savedRevision_ = buf_.revision();
  dirtySinceMs_ = 0;
  saveFailed_ = false;
  applyLayout();
  editor_.reset(cursor);
  const bool wasMostRecent = !settings_.recent.empty() && settings_.recent.front() == name;
  noteRecent(name);
  if (settings_.lastNote != name || settings_.cursor != cursor || !wasMostRecent) {
    settings_.lastNote = name;
    settings_.cursor = static_cast<uint32_t>(editor_.cursor());
    storage::saveSettings(settings_);
  }
  return true;
}

void App::closeNote() {
  noteName_.clear();
  noteIsMarkdown_ = false;
  buf_.release();
  dirtySinceMs_ = 0;
}

bool App::saveNow() {
  if (noteName_.empty() || buf_.revision() == savedRevision_) return true;
  lastSaveAttemptMs_ = millis();
  if (storage::saveNote(noteName_, buf_)) {
    savedRevision_ = buf_.revision();
    dirtySinceMs_ = 0;
    saveFailed_ = false;
    infoPending_ = true;
    pendingWords_ = static_cast<uint32_t>(editor_.wordCount());
    pendingSavedAt_ = storage::now();
    return true;
  }
  if (!saveFailed_) {
    saveFailed_ = true;  // set first: message() can re-enter saveNow() through sleep()
    message("Could not save", "Writing to the SD card failed, so your latest changes are only in memory. Check that the "
                              "card is seated and not full. XType will keep retrying; the status bar shows NOT SAVED "
                              "until it succeeds.");
  }
  return false;
}

bool App::closeNoteSafely() {
  if (noteName_.empty()) return true;
  if (!saveNow()) return false;
  rememberPosition();
  closeNote();
  return true;
}

void App::autosave() {
  if (noteName_.empty()) return;
  if (buf_.revision() == savedRevision_) {
    dirtySinceMs_ = 0;
    return;
  }
  const uint32_t now = millis();
  if (dirtySinceMs_ == 0) dirtySinceMs_ = now ? now : 1;
  if (saveFailed_ && now - lastSaveAttemptMs_ < kSaveRetryMs) return;
  if (now - lastEditMs_ >= kAutosaveIdleMs || now - dirtySinceMs_ >= kAutosaveMaxMs) saveNow();
}

void App::rememberPosition() {
  if (noteName_.empty()) return;
  if (infoPending_) {
    storage::recordSaved(noteName_, pendingWords_, pendingSavedAt_);
    infoPending_ = false;
  }
  const auto cursor = static_cast<uint32_t>(editor_.cursor());
  if (settings_.lastNote == noteName_ && settings_.cursor == cursor) return;
  settings_.lastNote = noteName_;
  settings_.cursor = cursor;
  storage::saveSettings(settings_);
}

void App::suspendNote() {
  suspendedName_.clear();
  if (noteName_.empty()) return;
  const std::string name = noteName_;
  const auto cursor = static_cast<uint32_t>(editor_.cursor());
  // Unsaved text must never be thrown away to make room: if the save fails the
  // note stays open and the caller runs with less memory instead.
  if (!closeNoteSafely()) return;
  suspendedName_ = name;
  suspendedCursor_ = cursor;
}

void App::resumeNote() {
  if (suspendedName_.empty()) return;
  const std::string name = suspendedName_;
  suspendedName_.clear();
  openNote(name, suspendedCursor_);
}

// --- Editor ------------------------------------------------------------------------

void App::editNote() {
  hw::drainBackButtons();
  xcore::Canvas& c = hw::canvas();
  selBarVisible_ = false;
  applyLayout();
  bool dirty = true;
  bool firstDraw = true;
  bool forcePage = false;
  bool wasConnected = keyboard::connected();
  bool wasCaps = keyboard::capsLock();
  bool wasFailed = saveFailed_;
  bool fullWarned = false;
  bool forceClean = true;
  bool relaid = false;  // the page was laid out again in place (type size, the bar hidden or shown)
  const bool touch = hw::hasTouch();
  const int topBarH = touch ? ui::kNoteBarH : ui::statusBarHeight();
  int tapCount = 0;
  uint32_t lastTapMs = 0;
  int lastTapX = 0;
  int lastTapY = 0;
  bool holdSelectingText = false;
  bool fingerWasDown = false;
  bool doubleTapDragActive = false;
  bool doubleTapDragged = false;
  uint32_t doubleTapDownMs = 0;
  uint32_t doubleTapLastUpdateMs = 0;
  int doubleTapStartX = 0, doubleTapStartY = 0;
  int doubleTapLastX = 0, doubleTapLastY = 0;
  int doubleTapSentX = 0, doubleTapSentY = 0;
  ui::NoteBarLayout noteBar;
  // Cmd/Ctrl+F hides the bar at the top (name, page, battery) and the text moves
  // up into its room. The same keys, a touch on the screen, or coming back into
  // the note show it again.
  if (barHidden_) {
    barHidden_ = false;
    applyLayout();
  }
  caretPeek_ = false;
  ui::SelectionMenuLayout selLayout;
  bool selMenuVisible = false;
  bool pasteFloatVisible = false;
  bool lastDrawnHasSel = false;
  size_t lastDrawnSelS = 0;
  size_t lastDrawnSelE = 0;
  constexpr uint32_t kMultiTapMs = 650;
  constexpr int kMultiTapRadiusPx = 48;
  auto warnNoteFull = [&]() {
    if (fullWarned) return;
    fullWarned = true;
    saveNow();
    char body[160];
    snprintf(body, sizeof(body),
             "This note has reached the size the device can hold in memory (%u KB so far). "
             "Start a new note to keep writing.",
             static_cast<unsigned>(buf_.size() / 1024));
    message("Note is full", body);
    forceClean = true;
  };
  for (;;) {
    bool leave = false;
    bool settings = false;
    bool kbSetup = false;
    if (!firstDraw && touch) {
      float liveNx = 0, liveNy = 0;
      const bool isDown = hw::touchDown(liveNx, liveNy);
      if (isDown) {
        int lx = 0, ly = 0;
        c.mapTouch(liveNx, liveNy, lx, ly);
        if (!fingerWasDown) {
          fingerWasDown = true;
          const bool inText =
              ly >= topBarH && (!oskVisible_ || ly < osk_.top(c)) && !selLayout.contains(lx, ly);
          if (inText && tapCount == 1 && (millis() - lastTapMs <= kMultiTapMs)) {
            const int dx = lx - lastTapX;
            const int dy = ly - lastTapY;
            if (dx * dx + dy * dy <= kMultiTapRadiusPx * kMultiTapRadiusPx) {
              doubleTapDragActive = true;
              doubleTapDragged = false;
              doubleTapDownMs = doubleTapLastUpdateMs = millis();
              doubleTapStartX = doubleTapLastX = doubleTapSentX = lx;
              doubleTapStartY = doubleTapLastY = doubleTapSentY = ly;
              holdSelectingText = false;
              lastInputMs_ = millis();
              const ui::TextArea area = noteArea();
              if (editor_.beginHoldSelect(lastTapX - area.x, lastTapY - area.y)) dirty = true;
            }
          }
        } else if (doubleTapDragActive) {
          lastInputMs_ = millis();
          doubleTapLastX = lx;
          doubleTapLastY = ly;
          const int sdx = lx - doubleTapStartX;
          const int sdy = ly - doubleTapStartY;
          if (!doubleTapDragged && sdx * sdx + sdy * sdy >= 12 * 12) doubleTapDragged = true;
          if (doubleTapDragged) {
            const int mdx = lx - doubleTapSentX;
            const int mdy = ly - doubleTapSentY;
            if (mdx * mdx + mdy * mdy >= 10 * 10 && millis() - doubleTapLastUpdateMs >= 160) {
              doubleTapSentX = lx;
              doubleTapSentY = ly;
              doubleTapLastUpdateMs = millis();
              const ui::TextArea area = noteArea();
              if (editor_.updateHoldSelect(lx - area.x, ly - area.y)) dirty = true;
            }
          }
        }
      } else if (fingerWasDown) {
        fingerWasDown = false;
        if (doubleTapDragActive) {
          const uint32_t heldMs = millis() - doubleTapDownMs;
          doubleTapDragActive = false;
          hw::TouchEvent dump;
          while (hw::pollTouch(dump)) {
            if (dump.swipe || dump.holdMove || dump.holdEnd) {
              int ex = 0, ey = 0;
              c.mapTouch(dump.endNx, dump.endNy, ex, ey);
              const int sdx = ex - doubleTapStartX;
              const int sdy = ey - doubleTapStartY;
              if (sdx * sdx + sdy * sdy >= 12 * 12) {
                doubleTapLastX = ex;
                doubleTapLastY = ey;
                doubleTapDragged = true;
              }
            }
          }
          if (doubleTapDragged) {
            const ui::TextArea area = noteArea();
            if (editor_.updateHoldSelect(doubleTapLastX - area.x, doubleTapLastY - area.y)) dirty = true;
            tapCount = 0;
          } else {
            // Word was already highlighted on touch-down; keep tapCount = 2 for quick lifts so 3x/4x tap still chain.
            if (heldMs <= kMultiTapMs) {
              tapCount = 2;
              lastTapMs = millis();
            } else {
              tapCount = 0;
            }
          }
          if (editor_.hasSelection() || lastDrawnHasSel) {
            forcePage = true;
            dirty = true;
          }
          doubleTapDragged = false;
        }
      }
    }
    KeyEvent ev;
    hw::TouchEvent tev;
    uint32_t wait = dirty ? 0 : ((doubleTapDragActive || (touch && tapCount == 1)) ? 15 : 40);
    // Apply everything that is pending before drawing: one refresh then covers
    // a whole burst of typing.
    while (!firstDraw && !leave && !settings && !kbSetup &&
           nextEvent(ev, wait, touch ? &tev : nullptr)) {
      wait = 0;
      bool edited = false;
      bool full = false;
      if (ev.key == Key::None && touch) {
        if (barHidden_) {
          // Any touch brings the bar back, and does nothing else.
          if (!tev.holdMove) {
            barHidden_ = false;
            applyLayout(true);
            relaid = true;
            dirty = true;
          }
          tapCount = 0;
          holdSelectingText = false;
          doubleTapDragActive = false;
          continue;
        }
        if (doubleTapDragActive) continue;
        if (tev.holdMove || tev.holdEnd) {
          if (holdSelectingText) {
            int ex = 0, ey = 0;
            c.mapTouch(tev.endNx, tev.endNy, ex, ey);
            const ui::TextArea area = noteArea();
            if (editor_.updateHoldSelect(ex - area.x, ey - area.y)) dirty = true;
          }
          if (tev.holdEnd) {
            holdSelectingText = false;
            if (editor_.hasSelection() || lastDrawnHasSel) {
              forcePage = true;
              dirty = true;
            }
          }
          continue;
        }
        if (tev.swipe) {
          int sx = 0, sy = 0;
          c.mapTouch(tev.nx, tev.ny, sx, sy);
          if (sx >= 0 && sy >= topBarH && (!oskVisible_ || sy < osk_.top(c)) &&
              !selLayout.contains(sx, sy) && tapCount == 1 && (tev.atMs - lastTapMs <= kMultiTapMs)) {
            const int dx = sx - lastTapX;
            const int dy = sy - lastTapY;
            if (dx * dx + dy * dy <= kMultiTapRadiusPx * kMultiTapRadiusPx) {
              int ex = 0, ey = 0;
              c.mapTouch(tev.endNx, tev.endNy, ex, ey);
              const ui::TextArea area = noteArea();
              editor_.beginHoldSelect(lastTapX - area.x, lastTapY - area.y);
              editor_.updateHoldSelect(ex - area.x, ey - area.y);
              tapCount = 0;
              holdSelectingText = false;
              forcePage = true;
              dirty = true;
              continue;
            }
          }
          tapCount = 0;
          holdSelectingText = false;
          if ((oskVisible_ && sy >= osk_.top(c)) || selLayout.contains(sx, sy)) continue;
          if (caretHidden_) caretPeek_ = true;
          if (swipeDir(c, tev) > 0) {
            editor_.pageDown();
          } else {
            editor_.pageUp();
          }
          forcePage = true;
          dirty = true;
          continue;
        }
        int tx = 0, ty = 0;
        c.mapTouch(tev.nx, tev.ny, tx, ty);
        const ui::NoteBarAction barHit = noteBar.hitTest(tx, ty);
        if (barHit != ui::NoteBarAction::None) {
          tapCount = 0;
          holdSelectingText = false;
          switch (barHit) {
            case ui::NoteBarAction::Keyboard:
              oskVisible_ = !oskVisible_;
              applyLayout();
              forcePage = true;
              dirty = true;
              break;
            case ui::NoteBarAction::PageUp:
              if (caretHidden_) caretPeek_ = true;
              editor_.pageUp();
              forcePage = true;
              dirty = true;
              break;
            case ui::NoteBarAction::PageDown:
              if (caretHidden_) caretPeek_ = true;
              editor_.pageDown();
              forcePage = true;
              dirty = true;
              break;
            case ui::NoteBarAction::KeyboardSetup:
              kbSetup = true;
              break;
            case ui::NoteBarAction::None:
              break;
          }
        } else if (oskVisible_ && ty >= osk_.top(c)) {
          tapCount = 0;
          holdSelectingText = false;
          const ui::OskResult res = osk_.hitTest(c, tx, ty);
          switch (res.action) {
            case ui::OskAction::Char:
              caretPeek_ = false;
              edited = editor_.type(&res.ch, 1);
              full = !edited;
              break;
            case ui::OskAction::Enter:
              caretPeek_ = false;
              edited = editor_.type("\n", 1);
              full = !edited;
              break;
            case ui::OskAction::Backspace:
              caretPeek_ = false;
              edited = editor_.backspace();
              break;
            case ui::OskAction::Tab:
              caretPeek_ = false;
              edited = editor_.insert("    ", 4);
              full = !edited;
              break;
            case ui::OskAction::Left:
              if (caretHidden_) caretPeek_ = true;
              editor_.left();
              break;
            case ui::OskAction::Right:
              if (caretHidden_) caretPeek_ = true;
              editor_.right();
              break;
            case ui::OskAction::StateChanged:
              forcePage = true;
              break;
            case ui::OskAction::None:
              break;
          }
          if (edited) lastEditMs_ = millis();
          if (full) warnNoteFull();
          dirty = true;
        } else if (selLayout.contains(tx, ty)) {
          tapCount = 0;
          holdSelectingText = false;
          switch (selLayout.hitTest(tx, ty)) {
            case ui::SelectionAction::Bold:
              edited = editor_.toggleStyle(xcore::rt::kBold);
              break;
            case ui::SelectionAction::Italic:
              edited = editor_.toggleStyle(xcore::rt::kItalic);
              break;
            case ui::SelectionAction::Underline:
              edited = editor_.toggleStyle(xcore::rt::kUnderline);
              break;
            case ui::SelectionAction::Heading1:
              edited = editor_.toggleHeading(1);
              break;
            case ui::SelectionAction::Heading2:
              edited = editor_.toggleHeading(2);
              break;
            case ui::SelectionAction::Heading3:
              edited = editor_.toggleHeading(3);
              break;
            case ui::SelectionAction::Copy:
              if (editor_.hasSelection()) {
                clipboard_ = editor_.selectedText();
                forcePage = true;
                dirty = true;
              }
              break;
            case ui::SelectionAction::Cut:
              if (editor_.hasSelection()) {
                caretPeek_ = false;
                clipboard_ = editor_.selectedText();
                edited = editor_.del();
              }
              break;
            case ui::SelectionAction::Paste:
              if (!clipboard_.empty()) {
                caretPeek_ = false;
                edited = editor_.paste(clipboard_.data(), clipboard_.size());
                if (!edited) full = true;
              }
              break;
            case ui::SelectionAction::Delete:
              caretPeek_ = false;
              edited = editor_.del();
              break;
            case ui::SelectionAction::DismissClipboard:
              clipboard_.clear();
              forcePage = true;
              dirty = true;
              break;
            case ui::SelectionAction::None:
              break;
          }
          if (edited) {
            lastEditMs_ = millis();
            forcePage = true;
            dirty = true;
          }
          if (full) warnNoteFull();
        } else if (tev.longPress) {
          tapCount = 0;
          if (ty >= topBarH) {
            holdSelectingText = true;
            const ui::TextArea area = noteArea();
            if (editor_.beginHoldSelect(tx - area.x, ty - area.y)) dirty = true;
          }
        } else if (ty >= topBarH) {
          holdSelectingText = false;
          const int dx = tx - lastTapX;
          const int dy = ty - lastTapY;
          const bool chained = tapCount > 0 && (tev.atMs - lastTapMs <= kMultiTapMs) &&
                               (dx * dx + dy * dy <= kMultiTapRadiusPx * kMultiTapRadiusPx);
          tapCount = chained ? (tapCount >= 4 ? 1 : tapCount + 1) : 1;
          lastTapMs = tev.atMs;
          if (tapCount == 1) {
            lastTapX = tx;
            lastTapY = ty;
          }
          const ui::TextArea area = noteArea();
          const int rx = lastTapX - area.x;
          const int ry = lastTapY - area.y;
          bool changed = false;
          if (tapCount == 1) {
            if (caretHidden_) caretPeek_ = true;
            changed = editor_.tap(rx, ry);
          } else if (tapCount == 2) {
            changed = editor_.selectWordAt(rx, ry);
          } else if (tapCount == 3) {
            changed = editor_.selectParagraphAt(rx, ry);
          } else {
            changed = editor_.selectAll();
          }
          if (changed) {
            dirty = true;
            if (tapCount >= 2) forcePage = true;
          }
        }
        continue;
      }
      tapCount = 0;
      holdSelectingText = false;
      doubleTapDragActive = false;
      doubleTapDragged = false;
      const bool word = ev.ctrl || ev.alt;
      // Bold, italic, underline: on a selection, or else for what is typed next.
      auto style = [&](uint8_t bit) {
        const bool sel = editor_.hasSelection();
        const bool done = editor_.toggleStyle(bit);
        edited = sel && done;
        full = sel && !done && buf_.size() + 8 > buf_.capacity();
      };
      switch (ev.key) {
        case Key::Char:
          if (ev.ctrl || ev.alt) {
            const char cmd = (ev.ch >= 'A' && ev.ch <= 'Z') ? static_cast<char>(ev.ch - 'A' + 'a') : ev.ch;
            if (cmd == 's') {
              saveNow();
            } else if (cmd == 'l') {
              Serial.println("[edit] clean refresh asked for (Ctrl+L)");
              forceClean = true;  // redraw cleanly, clearing ghosting
            } else if (cmd == 'o' && !ev.repeat) {
              rotateOrientation();
              applyLayout();
              forceClean = true;
            } else if (cmd == 'f' && !ev.repeat) {
              barHidden_ = !barHidden_;
              applyLayout(true);
              relaid = true;  // the whole text moves up or down
            } else if (cmd == 'h' && !ev.repeat) {
              const bool showing = !caretHidden_ || caretPeek_;
              caretHidden_ = showing;
              caretPeek_ = false;
            } else if (cmd == 't' && ev.shift && !ev.repeat) {
              // Cmd/Ctrl+Shift+T: toggle between rendered and plain-text Markdown view.
              if (toggleMarkdownView()) {
                relaid = true;
                forceClean = true;
              }
            } else if (cmd == 'z') {
              // Undo; with Shift, redo. Held down, it steps on through the history.
              caretPeek_ = false;
              edited = ev.shift ? editor_.redo() : editor_.undo();
            } else if (cmd == 'a' && !ev.repeat) {
              editor_.selectAll();
            } else if (cmd == 'b' && !ev.repeat && !rawMarkdownView()) {
              style(xcore::rt::kBold);
            } else if (cmd == 'i' && !ev.repeat && !rawMarkdownView()) {
              style(xcore::rt::kItalic);
            } else if (cmd == 'u' && !ev.repeat && !rawMarkdownView()) {
              style(xcore::rt::kUnderline);
            } else if (ev.shift && cmd >= '1' && cmd <= '3' && !ev.repeat && !rawMarkdownView()) {
              edited = editor_.toggleHeading(cmd - '0');
              full = !edited && buf_.size() + 4 > buf_.capacity();
            } else if (ev.shift && (cmd == '7' || cmd == '8') && !ev.repeat && !rawMarkdownView()) {
              edited = editor_.toggleList(cmd == '7');  // 7: numbered, 8: bullets
              full = !edited && buf_.size() + 4 > buf_.capacity();
            } else if (cmd == 'c' && !ev.repeat) {
              if (editor_.hasSelection()) clipboard_ = editor_.selectedText();
            } else if (cmd == 'x' && !ev.repeat) {
              if (editor_.hasSelection()) {
                caretPeek_ = false;
                clipboard_ = editor_.selectedText();
                edited = editor_.del();
              }
            } else if (cmd == 'v' && !ev.repeat) {
              if (!clipboard_.empty()) {
                caretPeek_ = false;
                edited = editor_.paste(clipboard_.data(), clipboard_.size());
                full = !edited;
              }
            } else if ((cmd == 'm' || cmd == ',') && !ev.repeat) {
              settings = true;  // M for menu; the comma is the older key for it
            } else if ((cmd == '=' || cmd == '+' || cmd == '-') && !ev.repeat) {
              const int next = settings_.fontSize + (cmd == '-' ? -1 : 1);
              if (next >= 0 && next < xcore::kNumBodySizes) {
                settings_.fontSize = next;
                storage::saveSettings(settings_);
                applyLayout();
                relaid = true;  // the whole page is laid out again
              }
            }
          } else {
            caretPeek_ = false;
            char utf8[4];
            const size_t n = xcore::keyEventUtf8(ev, utf8);
            edited = n > 0 && editor_.type(utf8, n);
            full = n > 0 && !edited;
          }
          break;
        case Key::Enter:
          caretPeek_ = false;
          edited = editor_.type("\n", 1);
          full = !edited;
          break;
        case Key::Tab:
          caretPeek_ = false;
          edited = editor_.insert("    ", 4);
          full = !edited;
          break;
        case Key::Backspace:
          caretPeek_ = false;
          edited = word ? editor_.deleteWordBack() : editor_.backspace();
          break;
        case Key::Delete:
          caretPeek_ = false;
          edited = editor_.del();
          break;
        case Key::Left:
          if (caretHidden_) caretPeek_ = true;
          word ? editor_.wordLeft(ev.shift) : editor_.left(ev.shift);
          break;
        case Key::Right:
          if (caretHidden_) caretPeek_ = true;
          word ? editor_.wordRight(ev.shift) : editor_.right(ev.shift);
          break;
        case Key::Up:
          if (caretHidden_) caretPeek_ = true;
          editor_.up(ev.shift);
          break;
        case Key::Down:
          if (caretHidden_) caretPeek_ = true;
          if (ev.ctrl && ev.shift) {
            // Cmd/Ctrl+Shift+Down: the caret goes to the end of the note, with
            // nothing highlighted, so a long note can be picked up where it ends.
            editor_.docEnd(false);
          } else {
            editor_.down(ev.shift);
          }
          break;
        case Key::Home:
          if (caretHidden_) caretPeek_ = true;
          (ev.ctrl || ev.alt) ? editor_.docStart(ev.shift) : editor_.lineStart(ev.shift);
          break;
        case Key::End:
          if (caretHidden_) caretPeek_ = true;
          (ev.ctrl || ev.alt) ? editor_.docEnd(ev.shift) : editor_.lineEnd(ev.shift);
          break;
        case Key::PageUp:
          if (caretHidden_) caretPeek_ = true;
          editor_.pageUp(ev.shift);
          forcePage = true;
          break;
        case Key::BtnUp:
          if (caretHidden_) caretPeek_ = true;
          swapSideUpDown() ? editor_.pageDown() : editor_.pageUp();
          forcePage = true;
          break;
        case Key::BtnLeft:
          if (caretHidden_) caretPeek_ = true;
          swapFrontUpDown() ? editor_.pageDown() : editor_.pageUp();
          forcePage = true;
          break;
        case Key::PageDown:
          if (caretHidden_) caretPeek_ = true;
          editor_.pageDown(ev.shift);
          forcePage = true;
          break;
        case Key::BtnDown:
          if (caretHidden_) caretPeek_ = true;
          swapSideUpDown() ? editor_.pageUp() : editor_.pageDown();
          forcePage = true;
          break;
        case Key::BtnRight:
          if (caretHidden_) caretPeek_ = true;
          swapFrontUpDown() ? editor_.pageUp() : editor_.pageDown();
          forcePage = true;
          break;
        case Key::Escape:
          if (!ev.repeat) leave = true;
          break;
        case Key::BtnBack:
          if (!ev.repeat) {
            if (touch) {
              settings = true;
            } else {
              leave = true;
            }
          }
          break;
        case Key::BtnBackLong:
          if (!ev.repeat) leave = true;
          break;
        case Key::BtnConfirm:
        case Key::BtnConfirmLong:
          settings = true;
          break;
        default:
          break;
      }
      if (edited) lastEditMs_ = millis();
      if (full) warnNoteFull();
      dirty = true;
    }

    autosave();

    if (leave) {
      saveNow();
      rememberPosition();
      return;
    }
    if (settings) {
      saveNow();
      rememberPosition();
      if (noteSettings()) return;
      barHidden_ = false;
      applyLayout();
      dirty = true;
      forceClean = true;
    }

    if (kbSetup) {
      // The "Keyboard not connected" pill: straight to the keyboard page to pair one.
      saveNow();
      rememberPosition();
      bluetoothMenu();
      if (noteName_.empty()) return;  // pairing set the note aside and it could not be reopened
      applyLayout();
      dirty = true;
      forceClean = true;
    }

    // Status-bar changes that happen without a keystroke.
    if (keyboard::connected() != wasConnected || keyboard::capsLock() != wasCaps) dirty = true;
    if (saveFailed_ != wasFailed) {
      dirty = true;
      forcePage = true;
    }

    if (dirty) {
      wasConnected = keyboard::connected();
      wasCaps = keyboard::capsLock();
      wasFailed = saveFailed_;
      const bool curHasSel = editor_.hasSelection();
      const size_t curSelS = curHasSel ? editor_.selStart() : 0;
      const size_t curSelE = curHasSel ? editor_.selEnd() : 0;
      const bool selChanged =
          (curHasSel != lastDrawnHasSel) || (curHasSel && (curSelS != lastDrawnSelS || curSelE != lastDrawnSelE));
      if (selChanged && !doubleTapDragActive && !holdSelectingText) forcePage = true;
      lastDrawnHasSel = curHasSel;
      lastDrawnSelS = curSelS;
      lastDrawnSelE = curSelE;
      const bool showSelBar = curHasSel && !doubleTapDragActive && !holdSelectingText;
      const bool showPasteFloat =
          touch && !curHasSel && !clipboard_.empty() && !doubleTapDragActive && !holdSelectingText;
      if (showSelBar != selBarVisible_) {
        // The text area ends above the bar, so the bar never covers the text.
        selBarVisible_ = showSelBar;
        applyLayout(/*viewOnly=*/true);
      }
      if (showSelBar != selMenuVisible || showPasteFloat != pasteFloatVisible) {
        forcePage = true;
        selMenuVisible = showSelBar;
        pasteFloatVisible = showPasteFloat;
      }
      if (barHidden_ && saveFailed_) {
        barHidden_ = false;  // a failed save always shows
        applyLayout(true);
      }
      c.clear();
      const ui::TextArea area = noteArea();
      const uint32_t drawStart = millis();
      const bool scrolled = editor_.draw(c, area.x, area.y, !caretHidden_ || caretPeek_);
      if (millis() - drawStart > 25) Serial.printf("[edit] draw %u ms\n", static_cast<unsigned>(millis() - drawStart));
      // The status bar after the text: drawing the text is what settles which
      // half page the view is on. No word count here: it would change the bar
      // on every word and turn each small typing update into a large one; the
      // page number changes only when the whole screen does. The menu shows the
      // word count.
      char page[24];
      const int halfPage = editor_.halfPage();
      if (touch) {
        snprintf(page, sizeof(page), "%d%s", halfPage / 2 + 1, halfPage % 2 ? ".5" : "");
      } else {
        snprintf(page, sizeof(page), "Page %d%s", halfPage / 2 + 1, halfPage % 2 ? "-1/2" : "");
      }
      if (touch && oskVisible_) osk_.draw(c);
      if (showSelBar || showPasteFloat) {
        const xcore::SelectionFormat fmt = editor_.selectionFormat();
        ui::SelectionMenuState selState;
        selState.hasSelection = showSelBar;
        selState.hasClipboard = !clipboard_.empty();
        selState.helpOnly = !touch;  // no touch screen: the key commands, as text
        selState.bold = fmt.bold;
        selState.italic = fmt.italic;
        selState.underline = fmt.underline;
        selState.headingLevel = fmt.headingLevel;
        selLayout = ui::drawSelectionMenu(c, selState, oskVisible_ ? osk_.top(c) : c.height());
      } else {
        selLayout = {};
      }
      if (barHidden_) {
        noteBar = {};
      } else {
        const xcore::SelectionFormat fmt =
            editor_.hasSelection() ? editor_.selectionFormat() : editor_.typingFormat();
        const uint8_t styleMask = static_cast<uint8_t>((fmt.bold ? xcore::rt::kBold : 0) |
                                                       (fmt.italic ? xcore::rt::kItalic : 0) |
                                                       (fmt.underline ? xcore::rt::kUnderline : 0));
        if (touch) {
          // Notices: a failed save and Caps Lock. Active B/I/U styles appear as square badges.
          char notices[24];
          snprintf(notices, sizeof(notices), "%s%s", saveFailed_ ? "NOT SAVED " : "",
                   keyboard::capsLock() ? "CAPS " : "");
          const size_t nl = strlen(notices);
          if (nl > 0) notices[nl - 1] = '\0';  // the trailing space
          noteBar = ui::drawNoteTopBar(c, noteName_.c_str(), page, oskVisible_, notices, !keyboard::connected(),
                                       styleMask, halfPage > 0);
        } else {
          noteBar = {};
          drawStatus(noteName_.c_str(), page, false, false, false, styleMask);
        }
      }
      // Three kinds of update. Arriving in the note (it was just opened, or a
      // menu over it closed) is a new screen and gets the full refresh, with
      // its flash. The text moving on by half a page or a page, or being laid
      // out again, changes the whole screen but is the same place: that gets
      // the whole-screen update without the flash. Everything else, typing
      // above all, is a quick update of what changed.
      hw::show(forceClean            ? hw::Refresh::Clean
               : scrolled || relaid ? hw::Refresh::ForcePage
               : forcePage          ? hw::Refresh::Page
                                    : hw::Refresh::Fast);
      relaid = false;
      forcePage = false;
      forceClean = false;
      dirty = false;
      firstDraw = false;
    }
  }
}

// --- Menus ---------------------------------------------------------------------------

void App::noteRecent(const std::string& name) {
  auto& r = settings_.recent;
  r.erase(std::remove(r.begin(), r.end(), name), r.end());
  r.insert(r.begin(), name);
  if (r.size() > storage::kMaxRecent) r.resize(storage::kMaxRecent);
}

namespace {
std::string formatNoteDetail(const storage::NoteInfo& info) {
  std::string detail = std::to_string(info.words) + (info.words == 1 ? " word" : " words");
  const uint32_t savedAt = info.savedAt ? info.savedAt : info.syncedAt;
  if (savedAt) detail += " \xC2\xB7 saved " + storage::formatWhen(savedAt, true);
  detail += info.syncedAt ? " \xC2\xB7 synced " + storage::formatWhen(info.syncedAt, true) : " \xC2\xB7 not synced";
  return detail;
}
}  // namespace

// The X4's home: a plain list, worked with the buttons or the keyboard.
void App::mainMenuText() {
  enum Action { New, Recent, AllNotes, FontSettings, Bluetooth, Wifi, Sync, Backlight, Launcher, OtherApp };
  constexpr size_t kRecentShown = 3;
  struct Entry {
    Action action;
    std::string note;  // for Recent
  };
  // What to keep selected when the menu is rebuilt: an action, plus the note for Recent.
  Entry selected = noteName_.empty() ? Entry{New, {}} : Entry{Recent, noteName_};

  for (;;) {
    // The notes to offer: recently opened ones that still exist, topped up with
    // other notes so there are three whenever the card has that many.
    std::vector<std::string> recent;
    for (const std::string& name : settings_.recent) {
      if (recent.size() < kRecentShown && storage::noteExists(name)) recent.push_back(name);
    }
    if (recent.size() < kRecentShown) {
      for (const std::string& name : storage::listNotes()) {
        if (recent.size() >= kRecentShown) break;
        if (std::find(recent.begin(), recent.end(), name) == recent.end()) recent.push_back(name);
      }
    }

    ui::Menu menu;
    menu.title = "XType";
    menu.allowBack = false;
    std::vector<Entry> entries;
    auto add = [&](Action a, const std::string& label, std::string value = {}) {
      if (a == selected.action) menu.selected = static_cast<int>(entries.size());
      entries.push_back({a, {}});
      menu.add(label, std::move(value));
    };
    add(New, "New note");
    menu.items.back().plus = true;
    const std::vector<storage::NoteInfo> infos = storage::noteInfos(recent);
    for (size_t k = 0; k < recent.size(); ++k) {
      const std::string& name = recent[k];
      storage::NoteInfo info = infos[k];
      if (name == noteName_) info.words = static_cast<uint32_t>(editor_.wordCount());  // live, not as last recorded
      if (name == selected.note && selected.action == Recent) menu.selected = static_cast<int>(entries.size());
      entries.push_back({Recent, name});
      // "312 words · saved 11/28/26 8:14 PM · synced 11/27/26 9:02 PM"; the menu
      // moves parts to a further line when they do not fit on one.
      menu.add(name, storage::noteIsMarkdown(name) ? ".md" : ".rtf", true, formatNoteDetail(info));
    }
    add(AllNotes, "All notes", ">");
    add(FontSettings, "Settings", ">");
    menu.items.back().ruleAbove = true;
    const size_t btIndex = entries.size();
    add(Bluetooth, "Keyboard", bluetoothStatus());
    const std::vector<storage::WifiCredential> wifi = storage::loadWifi();
    add(Wifi, "Wi-Fi", wifi.empty() ? "Not set up" : wifi.front().ssid);
    add(Sync, "Sync / Save", ">");
    if (hw::hasFrontlight()) {
      add(Backlight, "Backlight", settings_.backlightOn && settings_.backlightBrightness > 0 ? "On" : "Off");
    }
    if (hw::otherAppPresent()) add(OtherApp, "Switch to CrossPoint");

    const int i = runMenu(menu, "Select", nullptr, [&](ui::Menu& m) {
      const std::string st = bluetoothStatus();
      if (m.items[btIndex].value == st) return false;
      m.items[btIndex].value = st;
      return true;
    });
    if (i < 0) {
      if (noteName_.empty()) continue;  // nothing to go back to
      wantEditor_ = true;
      return;
    }
    selected = entries[static_cast<size_t>(i)];
    switch (selected.action) {
      case New:
        newNote();
        break;
      case Recent:
        if (selected.note == noteName_) {
          wantEditor_ = true;
        } else if (closeNoteSafely()) {
          wantEditor_ = openNote(selected.note, 0);
        }
        break;
      case AllNotes:
        openNoteMenu();
        break;
      case FontSettings:
        fontSettingsMenu();
        break;
      case Bluetooth:
        bluetoothMenu();
        break;
      case Wifi:
        wifiMenu();
        break;
      case Sync:
        syncMenu();
        break;
      case Backlight:
        backlightOverlay();
        break;
      case Launcher:
        if (!saveNow()) break;  // never leave over unsaved text
        rememberPosition();
        progress("Exiting to Launcher", "Press OK when the Launcher start screen appears. If you press nothing, "
                                        "Launcher starts XType again after a few seconds.",
                 hw::Refresh::Clean);
        storage::clockCheckpoint();
        for (int tries = 0; tries < 30 && !keyboard::end(); ++tries) delay(100);
        hw::exitToLauncher();
      case OtherApp:
        if (!saveNow()) break;  // never leave over unsaved text
        rememberPosition();
        progress("Switching to CrossPoint", "To come back, choose \"Switch to XType\" on CrossPoint's home screen.",
                 hw::Refresh::Clean);
        storage::clockCheckpoint();
        for (int tries = 0; tries < 30 && !keyboard::end(); ++tries) delay(100);
        hw::switchToOtherApp();  // returns only if it failed
        keyboard::begin();
        message("Could not switch", "The start-up setting could not be written. XType is still the firmware in use.");
        break;
    }
    if (wantEditor_ && !noteName_.empty()) return;
    wantEditor_ = false;
    // After opening or creating a note that then failed to show, keep the menu on it.
    if (!noteName_.empty() && (selected.action == New || selected.action == AllNotes)) selected = Entry{Recent, noteName_};
  }
}

void App::mainMenu() {
  if (ui::plainUi()) {
    mainMenuText();
    return;
  }
  constexpr size_t kRecentShown = 3;
  xcore::Canvas& c = hw::canvas();
  const bool touch = hw::hasTouch();
  ui::HomeAction selAction = noteName_.empty() ? ui::HomeAction::NewNote : ui::HomeAction::RecentNote;
  std::string selNote = noteName_;
  bool showFocus = !touch;

  for (;;) {
    // The notes to offer: recently opened ones that still exist, topped up with
    // other notes so there are three whenever the card has that many.
    std::vector<std::string> recent;
    for (const std::string& name : settings_.recent) {
      if (recent.size() < kRecentShown && storage::noteExists(name)) recent.push_back(name);
    }
    if (recent.size() < kRecentShown) {
      for (const std::string& name : storage::listNotes()) {
        if (recent.size() >= kRecentShown) break;
        if (std::find(recent.begin(), recent.end(), name) == recent.end()) recent.push_back(name);
      }
    }

    ui::HomeState state;
    const std::vector<storage::NoteInfo> infos = storage::noteInfos(recent);
    for (size_t k = 0; k < recent.size(); ++k) {
      const std::string& name = recent[k];
      storage::NoteInfo info = infos[k];
      if (name == noteName_) info.words = static_cast<uint32_t>(editor_.wordCount());  // live, not as last recorded
      state.recent.push_back({name, formatNoteDetail(info)});
    }
    state.keyboard = keyboardConnState();
    state.wifi = storage::loadWifi().empty() ? ui::ConnState::Disconnected : ui::ConnState::Connected;
    state.hasBacklight = hw::hasFrontlight();
    state.backlightOn = settings_.backlightOn && settings_.backlightBrightness > 0;
    state.showLauncher = false;
    state.showOtherApp = hw::otherAppPresent();
    state.showFocus = showFocus;

    // Match the button/note/link order of drawHomeScreen so selection persists across submenu returns.
    std::vector<ui::HomeAction> slotActions = {
        ui::HomeAction::NewNote, ui::HomeAction::AllNotes, ui::HomeAction::Sync,
        ui::HomeAction::Keyboard, ui::HomeAction::Wifi,
    };
    if (state.hasBacklight) slotActions.push_back(ui::HomeAction::Backlight);
    slotActions.push_back(ui::HomeAction::Settings);
    state.selected = 0;
    if (selAction == ui::HomeAction::RecentNote) {
      for (size_t k = 0; k < recent.size(); ++k) {
        if (recent[k] == selNote) {
          state.selected = static_cast<int>(slotActions.size() + k);
          break;
        }
      }
    } else {
      bool matched = false;
      for (size_t k = 0; k < slotActions.size(); ++k) {
        if (slotActions[k] == selAction) {
          state.selected = static_cast<int>(k);
          matched = true;
          break;
        }
      }
      if (!matched) {
        size_t idx = slotActions.size() + recent.size();
        if (state.showLauncher) {
          if (selAction == ui::HomeAction::Launcher) state.selected = static_cast<int>(idx);
          ++idx;
        }
        if (state.showOtherApp && selAction == ui::HomeAction::OtherApp) {
          state.selected = static_cast<int>(idx);
        }
      }
    }

    int chosen = -1;
    bool leaveHome = false;
    bool dirty = true;
    bool firstShow = true;
    hw::Refresh mode = hw::Refresh::Clean;
    uint32_t lastIdle = millis();
    ui::HomeLayout layout;

    while (chosen < 0 && !leaveHome) {
      if (dirty) {
        c.clear();
        drawStatus("XType");
        layout = ui::drawHomeScreen(c, state, !touch);
        drawControls(noteName_.empty() ? nullptr : "Back", "Select", true, nullptr);
        hw::show(mode);
        if (firstShow) {
          hw::drainBackButtons();
          firstShow = false;
        }
        mode = hw::Refresh::Fast;
        dirty = false;
      }
      KeyEvent ev;
      hw::TouchEvent tev;
      uint32_t wait = 100;
      while (chosen < 0 && !leaveHome && nextEvent(ev, wait, touch ? &tev : nullptr)) {
        wait = 0;
        if (ev.key == Key::None && touch) {
          if (tev.holdMove || tev.holdEnd || tev.swipe) continue;
          int tx = 0, ty = 0;
          c.mapTouch(tev.nx, tev.ny, tx, ty);
          const int hit = layout.hitTest(tx, ty);
          if (hit >= 0) {
            showFocus = false;
            state.showFocus = false;
            chosen = hit;
          }
          continue;
        }
        const int total = static_cast<int>(layout.targets.size());
        if ((isUp(ev) || ev.key == Key::Left) && total > 0) {
          state.selected = (state.selected + total - 1) % total;
          showFocus = true;
          state.showFocus = true;
          dirty = true;
        } else if ((isDown(ev) || ev.key == Key::Right) && total > 0) {
          state.selected = (state.selected + 1) % total;
          showFocus = true;
          state.showFocus = true;
          dirty = true;
        } else if (isSelect(ev) && !ev.repeat && total > 0) {
          chosen = state.selected;
        } else if (isBack(ev) && !ev.repeat && (!noteName_.empty() || !recent.empty())) {
          leaveHome = true;
        } else if (isCmdChar(ev, 'o') && !ev.repeat) {
          rotateOrientation();
          mode = hw::Refresh::Clean;
          dirty = true;
        }
      }
      if (chosen < 0 && !leaveHome && millis() - lastIdle >= 1000) {
        lastIdle = millis();
        const ui::ConnState kb = keyboardConnState();
        const bool bl = settings_.backlightOn && settings_.backlightBrightness > 0;
        if (kb != state.keyboard || bl != state.backlightOn) {
          state.keyboard = kb;
          state.backlightOn = bl;
          dirty = true;
        }
      }
    }

    if (leaveHome) {
      if (!noteName_.empty()) {
        wantEditor_ = true;
      } else if (!recent.empty()) {
        wantEditor_ = openNote(recent.front(), 0);
      }
      return;
    }

    const ui::HomeTarget target = layout.targets[static_cast<size_t>(chosen)];
    selAction = target.action;
    selNote = (target.action == ui::HomeAction::RecentNote) ? recent[static_cast<size_t>(target.index)] : std::string{};

    switch (target.action) {
      case ui::HomeAction::None:
        break;
      case ui::HomeAction::NewNote:
        newNote();
        break;
      case ui::HomeAction::RecentNote:
        if (selNote == noteName_) {
          wantEditor_ = true;
        } else if (closeNoteSafely()) {
          wantEditor_ = openNote(selNote, 0);
        }
        break;
      case ui::HomeAction::AllNotes:
        openNoteMenu();
        break;
      case ui::HomeAction::Settings:
        fontSettingsMenu();
        break;
      case ui::HomeAction::Keyboard:
        bluetoothMenu();
        break;
      case ui::HomeAction::Wifi:
        wifiMenu();
        break;
      case ui::HomeAction::Backlight:
        backlightOverlay();
        break;
      case ui::HomeAction::Sync:
        syncMenu();
        break;
      case ui::HomeAction::Launcher:
        if (!saveNow()) break;  // never leave over unsaved text
        rememberPosition();
        progress("Exiting to Launcher", "Press OK when the Launcher start screen appears. If you press nothing, "
                                        "Launcher starts XType again after a few seconds.",
                 hw::Refresh::Clean);
        storage::clockCheckpoint();
        for (int tries = 0; tries < 30 && !keyboard::end(); ++tries) delay(100);
        hw::exitToLauncher();
      case ui::HomeAction::OtherApp:
        if (!saveNow()) break;  // never leave over unsaved text
        rememberPosition();
        progress("Switching to CrossPoint", "To come back, choose \"Switch to XType\" on CrossPoint's home screen.",
                 hw::Refresh::Clean);
        storage::clockCheckpoint();
        for (int tries = 0; tries < 30 && !keyboard::end(); ++tries) delay(100);
        hw::switchToOtherApp();  // returns only if it failed
        keyboard::begin();
        message("Could not switch", "The start-up setting could not be written. XType is still the firmware in use.");
        break;
    }
    if (wantEditor_ && !noteName_.empty()) return;
    wantEditor_ = false;
    // After opening or creating a note, keep the menu focus on it.
    if (!noteName_.empty() && (selAction == ui::HomeAction::NewNote || selAction == ui::HomeAction::AllNotes)) {
      selAction = ui::HomeAction::RecentNote;
      selNote = noteName_;
    }
  }
}

namespace {
struct TimezoneOption {
  const char* label;
  const char* shortName;
  const char* posix;
};

constexpr TimezoneOption kTimezones[] = {
    {"UTC (GMT)", "UTC", "UTC0"},
    {"US Pacific (Los Angeles)", "Pacific", "PST8PDT,M3.2.0,M11.1.0"},
    {"US Mountain (Denver)", "Mountain", "MST7MDT,M3.2.0,M11.1.0"},
    {"US Arizona (Phoenix)", "Arizona", "MST7"},
    {"US Central (Chicago)", "Central", "CST6CDT,M3.2.0,M11.1.0"},
    {"US Eastern (New York)", "Eastern", "EST5EDT,M3.2.0,M11.1.0"},
    {"US Alaska (Anchorage)", "Alaska", "AKST9AKDT,M3.2.0,M11.1.0"},
    {"US Hawaii (Honolulu)", "Hawaii", "HST10"},
    {"Atlantic (Halifax)", "Atlantic", "AST4ADT,M3.2.0,M11.1.0"},
    {"Newfoundland (St. John's)", "Newfoundland", "NST3:30NDT,M3.2.0,M11.1.0"},
    {"Mexico City", "Mexico City", "CST6"},
    {"Sao Paulo (BRT)", "Sao Paulo", "<-03>3"},
    {"UK / Ireland (London)", "London", "GMT0BST,M3.5.0/1,M10.5.0"},
    {"Central Europe (Berlin/Paris)", "CET", "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Eastern Europe (Athens/Bucharest)", "EET", "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"South Africa (Johannesburg)", "SAST", "SAST-2"},
    {"Dubai (GST)", "Dubai", "<+04>-4"},
    {"India (IST)", "India", "IST-5:30"},
    {"Singapore / Hong Kong / China", "SGT/CST", "<+08>-8"},
    {"Japan / Korea (Tokyo/Seoul)", "JST/KST", "JST-9"},
    {"Australia Eastern (Sydney)", "Sydney", "AEST-10AEDT,M10.1.0,M4.1.0/3"},
    {"Australia Queensland (Brisbane)", "Brisbane", "AEST-10"},
    {"New Zealand (Auckland)", "Auckland", "NZST-12NZDT,M9.5.0,M4.1.0/3"},
};

std::string timezoneShortName(const std::string& posix) {
  for (const TimezoneOption& tz : kTimezones) {
    if (posix == tz.posix) return tz.shortName;
  }
  return posix.size() > 12 ? posix.substr(0, 12) : posix;
}
}  // namespace

// The X4's settings: a plain list; OK steps the selected setting.
void App::settingsMenuText() {
  enum Action {
    Typeface,
    Size,
    Orient,
    Zone,
    Layout,
    Format,
    MdView,
    AutoSleep,
    BacklightTimeout,
    TypingRefresh,
    About
  };
  static const int kAutoSleepSteps[] = {2, 5, 10, 15, 0};
  static const int kBacklightTimeoutSteps[] = {1, 2, 3, 0};
  auto formatMinutes = [](int m) -> std::string {
    if (m <= 0) return "Never";
    return std::to_string(m) + " min";
  };
  auto nextIn = [](int cur, const int* arr, size_t n) {
    for (size_t k = 0; k < n; ++k) {
      if (arr[k] == cur) return arr[(k + 1) % n];
    }
    return arr[0];
  };
  int selected = 0;
  hw::Refresh nextMode = hw::Refresh::Clean;
  for (;;) {
    ui::Menu menu;
    std::vector<Action> actions;
    auto row = [&](Action a, const char* label, const std::string& value) {
      menu.add(label, value);
      actions.push_back(a);
    };
    menu.title = "Settings";
    row(Typeface, "Font", xcore::fontFamilyName(settings_.fontFamily));
    row(Size, "Font size", kSizeNames[settings_.fontSize]);
    row(Orient, "Orientation", xcore::orientationName(settings_.orientation));
    row(Zone, "Time zone", timezoneShortName(storage::timezone()));
    row(Layout, "Keyboard layout", xcore::keyLayout(keyboard::layout()).name);
    row(Format, "File format", settings_.markdownFormat ? "Markdown" : "Rich Text");
    if (settings_.markdownFormat) {
      row(MdView, "Markdown view", settings_.markdownRaw ? "Plain text" : "Rendered");
    }
    row(AutoSleep, "Auto-sleep", formatMinutes(settings_.autoSleepMin));
    if (hw::hasFrontlight()) {
      row(BacklightTimeout, "Backlight auto-off", formatMinutes(settings_.backlightTimeoutMin));
    }
    // X4 Pro: typing shown in two steps (sooner, lighter, then darkened) or in
    // one (a single, longer refresh). The last row, and only on the X4 Pro, so
    // the rows above keep their places.
    if (hw::scanModeAvailable()) row(TypingRefresh, "Typing refresh", hw::scanMode() ? "Two-step" : "One-step");
    row(About, "About", ">");
    if (selected >= static_cast<int>(actions.size())) selected = static_cast<int>(actions.size()) - 1;
    menu.selected = selected;

    const int i = runMenu(menu, "Select", nullptr, {}, nullptr, nextMode);
    if (i < 0) return;
    selected = i;
    switch (actions[i]) {
      case Typeface:
        settings_.fontFamily = (settings_.fontFamily + 1) % xcore::fontFamilyCount();
        xcore::setFontFamily(settings_.fontFamily);
        nextMode = hw::Refresh::Fast;
        break;
      case Size:
        settings_.fontSize = (settings_.fontSize + 1) % xcore::kNumBodySizes;
        nextMode = hw::Refresh::Fast;
        break;
      case Orient:
        settings_.orientation =
            static_cast<xcore::Orientation>((static_cast<int>(settings_.orientation) + 1) % xcore::kOrientationCount);
        hw::canvas().setOrientation(settings_.orientation);
        nextMode = hw::Refresh::Clean;
        break;
      case Zone:
        timezoneMenu();
        nextMode = hw::Refresh::Clean;
        continue;
      case Layout:
        keyboardLayoutMenu();
        nextMode = hw::Refresh::Clean;
        continue;
      case Format:
        settings_.markdownFormat = !settings_.markdownFormat;
        nextMode = hw::Refresh::Fast;
        break;
      case MdView:
        if (!noteName_.empty() && noteIsMarkdown_) {
          toggleMarkdownView();
        } else {
          settings_.markdownRaw = !settings_.markdownRaw;
        }
        nextMode = hw::Refresh::Fast;
        break;
      case AutoSleep:
        settings_.autoSleepMin = nextIn(settings_.autoSleepMin, kAutoSleepSteps, sizeof(kAutoSleepSteps) / sizeof(int));
        nextMode = hw::Refresh::Fast;
        break;
      case BacklightTimeout:
        settings_.backlightTimeoutMin =
            nextIn(settings_.backlightTimeoutMin, kBacklightTimeoutSteps, sizeof(kBacklightTimeoutSteps) / sizeof(int));
        wakeBacklight();
        nextMode = hw::Refresh::Fast;
        break;
      case TypingRefresh:
        hw::setScanMode(!hw::scanMode());
        settings_.typingRefresh = hw::scanMode() ? 1 : 0;
        nextMode = hw::Refresh::Fast;
        break;
      case About:
        aboutMenu();
        nextMode = hw::Refresh::Clean;
        continue;
    }
    storage::saveSettings(settings_);
  }
}

void App::aboutMenu() {
  auto formatBytes = [](uint64_t bytes) -> std::string {
    char buf[24];
    constexpr uint64_t MIB = 1024ull * 1024ull;
    constexpr uint64_t GIB = 1024ull * MIB;
    if (bytes >= GIB) {
      const uint64_t tenths = (bytes * 10 + GIB / 2) / GIB;
      snprintf(buf, sizeof(buf), "%u.%u GB", static_cast<unsigned>(tenths / 10),
               static_cast<unsigned>(tenths % 10));
    } else {
      snprintf(buf, sizeof(buf), "%u MB", static_cast<unsigned>((bytes + MIB / 2) / MIB));
    }
    return buf;
  };

  char buf[48];
  ui::Menu menu;
  menu.title = "About";
  menu.add("Device", BoardConfig::ACTIVE.name ? BoardConfig::ACTIVE.name : "?");
  menu.add("Firmware", std::string("XType ") + version::firmware());
  menu.add("Build", std::string(version::environment()) + " | " + version::build());
  snprintf(buf, sizeof(buf), "%s rev %u", ESP.getChipModel(), static_cast<unsigned>(ESP.getChipRevision()));
  menu.add("Chip", buf);
  snprintf(buf, sizeof(buf), "%u MB", static_cast<unsigned>(ESP.getFlashChipSize() / (1024u * 1024u)));
  menu.add("Flash", buf);

  const uint64_t sdTotal = SdMan.sdTotalBytes();
  menu.add("SD Size", formatBytes(sdTotal));
  uint64_t sdUsed = 0;
  if (SdMan.sdUsedBytes(sdUsed)) {
    menu.add("SD Used", formatBytes(sdUsed));
    menu.add("SD Free", formatBytes(sdUsed <= sdTotal ? sdTotal - sdUsed : 0));
  } else {
    menu.add("SD Used", "Error");
    menu.add("SD Free", "Error");
  }

  const char* controller = hw::displayControllerName();
  menu.add("Display Controller", controller ? controller : "?");
  snprintf(buf, sizeof(buf), "%ux%u", static_cast<unsigned>(hw::displayWidth()),
           static_cast<unsigned>(hw::displayHeight()));
  menu.add("Resolution", buf);
  menu.add("Touch", hw::hasTouch() ? "Yes" : "No");
  menu.add("Frontlight", hw::hasFrontlight() ? "Yes" : "No");
  menu.add("RTC", BoardConfig::hasRtc() ? "Yes" : "No");
  menu.add("Tilt Sensor (IMU)", BoardConfig::hasImu() ? "Yes" : "No");

  uint8_t mac[6] = {0};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  menu.add("MAC Address", buf);

  // Read-only information: OK/Close leaves the list; Back also returns.
  runMenu(menu, "Close");
}

void App::fontSettingsMenu() {
  if (ui::plainUi()) {
    settingsMenuText();
    return;
  }
  xcore::Canvas& c = hw::canvas();
  const bool touch = hw::hasTouch();
  int focusedRow = 0;  // 0..4: Font, Size, Orient, TZ, Back
  bool showFocus = !touch;

  for (;;) {
    ui::SettingsState state;
    state.fontFamily = settings_.fontFamily;
    state.fontSize = settings_.fontSize;
    state.orientation = static_cast<int>(settings_.orientation);
    state.timezoneShort = timezoneShortName(storage::timezone());
    state.focusedRow = focusedRow;
    state.showFocus = showFocus;

    bool leave = false;
    bool openTz = false;
    bool dirty = true;
    hw::Refresh mode = hw::Refresh::Clean;
    ui::SettingsLayout layout;

    auto applySetting = [&](ui::SettingsAction act, int val) {
      bool changed = false;
      switch (act) {
        case ui::SettingsAction::FontFamily:
          if (val != settings_.fontFamily) {
            settings_.fontFamily = val;
            xcore::setFontFamily(settings_.fontFamily);
            state.fontFamily = settings_.fontFamily;
            changed = true;
          }
          break;
        case ui::SettingsAction::FontSize:
          if (val >= 0 && val < xcore::kNumBodySizes && val != settings_.fontSize) {
            settings_.fontSize = val;
            state.fontSize = settings_.fontSize;
            changed = true;
          }
          break;
        case ui::SettingsAction::Orientation: {
          const int cur = static_cast<int>(settings_.orientation);
          if (val >= 0 && val < xcore::kOrientationCount && val != cur) {
            settings_.orientation = static_cast<xcore::Orientation>(val);
            hw::canvas().setOrientation(settings_.orientation);
            state.orientation = val;
            changed = true;
          }
          break;
        }
        default:
          break;
      }
      if (changed) {
        storage::saveSettings(settings_);
        dirty = true;
      }
    };

    auto stepFocused = [&](int dir) {
      switch (focusedRow) {
        case 0:
          applySetting(ui::SettingsAction::FontFamily, (settings_.fontFamily + 1) % xcore::fontFamilyCount());
          break;
        case 1:
          applySetting(ui::SettingsAction::FontSize,
                       (settings_.fontSize + xcore::kNumBodySizes + dir) % xcore::kNumBodySizes);
          break;
        case 2:
          applySetting(ui::SettingsAction::Orientation,
                       (static_cast<int>(settings_.orientation) + xcore::kOrientationCount + dir) %
                           xcore::kOrientationCount);
          break;
        default:
          break;
      }
    };

    bool wasConnected = keyboard::connected();

    while (!leave && !openTz) {
      if (keyboard::connected() != wasConnected) {
        wasConnected = keyboard::connected();
        dirty = true;
      }
      if (dirty) {
        c.clear();
        drawStatus("Settings");
        layout = ui::drawSettingsScreen(c, state, !touch);
        drawControls("Back", "Select", true, nullptr);
        hw::show(mode);
        mode = hw::Refresh::Fast;
        dirty = false;
      }
      KeyEvent ev;
      hw::TouchEvent tev;
      uint32_t wait = 100;
      while (!leave && !openTz && nextEvent(ev, wait, touch ? &tev : nullptr)) {
        wait = 0;
        if (ev.key == Key::None && touch) {
          if (tev.holdMove || tev.holdEnd || tev.swipe) continue;
          int tx = 0, ty = 0;
          c.mapTouch(tev.nx, tev.ny, tx, ty);
          const int hit = layout.hitTest(tx, ty);
          if (hit >= 0) {
            showFocus = false;
            state.showFocus = false;
            const ui::SettingsTarget& t = layout.targets[static_cast<size_t>(hit)];
            switch (t.action) {
              case ui::SettingsAction::Back:
                leave = true;
                break;
              case ui::SettingsAction::FontFamily:
              case ui::SettingsAction::FontSize:
              case ui::SettingsAction::Orientation:
                applySetting(t.action, t.value);
                break;
              case ui::SettingsAction::Timezone:
                focusedRow = 3;
                openTz = true;
                break;
              case ui::SettingsAction::None:
                break;
            }
          }
          continue;
        }
        if (isBack(ev) && !ev.repeat) {
          leave = true;
        } else if (isUp(ev)) {
          focusedRow = (focusedRow + 4) % 5;
          state.focusedRow = focusedRow;
          showFocus = true;
          state.showFocus = true;
          dirty = true;
        } else if (isDown(ev)) {
          focusedRow = (focusedRow + 1) % 5;
          state.focusedRow = focusedRow;
          showFocus = true;
          state.showFocus = true;
          dirty = true;
        } else if (ev.key == Key::Left || ev.key == Key::Right) {
          const int dir = (ev.key == Key::Right) ? 1 : -1;
          showFocus = true;
          state.showFocus = true;
          if (focusedRow <= 2) stepFocused(dir);
        } else if (isSelect(ev) && !ev.repeat) {
          showFocus = true;
          state.showFocus = true;
          if (focusedRow <= 2) {
            stepFocused(1);
          } else if (focusedRow == 3) {
            openTz = true;
          } else {
            leave = true;
          }
        } else if (isCmdChar(ev, 'o') && !ev.repeat) {
          rotateOrientation();
          state.orientation = static_cast<int>(settings_.orientation);
          mode = hw::Refresh::Clean;
          dirty = true;
        }
      }
    }
    if (leave) return;
    if (openTz) timezoneMenu();
  }
}

void App::timezoneMenu() {
  const std::string current = storage::timezone();
  ui::Menu menu;
  menu.title = "Time zone";
  int k = 0;
  for (const TimezoneOption& tz : kTimezones) {
    const bool active = current == tz.posix;
    if (active) menu.selected = k;
    menu.add(tz.label, active ? "Active" : "");
    ++k;
  }
  const int i = runMenu(menu, "Select");
  if (i < 0 || i >= static_cast<int>(sizeof(kTimezones) / sizeof(kTimezones[0]))) return;
  if (!storage::setTimezone(kTimezones[i].posix)) {
    message("Time zone", "Could not write /XType/config.json on the SD card.");
  }
}

// Which country's arrangement of the keys the Bluetooth keyboard has. US
// English is the one XType was written and tested with; the others are marked
// Beta, as none of them has been tried on a keyboard of its own yet.
void App::keyboardLayoutMenu() {
  const int current = keyboard::layout();
  ui::Menu menu;
  menu.title = "Keyboard layout";
  for (int k = 0; k < xcore::keyLayoutCount(); ++k) {
    const bool active = k == current;
    const bool beta = k != 0;
    menu.add(xcore::keyLayout(k).name, active ? (beta ? "Active (Beta)" : "Active") : (beta ? "Beta" : ""));
  }
  menu.selected = current;
  const int i = runMenu(menu, "Select");
  if (i < 0 || i >= xcore::keyLayoutCount() || i == current) return;
  keyboard::setLayout(i);
  settings_.keyboardLayout = xcore::keyLayout(i).id;
  if (!storage::saveSettings(settings_)) {
    message("Keyboard layout", "Could not write the settings to the SD card. The layout is in use until XType restarts.");
  }
}

namespace {
std::string syncNotReadyLabel();  // defined with the sync screens below
}

// Note settings as a plain list. True if the home screen was asked for.
bool App::noteSettingsText() {
  const bool touch = hw::hasTouch();
  enum Action { Sync, Rename, Backlight, Home, Delete };
  int selected = 0;
  bool focusBack = false;
  for (;;) {
    if (noteName_.empty()) return false;
    const storage::NoteInfo info = storage::noteInfos({noteName_}).front();
    const uint32_t savedAt = info.savedAt ? info.savedAt : info.syncedAt;
    const size_t words = editor_.wordCount();
    ui::Menu menu;
    menu.title = noteName_;
    // A table at the top: when the note was last saved and last synced, and how
    // long it was each time.
    menu.addStat("Last saved", std::to_string(words) + (words == 1 ? " word" : " words"),
                 savedAt ? storage::formatWhen(savedAt, false) : storage::clockValid() ? "Not yet" : "Time not known");
    if (info.syncedAt) {
      menu.addStat("Last synced", std::to_string(info.syncedWords) + (info.syncedWords == 1 ? " word" : " words"),
                   storage::formatWhen(info.syncedAt, false));
    } else {
      menu.addStat("Last synced", "Not synced", " ");
    }
    std::vector<Action> actions;
    menu.add("Save / Sync", syncNotReadyLabel());
    actions.push_back(Sync);
    menu.add("Rename");
    actions.push_back(Rename);
    menu.add("Delete note");
    actions.push_back(Delete);
    if (hw::hasFrontlight()) {
      menu.add("Backlight", settings_.backlightOn && settings_.backlightBrightness > 0 ? "On" : "Off");
      actions.push_back(Backlight);
    }
    menu.add("Go home", {}, false, {}, false, true);
    actions.push_back(Home);
    menu.selected = selected < static_cast<int>(menu.items.size()) ? selected : 0;
    menu.backFocused = focusBack && menu.title != "XType";
    focusBack = false;
    bool longBack = false;
    const int i = runMenu(menu, "Select", nullptr, nullptr, &longBack);
    if (i < 0) return touch && longBack;  // a long press of the Home button goes home
    selected = i;
    switch (actions[static_cast<size_t>(i)]) {
      case Sync:
        if (syncNow()) focusBack = true;
        break;
      case Rename:
        renameNote();
        break;
      case Backlight:
        backlightOverlay();
        break;
      case Home:
        return true;
      case Delete:
        if (deleteNote()) return true;
        break;
    }
  }
}

bool App::noteSettings() {
  if (ui::plainUi()) return noteSettingsText();
  xcore::Canvas& c = hw::canvas();
  const bool touch = hw::hasTouch();
  int selected = 0;
  bool showFocus = !touch;

  for (;;) {
    if (noteName_.empty()) return false;
    const storage::NoteInfo info = storage::noteInfos({noteName_}).front();
    const uint32_t savedAt = info.savedAt ? info.savedAt : info.syncedAt;
    const size_t curWords = editor_.wordCount();

    ui::NoteSettingsState state;
    state.title = noteName_;
    state.savedWords = std::to_string(curWords) + (curWords == 1 ? " word" : " words");
    state.savedWhen =
        savedAt ? storage::formatWhen(savedAt, false) : (storage::clockValid() ? "Not yet" : "Time not known");
    state.syncedWords =
        info.syncedAt ? (std::to_string(info.syncedWords) + (info.syncedWords == 1 ? " word" : " words"))
                      : "Not synced";
    state.syncedWhen = info.syncedAt ? storage::formatWhen(info.syncedAt, false) : "";
    if (!storage::clockValid()) state.note = "The clock is set during a sync.";
    if (touch) {
      if (!state.note.empty()) state.note += "\n";
      state.note += "When you're viewing a note, a short press of the bottom button opens the note settings, "
                    "a long press brings you to the home menu.";
    }
    {
      if (!state.note.empty()) state.note += "\n";
      state.note += "Formatting, on a keyboard: Cmd/Ctrl + B bold, I italic, U underline. With Shift: 1 2 3 heading, "
                    "7 numbers, 8 bullets. Cmd/Ctrl + F toggles full screen; Cmd/Ctrl + H hides or shows the cursor.";
    }
    state.hasBacklight = hw::hasFrontlight();
    state.backlightOn = settings_.backlightOn && settings_.backlightBrightness > 0;
    state.selected = selected;
    state.showFocus = showFocus;

    ui::NoteSettingsAction chosen = ui::NoteSettingsAction::None;
    bool dirty = true;
    hw::Refresh mode = hw::Refresh::Clean;
    bool wasConnected = keyboard::connected();
    ui::NoteSettingsLayout layout;

    while (chosen == ui::NoteSettingsAction::None) {
      if (keyboard::connected() != wasConnected) {
        wasConnected = keyboard::connected();
        dirty = true;
      }
      if (dirty) {
        c.clear();
        drawStatus(noteName_.c_str());
        layout = ui::drawNoteSettingsScreen(c, state, !touch);
        drawControls("Back", "Select", true, nullptr);
        hw::show(mode);
        mode = hw::Refresh::Fast;
        dirty = false;
      }
      KeyEvent ev;
      hw::TouchEvent tev;
      uint32_t wait = 100;
      while (chosen == ui::NoteSettingsAction::None && nextEvent(ev, wait, touch ? &tev : nullptr)) {
        wait = 0;
        if (ev.key == Key::None && touch) {
          if (tev.holdMove || tev.holdEnd || tev.swipe) continue;
          int tx = 0, ty = 0;
          c.mapTouch(tev.nx, tev.ny, tx, ty);
          const int hit = layout.hitTest(tx, ty);
          if (hit >= 0) {
            showFocus = false;
            state.showFocus = false;
            if (hit < 3) selected = hit;
            chosen = layout.targets[static_cast<size_t>(hit)].action;
          }
          continue;
        }
        const int total = static_cast<int>(layout.targets.size());
        if ((isUp(ev) || ev.key == Key::Left) && total > 0) {
          selected = (selected + total - 1) % total;
          state.selected = selected;
          showFocus = true;
          state.showFocus = true;
          dirty = true;
        } else if ((isDown(ev) || ev.key == Key::Right) && total > 0) {
          selected = (selected + 1) % total;
          state.selected = selected;
          showFocus = true;
          state.showFocus = true;
          dirty = true;
        } else if (isSelect(ev) && !ev.repeat && total > 0) {
          if (selected >= total) selected = 0;
          chosen = layout.targets[static_cast<size_t>(selected)].action;
        } else if (isBack(ev) && !ev.repeat) {
          return ev.key == Key::BtnBackLong;
        } else if (isCmdChar(ev, 'o') && !ev.repeat) {
          rotateOrientation();
          mode = hw::Refresh::Clean;
          dirty = true;
        }
      }
    }

    switch (chosen) {
      case ui::NoteSettingsAction::None:
      case ui::NoteSettingsAction::Back:
        return false;
      case ui::NoteSettingsAction::Backlight:
        backlightOverlay();
        break;
      case ui::NoteSettingsAction::Sync:
        syncNow();
        break;
      case ui::NoteSettingsAction::Rename:
        renameNote();
        break;
      case ui::NoteSettingsAction::Home:
        return true;
    }
  }
}

void App::renameNote() {
  if (!saveNow()) return;  // the file must hold the text before it is moved
  rememberPosition();
  const std::string from = noteName_;
  ui::TextField field;
  field.maxLen = xcore::kMaxNoteNameLen;
  field.text = from;
  for (;;) {
    if (!textEntry("Rename note", "Edit the name and press Enter.", field, "Rename")) return;
    const std::string to = xcore::sanitizeNoteName(field.text);
    if (to.empty()) {
      message("Name not usable", "Use letters, digits, spaces or simple punctuation in the name.");
      continue;
    }
    if (to == from) return;
    // The card's file names ignore case, so a change of capitals alone is the same file.
    const bool sameFile = strcasecmp(to.c_str(), from.c_str()) == 0;
    if (!sameFile && storage::noteExists(to)) {
      message("Name already used", "Another note already has that name. Pick a different one.");
      continue;
    }
    if (!storage::renameNote(from, to)) {
      message("Could not rename", "The SD card refused the new name. The note keeps its old name.");
      return;
    }
    drive::noteRenamed(from, to);
    nextcloud::noteRenamed(from, to);
    noteName_ = to;
    settings_.lastNote = to;
    for (std::string& r : settings_.recent) {
      if (r == from) r = to;
    }
    storage::saveSettings(settings_);
    return;
  }
}

bool App::deleteNote() {
  const std::string name = noteName_;
  if (name.empty()) return false;
  const std::string body =
      "Delete \"" + name +
      "\"?\n\nIf you've already synced the note, deleting it here only deletes it from the device, not from "
      "Google Drive or Nextcloud.";
  if (!confirmAction("Are you sure?", "Yes, delete it", nullptr, body)) return false;
  if (!storage::deleteNote(name)) {
    message("Could not delete", "The note could not be removed from the SD card.");
    return false;
  }
  drive::noteDeleted(name);
  nextcloud::noteDeleted(name);
  settings_.recent.erase(std::remove(settings_.recent.begin(), settings_.recent.end(), name),
                         settings_.recent.end());
  if (settings_.lastNote == name) {
    settings_.lastNote.clear();
    settings_.cursor = 0;
  }
  storage::saveSettings(settings_);
  infoPending_ = false;
  saveFailed_ = false;
  closeNote();
  return true;
}

void App::newNote() {
  // A free "Untitled N" name, offered so a note can be started without typing one.
  std::string fallback;
  for (int n = 1; n < 1000; ++n) {
    fallback = "Untitled " + std::to_string(n);
    if (!storage::noteExists(fallback)) break;
  }
  char prompt[160];
  snprintf(prompt, sizeof(prompt), "Type a name and press Enter. Leave it empty to use \"%s\".", fallback.c_str());

  ui::TextField field;
  field.maxLen = xcore::kMaxNoteNameLen;
  bool asMarkdown = settings_.markdownFormat;
  int selected = 0;  // 0 = Create (default), 1 = File format

  xcore::Canvas& c = hw::canvas();
  const bool touch = hw::hasTouch();
  bool oskOpen = touch && !keyboard::connected();
  ui::TouchKeyboard osk;
  bool dirty = true;
  hw::Refresh mode = hw::Refresh::Clean;
  bool wasConnected = keyboard::connected();
  ui::TextEntryLayout layout;
  ui::TextEntryListLayout listLayout;

  auto tryCreate = [&]() -> bool {
    std::string name = xcore::sanitizeNoteName(field.text);
    if (field.text.empty()) name = fallback;
    if (name.empty()) {
      message("Name not usable", "Use letters, digits, spaces or simple punctuation in the name.");
      mode = hw::Refresh::Clean;
      dirty = true;
      return false;
    }
    if (storage::noteExists(name)) {
      message("Name already used", "A note with that name already exists. Pick another name, or open the existing "
                                   "note from \"All notes\".");
      mode = hw::Refresh::Clean;
      dirty = true;
      return false;
    }
    if (!closeNoteSafely()) return true;  // exit New note if current note could not be saved
    if (!storage::createNote(name, asMarkdown)) {
      message("Could not create note", "Writing to the SD card failed. Check that the card is seated and not full.");
      return true;
    }
    storage::recordSaved(name, 0, storage::now());
    wantEditor_ = openNote(name, 0);
    return true;
  };

  for (;;) {
    if (keyboard::connected() != wasConnected) {
      wasConnected = keyboard::connected();
      dirty = true;
    }
    if (dirty) {
      c.clear();
      drawStatus("New note", nullptr, touch, oskOpen, touch);
      layout = ui::drawTextEntry(c, nullptr, prompt, field, nullptr, !touch);
      const char* fmtVal = asMarkdown ? "Markdown (.md)" : "Rich Text (.rtf)";
      listLayout = ui::drawTextEntryList(c, layout.actionsY, selected, "Create", "File format", fmtVal, !touch);
      if (touch) {
        if (oskOpen) osk.draw(c);
      } else {
        drawControls("Cancel", selected == 0 ? "Create" : "Change", true, nullptr);
      }
      hw::show(mode);
      mode = hw::Refresh::Fast;
      dirty = false;
    }
    KeyEvent ev;
    hw::TouchEvent tev;
    uint32_t wait = 100;
    while (nextEvent(ev, wait, touch ? &tev : nullptr)) {
      wait = 0;
      if (ev.key == Key::None && touch) {
        if (tev.holdMove || tev.holdEnd || tev.swipe) continue;
        int tx = 0, ty = 0;
        c.mapTouch(tev.nx, tev.ny, tx, ty);
        if (ty < ui::statusBarHeight()) {
          if (ui::hitTestKeyboardToggle(c, tx, ty)) {
            oskOpen = !oskOpen;
            mode = hw::Refresh::Page;
            dirty = true;
          } else if (tx < 80) {
            return;
          }
          continue;
        }
        if (oskOpen && ty >= osk.top(c)) {
          const ui::OskResult res = osk.hitTest(c, tx, ty);
          if (res.action == ui::OskAction::Char) {
            dirty = field.insert(res.ch) || dirty;
          } else if (res.action == ui::OskAction::Backspace) {
            dirty = field.backspace() || dirty;
          } else if (res.action == ui::OskAction::Enter) {
            if (selected == 1) {
              asMarkdown = !asMarkdown;
              dirty = true;
            } else if (tryCreate()) {
              return;
            }
          } else if (res.action == ui::OskAction::Tab) {
            dirty = field.insert(' ') || dirty;
          } else if (res.action == ui::OskAction::StateChanged) {
            mode = hw::Refresh::Page;
            dirty = true;
          }
          continue;
        }
        const int hitRow = listLayout.hitTestRow(tx, ty);
        if (hitRow == 0) {
          selected = 0;
          if (tryCreate()) return;
          continue;
        }
        if (hitRow == 1) {
          selected = 1;
          asMarkdown = !asMarkdown;
          dirty = true;
          continue;
        }
        if (!oskOpen && tx >= layout.boxX && tx < layout.boxX + layout.boxW && ty >= layout.boxY &&
            ty < layout.boxY + layout.boxH) {
          oskOpen = true;
          mode = hw::Refresh::Page;
          dirty = true;
        }
        continue;
      }
      if (ev.key == Key::Char && !ev.ctrl && !ev.alt) {
        if (ev.ch) {
          dirty = field.insert(ev.ch) || dirty;
        } else {
          char plain[2];
          const size_t n = xcore::asciiFold(ev.cp, plain);
          for (size_t k = 0; k < n; ++k) dirty = field.insert(plain[k]) || dirty;
        }
      } else if (ev.key == Key::Backspace) {
        dirty = field.backspace() || dirty;
      } else if (isDown(ev)) {
        if (selected != 1) {
          selected = 1;
          dirty = true;
        }
      } else if (isUp(ev)) {
        if (selected != 0) {
          selected = 0;
          dirty = true;
        }
      } else if (isSelect(ev) && !ev.repeat) {
        if (selected == 1) {
          asMarkdown = !asMarkdown;
          dirty = true;
        } else if (tryCreate()) {
          return;
        }
      } else if (isBack(ev) && !ev.repeat) {
        return;
      } else if (isCmdChar(ev, 'o') && !ev.repeat) {
        rotateOrientation();
        mode = hw::Refresh::Clean;
        dirty = true;
      }
    }
  }
}

void App::openNoteMenu() {
  const std::vector<std::string> names = storage::listNotes();
  if (names.empty()) {
    message("No notes yet", "Choose \"New note\" to start writing.");
    return;
  }
  const std::vector<storage::NoteInfo> infos = storage::noteInfos(names);
  ui::Menu menu;
  menu.title = "All notes";
  for (size_t k = 0; k < names.size(); ++k) {
    storage::NoteInfo info = infos[k];
    if (names[k] == noteName_) info.words = static_cast<uint32_t>(editor_.wordCount());
    menu.add(names[k], storage::noteIsMarkdown(names[k]) ? ".md" : ".rtf", true, formatNoteDetail(info));
    if (names[k] == noteName_) menu.selected = static_cast<int>(k);
  }
  const int i = runMenu(menu, "Open");
  if (i < 0) return;
  const std::string& name = names[static_cast<size_t>(i)];
  if (name == noteName_) {
    wantEditor_ = true;
    return;
  }
  if (!closeNoteSafely()) return;
  wantEditor_ = openNote(name, 0);
}

// --- Bluetooth ---------------------------------------------------------------------------

void App::bluetoothMenu() {
  struct BtGuard {
    bool& flag;
    BtGuard(bool& f) : flag(f) { flag = true; }
    ~BtGuard() { flag = false; }
  } guard(inBluetoothMenu_);
  if (!keyboard::running() && keyboard::hasPairedDevices()) {
    keyboard::begin();
  }
  struct BtAction {
    enum class Kind { Connected, Switch, Pair, Layout, Forget };
    Kind kind;
    std::string addr;
    std::string name;
  };
  int selected = -1;  // -1: the first row that does something
  for (;;) {
    ui::Menu menu;
    menu.title = "Keyboard";
    std::vector<BtAction> actions;
    bool lastConn = false;
    std::string lastAddr;
    std::string lastBadge;
    int firstAction = 0;

    auto populate = [&](ui::Menu& m) {
      m.items.clear();
      actions.clear();
      const uint8_t paired = BleHid.pairedCount();
      const bool isConn = BleHid.isConnected();
      const char* rawAddr = isConn ? BleHid.connectedAddr() : nullptr;
      const std::string curAddr = rawAddr ? rawAddr : "";
      const std::string status = bluetoothStatus();
      // The keyboard in use heads the list, with a checkmark. With none
      // connected, a line above the list says how things stand.
      firstAction = 0;
      m.body.clear();
      if (isConn) {
        m.add(status, "Connected");
        m.items.back().check = true;
        actions.push_back({BtAction::Kind::Connected, curAddr, status});
        firstAction = 1;
      } else if (status == "Searching...") {
        m.body = "Searching for a paired keyboard...";
      } else {
        m.body = paired > 0 ? "Bluetooth is off." : "No keyboard is paired.";
      }

      for (uint8_t k = 0; k < paired; ++k) {
        const auto& p = BleHid.paired(k);
        const std::string name = p.name[0] ? p.name : p.addr;
        if (!isConn || curAddr != p.addr) {
          m.add("Switch to " + name);
          m.items.back().icon = ui::RowIcon::Switch;
          actions.push_back({BtAction::Kind::Switch, p.addr, name});
        }
      }

      // The two rows that open something, each in a rectangle of its own;
      // the saved keyboards are listed above (to switch to) and below (to forget).
      m.add("Pair a new keyboard", {}, false, {}, true);
      m.items.back().boxed = true;
      actions.push_back({BtAction::Kind::Pair, {}, {}});

      // Which country's arrangement of the keys it has (also in Settings).
      m.add("Keyboard layout", xcore::keyLayout(keyboard::layout()).name, false, {}, true);
      m.items.back().boxed = true;
      actions.push_back({BtAction::Kind::Layout, {}, {}});

      for (uint8_t k = 0; k < paired; ++k) {
        const auto& p = BleHid.paired(k);
        const std::string name = p.name[0] ? p.name : p.addr;
        m.add("Forget " + name);
        m.items.back().icon = ui::RowIcon::Trash;
        actions.push_back({BtAction::Kind::Forget, p.addr, name});
      }

      if (m.selected >= static_cast<int>(m.items.size())) m.selected = 0;
      lastConn = isConn;
      lastAddr = curAddr;
      lastBadge = status;
    };

    populate(menu);
    menu.selected = (selected >= 0 && selected < static_cast<int>(menu.items.size())) ? selected : firstAction;
    const int i = runMenu(menu, "Select", nullptr, [&](ui::Menu& m) {
      const bool conn = BleHid.isConnected();
      const char* rawAddr = conn ? BleHid.connectedAddr() : nullptr;
      const std::string addr = rawAddr ? rawAddr : "";
      const std::string status = bluetoothStatus();
      if (conn != lastConn || addr != lastAddr || status != lastBadge) {
        // A keyboard came or went: the rows change, so the selection goes to
        // the first one that does something.
        populate(m);
        m.selected = firstAction;
        return true;
      }
      return false;
    });
    if (i < 0) return;
    selected = i;
    const BtAction& act = actions[static_cast<size_t>(i)];
    switch (act.kind) {
      case BtAction::Kind::Connected:
        break;  // the keyboard in use: nothing to do
      case BtAction::Kind::Switch:
        bluetoothSwitch(act.addr, act.name);
        selected = -1;
        break;
      case BtAction::Kind::Pair:
        bluetoothPair();
        selected = -1;
        break;
      case BtAction::Kind::Layout:
        keyboardLayoutMenu();
        break;
      case BtAction::Kind::Forget:
        if (confirmAction("Forget \"" + act.name + "\"?", "Forget",
                          "Are you sure? You will need to pair it again.")) {
          BleHid.forget(act.addr.c_str());
          if (hw::hasTouch() && BleHid.pairedCount() == 0) {
            for (int tries = 0; tries < 20 && !keyboard::end(); ++tries) delay(50);
          }
          selected = -1;
        }
        break;
    }
  }
}

void App::bluetoothSwitch(const std::string& addr, const std::string& name) {
  if (BleHid.isRunning() && BleHid.isConnected() && strcmp(BleHid.connectedAddr(), addr.c_str()) == 0) return;

  std::string progBody =
      "Connecting to " + name + "...\n\nMake sure it is turned on and awake.\n\nPress Back to cancel.";
  progress("Connecting...", progBody.c_str());

  if (!BleHid.isRunning() && !keyboard::begin()) {
    message("Bluetooth is off", "Bluetooth could not be started. Restart the device and try again.");
    return;
  }
  BleHid.prioritizeBond(addr.c_str());
  if (!BleHid.connect(addr.c_str())) {
    message("Could not switch keyboard", "Could not start the connection. Try again.");
    return;
  }

  const uint32_t start = millis();
  bool ok = false;
  bool cancelled = false;
  char why[48] = "";
  while (millis() - start < kSwitchTimeoutMs) {
    keyboard::poll();
    uint32_t passkey = 0;
    if (BleHid.takePairingPasskey(passkey)) {
      char body[200];
      snprintf(body, sizeof(body), "On %s, type\n\n%06u\n\nand press Enter.", name.c_str(),
               static_cast<unsigned>(passkey));
      progress("Connecting...", body);
    }
    if (BleHid.isConnected() && strcmp(BleHid.connectedAddr(), addr.c_str()) == 0) {
      ok = true;
      break;
    }
    if (BleHid.takeConnectFailure(why, sizeof(why))) break;
    if (backPressed()) {
      cancelled = true;
      break;
    }
    delay(30);
  }
  lastInputMs_ = millis();
  if (ok) {
    const std::string body =
        "Switched to " + name + ". It will reconnect automatically whenever it is on and in range.";
    message("Keyboard connected", body.c_str());
  } else if (!cancelled) {
    std::string body =
        "Could not connect to " + name +
        ".\n\nMake sure it is turned on, press a key on it to wake it up, and make sure it isn't connected to another "
        "device—then try again.";
    if (why[0]) body += std::string("\n\nReason: ") + why;
    message("Could not switch keyboard", body.c_str());
  }
}

void App::bluetoothPair() {
  if (!BleHid.isRunning()) {
    progress("Pair a keyboard", "Starting Bluetooth...");
    if (!keyboard::begin()) {
      message("Bluetooth is off", "Bluetooth could not be started. Restart the device and try again.");
      return;
    }
  }
  // Scanning and pairing allocate from the same heap the open note occupies;
  // give it back for the duration.
  suspendNote();
  struct Resume {
    App* app;
    ~Resume() { app->resumeNote(); }
  } resume{this};
  constexpr uint32_t kScanMs = 15000;
  BleHid.startScan(kScanMs);
  struct SeenDev {
    std::string addr;
    std::string name;
    bool hid = false;
  };
  std::vector<SeenDev> seen;
  std::vector<std::string> addrs;
  ui::Menu menu;
  menu.title = "Pair a keyboard";
  menu.badge = "Scanning...";
  menu.body = "Scanning for nearby Bluetooth keyboards...";
  auto rebuild = [&](ui::Menu& m) {
    if (!BleHid.isScanning()) BleHid.startScan(kScanMs);  // keep looking while this screen is open
    freeink::DiscoveredDevice snap[freeink::BleKeyboardHost::kMaxDiscovered];
    const uint8_t n = BleHid.copyDevices(snap, freeink::BleKeyboardHost::kMaxDiscovered);
    bool changed = false;
    for (uint8_t k = 0; k < n; ++k) {
      const freeink::DiscoveredDevice& d = snap[k];
      if (!d.connectable) continue;
      size_t at = 0;
      while (at < seen.size() && seen[at].addr != d.addr) ++at;
      if (at == seen.size()) {
        seen.push_back({d.addr, d.name, d.hid});
        changed = true;
      } else {
        if ((d.hasName || seen[at].name == seen[at].addr) && d.name[0] && seen[at].name != d.name) {
          seen[at].name = d.name;  // the name can arrive after the address
          changed = true;
        }
        if (d.hid && !seen[at].hid) {
          seen[at].hid = true;
          changed = true;
        }
      }
    }
    if (!changed) return false;

    std::string prevAddr;
    bool keepSelection = false;
    if (m.selected >= 0 && static_cast<size_t>(m.selected) < addrs.size()) {
      prevAddr = addrs[static_cast<size_t>(m.selected)];
      keepSelection = (m.selected > 0) || m.items[static_cast<size_t>(m.selected)].value == "keyboard";
    }

    addrs.clear();
    m.items.clear();
    for (int pass = 0; pass < 2; ++pass) {
      const bool wantHid = (pass == 0);
      for (const SeenDev& d : seen) {
        if (d.hid != wantHid) continue;
        addrs.push_back(d.addr);
        m.add(d.name, d.hid ? "keyboard" : "");
      }
    }
    m.badge = "Scanning...";
    m.body = m.items.empty() ? "Scanning for nearby Bluetooth keyboards..." : "";
    m.selected = 0;
    if (keepSelection) {
      for (size_t idx = 0; idx < addrs.size(); ++idx) {
        if (addrs[idx] == prevAddr) {
          m.selected = static_cast<int>(idx);
          break;
        }
      }
    }
    return true;
  };
  rebuild(menu);
  const int i = runMenu(menu, "Pair", "Put the keyboard in pairing mode.", rebuild);
  if (i < 0 || static_cast<size_t>(i) >= addrs.size()) {
    BleHid.stopScan();
    BleHid.releaseScanResults();
    return;
  }
  const std::string addr = addrs[static_cast<size_t>(i)];
  const std::string name = menu.items[static_cast<size_t>(i)].label;

  char body[200];
  snprintf(body, sizeof(body),
           "Connecting to %s...\n\nIf the keyboard needs a code, it will be shown here.\n\nPress Back to cancel.",
           name.c_str());
  progress("Connecting...", body);
  BleHid.stopScan();
  if (!BleHid.connect(addr.c_str())) {
    BleHid.releaseScanResults();
    message("Pairing failed", "Could not start the connection. Try again.");
    return;
  }
  const uint32_t start = millis();
  bool ok = false;
  char why[48] = "";
  while (millis() - start < kPairTimeoutMs) {
    keyboard::poll();
    uint32_t passkey = 0;
    if (BleHid.takePairingPasskey(passkey)) {
      snprintf(body, sizeof(body), "On %s, type\n\n%06u\n\nand press Enter.", name.c_str(), static_cast<unsigned>(passkey));
      progress("Connecting...", body);
    }
    if (BleHid.isConnected()) {
      ok = true;
      break;
    }
    if (BleHid.takeConnectFailure(why, sizeof(why))) break;
    if (backPressed()) break;
    delay(30);
  }
  lastInputMs_ = millis();
  BleHid.releaseScanResults();
  if (ok) {
    snprintf(body, sizeof(body), "%s is paired. It will reconnect by itself whenever it is on and in range.", name.c_str());
    message("Keyboard connected", body);
  } else {
    snprintf(body, sizeof(body), "Could not pair with %s%s%s. Make sure it is still in pairing mode and try again.",
             name.c_str(), why[0] ? ": " : "", why);
    message("Pairing failed", body);
  }
}

// --- Wi-Fi -----------------------------------------------------------------------------

// The Wi-Fi page: active network, switching saved networks, forgetting one, and finding a new one.
void App::wifiMenu() {
  struct WifiAction {
    enum class Kind { Active, Switch, Find, Forget };
    Kind kind;
    storage::WifiCredential cred;
  };
  int selected = -1;  // -1: the first row that does something
  for (;;) {
    const std::vector<storage::WifiCredential> saved = storage::loadWifi();
    ui::Menu menu;
    menu.title = "Wi-Fi";
    std::vector<WifiAction> actions;
    int firstAction = 0;
    if (!saved.empty()) {
      // The network in use heads the list, with a checkmark.
      menu.add(saved[0].ssid, "Active");
      menu.items.back().check = true;
      actions.push_back({WifiAction::Kind::Active, saved[0]});
      firstAction = 1;
      for (size_t k = 1; k < saved.size(); ++k) {
        menu.add("Switch to " + saved[k].ssid);
        menu.items.back().icon = ui::RowIcon::Switch;
        actions.push_back({WifiAction::Kind::Switch, saved[k]});
      }
    }
    // As on the Keyboard page: the row that opens something in a rectangle,
    // the saved networks above it (to switch to) and below it (to forget).
    menu.add("Find a network", {}, false, {}, true);
    menu.items.back().boxed = true;
    actions.push_back({WifiAction::Kind::Find, {}});
    for (size_t k = 0; k < saved.size(); ++k) {
      menu.add("Forget " + saved[k].ssid);
      menu.items.back().icon = ui::RowIcon::Trash;
      actions.push_back({WifiAction::Kind::Forget, saved[k]});
    }
    menu.selected = (selected >= 0 && selected < static_cast<int>(menu.items.size())) ? selected : firstAction;
    char note[72];
    if (saved.empty()) {
      snprintf(note, sizeof(note), "No network saved yet.");
    } else {
      snprintf(note, sizeof(note), "%d of %d networks saved. Used only when you sync.", static_cast<int>(saved.size()),
               storage::kMaxWifiNetworks);
    }
    const int i = runMenu(menu, "Select", note);
    if (i < 0) return;
    selected = i;
    const WifiAction& act = actions[static_cast<size_t>(i)];
    switch (act.kind) {
      case WifiAction::Kind::Active:
        break;  // the network in use: nothing to do
      case WifiAction::Kind::Switch:
        wifiSwitch(act.cred);
        selected = -1;
        break;
      case WifiAction::Kind::Find:
        wifiSetup();
        selected = -1;
        break;
      case WifiAction::Kind::Forget:
        if (confirmAction("Forget \"" + act.cred.ssid + "\"?", "Forget",
                          "Are you sure? Its password will be removed.")) {
          storage::forgetWifi(act.cred.ssid);
          selected = -1;
        }
        break;
    }
  }
}

void App::wifiSwitch(const storage::WifiCredential& cred) {
  const std::string prog = "Connecting to \"" + cred.ssid + "\"...\n\nPress Back to cancel.";
  const bool wasFailed = saveFailed_;
  progress("Connecting...", prog.c_str());
  suspendNote();
  if (!wasFailed && saveFailed_) progress("Connecting...", prog.c_str());
  const net::ConnectResult r = net::connect(cred.ssid, cred.password, kWifiSwitchTimeoutMs, backPressed);
  lastInputMs_ = millis();
  net::off();
  resumeNote();
  switch (r) {
    case net::ConnectResult::Connected: {
      storage::rememberWifi(cred);
      const std::string body = "Switched to \"" + cred.ssid + "\". XType will use it first when you sync.";
      message("Wi-Fi switched", body.c_str());
      break;
    }
    case net::ConnectResult::NotFound: {
      storage::rememberWifi(cred);
      const std::string body = "Set \"" + cred.ssid +
                               "\" as your preferred network, though it isn't in range right now.\n\nTurn it on or "
                               "move closer before syncing.";
      message("Wi-Fi preference updated", body.c_str());
      break;
    }
    case net::ConnectResult::WrongPassword: {
      const std::string body =
          "\"" + cred.ssid +
          "\" rejected the saved password.\n\nForget it under Wi-Fi and add it again using Find a network.";
      message("Wrong Wi-Fi password", body.c_str());
      break;
    }
    case net::ConnectResult::Timeout: {
      storage::rememberWifi(cred);
      const std::string body = "Set \"" + cred.ssid +
                               "\" as your preferred network, though connecting timed out.\n\nMove closer to the "
                               "router or restart your hotspot before syncing.";
      message("Wi-Fi preference updated", body.c_str());
      break;
    }
    case net::ConnectResult::Cancelled:
      break;
  }
}

void App::wifiSetup() {
  const bool wasFailed = saveFailed_;
  progress("Wi-Fi", "Looking for networks...");
  suspendNote();  // the Wi-Fi stack needs the memory the note buffer uses
  if (!wasFailed && saveFailed_) progress("Wi-Fi", "Looking for networks...");
  const std::vector<net::Network> nets = net::scan();
  lastInputMs_ = millis();
  if (nets.empty()) {
    net::off();
    resumeNote();
    message("Wi-Fi", "No networks found. Turn on your phone's hotspot and try again.");
    return;
  }
  ui::Menu menu;
  menu.title = "Choose a network";
  for (const auto& n : nets) menu.add(n.ssid, n.open ? "open" : "");
  const int i = runMenu(menu, "Connect");
  if (i < 0) {
    net::off();
    resumeNote();
    return;
  }
  const net::Network& chosen = nets[static_cast<size_t>(i)];
  ui::TextField field;
  field.maxLen = 63;  // WPA2 passphrase limit
  if (!chosen.open) {
    char prompt[120];
    snprintf(prompt, sizeof(prompt), "Password for \"%s\". It is shown as you type.", chosen.ssid.c_str());
    if (!textEntry("Wi-Fi password", prompt, field, "Connect")) {
      net::off();
      resumeNote();
      return;
    }
  }
  char body[160];
  snprintf(body, sizeof(body), "Connecting to \"%s\"...\n\nPress Back to cancel.", chosen.ssid.c_str());
  progress("Connecting...", body);
  const net::ConnectResult r = net::connect(chosen.ssid, field.text, kWifiTimeoutMs, backPressed);
  lastInputMs_ = millis();
  net::off();  // only needed while syncing
  resumeNote();
  switch (r) {
    case net::ConnectResult::Connected:
      storage::rememberWifi({chosen.ssid, field.text});
      snprintf(body, sizeof(body), "Connected to \"%s\". XType will use it when you sync, and stays offline otherwise.",
               chosen.ssid.c_str());
      message("Wi-Fi saved", body);
      break;
    case net::ConnectResult::WrongPassword:
      message("Wi-Fi", "The network rejected the password. Check it and try again.");
      break;
    case net::ConnectResult::NotFound:
      message("Wi-Fi", "The network disappeared before the connection completed. Move closer and try again.");
      break;
    case net::ConnectResult::Timeout:
      message("Wi-Fi", "Connecting took too long. Check the password and signal, then try again.");
      break;
    case net::ConnectResult::Cancelled:
      break;
  }
}

// --- Sync ------------------------------------------------------------------------------

namespace {

constexpr const char* kSyncGoogle = "google";
constexpr const char* kSyncNextcloud = "nextcloud";

// Which provider "Sync now" and a note's "Save / Sync" use. Nothing here talks
// to the network; a sync only ever starts from one of those two button presses.
bool nextcloudActive() { return storage::syncService() == kSyncNextcloud; }

// Empty when the selected provider is ready, otherwise the short note shown
// beside Save / Sync.
std::string syncNotReadyLabel() {
  if (nextcloudActive()) return nextcloud::configured() ? "" : "Not set up";
  return drive::signedIn() ? "" : "Not signed in";
}

}  // namespace

void App::status(const char* line) { progress(syncTitle_.c_str(), line); }

bool App::cancelled() { return backPressed(); }

void App::showSignIn(const char* url, const char* userCode) {
  // Version 6 at low error correction holds 134 bytes, enough for any verification URL.
  constexpr uint8_t kVersion = 6;
  static uint8_t modules[211];  // qrcode_getBufferSize(6) = 211
  static QRCode qr;
  xcore::Canvas& c = hw::canvas();
  c.clear();
  drawStatus("XType");
  if (strlen(url) <= 134 && qrcode_getBufferSize(kVersion) <= sizeof(modules) &&
      qrcode_initText(&qr, modules, kVersion, ECC_LOW, url) == 0) {
    char body[200];
    snprintf(body, sizeof(body), "Scan this with your phone (or open %s), sign in to Google, and enter this code:",
             url + (strncmp(url, "https://", 8) == 0 ? 8 : 0));
    ui::drawQr(c, "Sign in to Google", body, userCode, qr.size,
               [](void* ctx, int x, int y) {
                 return qrcode_getModule(static_cast<QRCode*>(ctx), static_cast<uint8_t>(x), static_cast<uint8_t>(y));
               },
               &qr);
  } else {
    char body[240];
    snprintf(body, sizeof(body), "On your phone, open\n%s\nsign in to Google, and enter this code:\n\n%s", url, userCode);
    ui::drawMessage(c, "Sign in to Google", body);
  }
  ui::drawHintBar(c, "Waiting for approval...   Back: cancel");
  hw::show(hw::Refresh::Clean);
  hw::parkPanel();  // the wait for approval that follows does not run idle()
}

// Sync / Save, from the home screen: sync now with the chosen service, open
// its settings, or share files with a browser. The radio is used only for the
// duration of an action started here.
void App::syncMenu() {
  enum class SyncAction { SyncNow, Settings, ShareHotspot, ShareNetwork };
  int selected = 0;
  bool focusBack = false;
  const std::string hotspotName = storage::hotspot().name;
  for (;;) {
    const bool useNextcloud = nextcloudActive();
    const bool nextcloudReady = nextcloud::configured();
    const bool signedIn = drive::signedIn();
    const std::vector<storage::WifiCredential> savedWifi = storage::loadWifi();
    ui::Menu menu;
    menu.title = "Sync / Save";
    std::vector<SyncAction> actions;
    std::string syncDetail;
    if (useNextcloud) {
      if (!nextcloudReady) {
        syncDetail = "Nextcloud is not set up";
      } else {
        const uint32_t lastSync = nextcloud::lastSyncedAt();
        const std::string when = lastSync != 0 ? storage::formatWhen(lastSync, true) : std::string();
        syncDetail = when.empty() ? "Nextcloud: not synced yet" : "Nextcloud: last synced " + when;
      }
    } else if (signedIn) {
      const uint32_t lastSync = drive::lastSyncedAt();
      if (lastSync != 0) {
        const std::string when = storage::formatWhen(lastSync, true);
        if (!when.empty()) syncDetail = "Last synced: " + when;
      }
      if (syncDetail.empty()) syncDetail = "Not yet synced";
    } else {
      syncDetail = "Sign in to connect Google Drive";
    }
    syncDetail += "\nWi-Fi: ";
    syncDetail += savedWifi.empty() ? "Not set up" : savedWifi.front().ssid;
    menu.add("Sync now", {}, false, syncDetail);
    menu.items.back().syncCard = true;
    menu.items.back().cardIcon = useNextcloud ? ui::CardIcon::Nextcloud : ui::CardIcon::Drive;
    actions.push_back(SyncAction::SyncNow);
    const size_t conflictCount = nextcloud::conflicts().size();
    std::string settingsDetail = std::string("Service: ") + (useNextcloud ? "Nextcloud Notes" : "Google Drive") + "\n";
    if (conflictCount > 0) {
      settingsDetail += std::to_string(conflictCount) +
                        (conflictCount == 1 ? " conflict needs attention" : " conflicts need attention");
    } else {
      settingsDetail += "Choose service or disconnect";
    }
    menu.add("Sync settings", {}, false, settingsDetail);
    menu.items.back().syncCard = true;
    menu.items.back().cardIcon = useNextcloud ? ui::CardIcon::Nextcloud : ui::CardIcon::Drive;
    actions.push_back(SyncAction::Settings);
    // The notes (and the card's books) in a computer's browser. A card each,
    // like the one above: which Wi-Fi network it is, and who joins it.
    menu.add("Share by hotspot", {}, false, "Wi-Fi: " + hotspotName + "\nYour computer joins it");
    menu.items.back().syncCard = true;
    menu.items.back().cardIcon = ui::CardIcon::Hotspot;
    actions.push_back(SyncAction::ShareHotspot);
    menu.add("Share over Wi-Fi", {}, false,
             savedWifi.empty() ? std::string("Wi-Fi: Not set up\nAdd a network first")
                               : "Wi-Fi: " + savedWifi.front().ssid + "\nThe device joins it");
    menu.items.back().syncCard = true;
    menu.items.back().cardIcon = ui::CardIcon::HomeWifi;
    actions.push_back(SyncAction::ShareNetwork);
    menu.selected = selected < static_cast<int>(menu.items.size()) ? selected : 0;
    menu.backFocused = focusBack;
    focusBack = false;
    const char* note;
    if (useNextcloud) {
      note = nextcloudReady ? "Sync now uploads changes to Nextcloud Notes. Wi-Fi stays off otherwise."
                            : "Set up Nextcloud from the Share page, or pick Google Drive in Sync settings.";
    } else {
      note = signedIn ? "Sync now uploads changes to Google Drive. Wi-Fi stays off otherwise."
                      : "Sync now asks you to sign in to Google.";
    }
    const int i = runMenu(menu, "Select", note);
    if (i < 0) return;
    selected = i;
    switch (actions[static_cast<size_t>(i)]) {
      case SyncAction::Settings:
        syncSettings();
        selected = 0;
        break;
      case SyncAction::ShareHotspot:
        shareFiles(true);
        break;
      case SyncAction::ShareNetwork:
        shareFiles(false);
        break;
      case SyncAction::SyncNow:
        // Not connected: the sync itself shows the sign-in screen or setup help.
        if (syncNow()) focusBack = true;
        break;
    }
  }
}

// The provider used by Sync now, and the way to disconnect either service.
// Saving Nextcloud credentials happens in the browser Share page and never
// starts an upload.
void App::syncSettings() {
  enum class SettingsAction { Google, Nextcloud, Conflicts, DisconnectGoogle, ForgetNextcloud };
  for (;;) {
    ui::Menu menu;
    menu.title = "Sync settings";
    std::vector<SettingsAction> actions;
    const bool googleActive = storage::syncService() == kSyncGoogle;
    const bool nextcloudReady = nextcloud::configured();
    menu.add("Google Drive", googleActive ? "Active" : "Use");
    actions.push_back(SettingsAction::Google);
    menu.add("Nextcloud Notes", !googleActive && nextcloudReady ? "Active" : nextcloudReady ? "Use" : "Not set up");
    actions.push_back(SettingsAction::Nextcloud);
    const size_t conflictCount = nextcloud::conflicts().size();
    if (conflictCount > 0) {
      menu.add("Conflicts", std::to_string(conflictCount) + (conflictCount == 1 ? " note" : " notes"));
      actions.push_back(SettingsAction::Conflicts);
    }
    if (drive::signedIn()) {
      menu.add("Disconnect Google Drive");
      menu.items.back().stippleSelect = true;
      actions.push_back(SettingsAction::DisconnectGoogle);
    }
    if (!storage::loadNextcloudPassword().empty()) {
      menu.add("Forget Nextcloud password");
      menu.items.back().stippleSelect = true;
      actions.push_back(SettingsAction::ForgetNextcloud);
    }
    const int i = runMenu(menu, "Select", "The chosen service is used by Sync now and Save / Sync.");
    if (i < 0) return;
    switch (actions[static_cast<size_t>(i)]) {
      case SettingsAction::Google:
        if (!googleActive && !storage::setSyncService(kSyncGoogle)) {
          message("Sync settings", "Could not write /XType/config.json on the SD card.");
          continue;
        }
        return;
      case SettingsAction::Nextcloud:
        if (!nextcloudReady) {
          message("Nextcloud is not set up",
                  "Start Share by hotspot or Share over Wi-Fi on this device, open the address it shows in a "
                  "browser, choose Nextcloud, and enter the server address, user name and app password. Saving "
                  "them does not upload anything.");
          continue;
        }
        if (googleActive && !storage::setSyncService(kSyncNextcloud)) {
          message("Sync settings", "Could not write /XType/config.json on the SD card.");
          continue;
        }
        return;
      case SettingsAction::Conflicts:
        conflictsMenu();
        continue;
      case SettingsAction::DisconnectGoogle: {
        ui::Menu confirm;
        confirm.title = "Disconnect Google Drive?";
        confirm.add("Cancel");
        confirm.add("Disconnect");
        if (runMenu(confirm, "Select", "Notes already in Drive stay there.") != 1) continue;
        drive::signOut();
        message("Google Drive disconnected",
                "The next Google sync asks you to sign in, and you can choose a different Google account then. Every "
                "note is uploaded to that account. Files already in the old account's Drive stay where they are.");
        continue;
      }
      case SettingsAction::ForgetNextcloud: {
        ui::Menu confirm;
        confirm.title = "Forget Nextcloud password?";
        confirm.add("Cancel");
        confirm.add("Forget");
        if (runMenu(confirm, "Select", "Notes already in Nextcloud stay there.") != 1) continue;
        storage::saveNextcloudPassword("");
        nextcloud::signOut();
        message("Nextcloud disconnected",
                "The app password and sync records were removed from the device. Notes already in Nextcloud stay "
                "there. To sync again, enter a new app password on the Share page.");
        continue;
      }
    }
  }
}

// Notes stopped by a conflict: each stays untouched until the user chooses
// which version to keep. A resolution is a one-time network run, like Sync now.
void App::conflictsMenu() {
  for (;;) {
    const std::vector<nextcloud::ConflictInfo> list = nextcloud::conflicts();
    if (list.empty()) {
      message("Conflicts", "No notes need attention.");
      return;
    }
    ui::Menu menu;
    menu.title = "Conflicts";
    for (const nextcloud::ConflictInfo& c : list) {
      menu.add(c.name, {}, false, nextcloud::conflictReasonLabel(c.reason));
    }
    const int i = runMenu(menu, "Select", "These notes were left untouched. Choose one to resolve.");
    if (i < 0 || i >= static_cast<int>(list.size())) return;
    const nextcloud::ConflictInfo c = list[static_cast<size_t>(i)];

    ui::Menu actions;
    actions.title = c.name;
    std::vector<nextcloud::ConflictAction> choices;
    actions.add("Use XType version", {}, false, "Keep what is on XType and update Nextcloud.");
    choices.push_back(nextcloud::ConflictAction::UseXType);
    actions.add("Use Nextcloud version", {}, false, "Keep what is in Nextcloud and update XType.");
    choices.push_back(nextcloud::ConflictAction::UseNextcloud);
    const bool remoteMayExist = c.reason != "local_changed_remote_deleted";
    if (c.localExists && remoteMayExist) {
      actions.add("Keep both", {}, false, "Save the Nextcloud version as a second note, and upload the XType one.");
      choices.push_back(nextcloud::ConflictAction::KeepBoth);
    }
    const int j = runMenu(actions, "Select", "This starts a one-time sync and turns Wi-Fi off afterwards.");
    if (j < 0 || j >= static_cast<int>(choices.size())) continue;
    runSync(&c.name, choices[static_cast<size_t>(j)]);
  }
}

bool App::syncNow() { return runSync(nullptr, nextcloud::ConflictAction::UseXType); }

bool App::runSync(const std::string* conflictNote, nextcloud::ConflictAction action) {
  hw::setPowerSaving(false);
  const bool useNextcloud = conflictNote != nullptr || nextcloudActive();
  syncTitle_ = useNextcloud ? "Nextcloud" : "Google Drive";
  if (useNextcloud) {
    if (!nextcloud::configured()) {
      message("Nextcloud is not set up",
              "Start Share by hotspot or Share over Wi-Fi on this device, open the address it shows in a browser, "
              "choose Nextcloud, and enter the server address, user name and app password. Saving them does not "
              "upload anything. Or choose Google Drive under Sync settings.");
      return false;
    }
  } else if (!drive::configured()) {
    message("Google Drive is not set up", "Create a Google OAuth client (type \"TVs and Limited Input devices\") and "
                                          "put its ID and secret in /XType/config.json on the SD card. The setup "
                                          "guide in the XType folder on your computer has the steps.");
    return false;
  }
  const std::vector<storage::WifiCredential> saved = storage::loadWifi();
  // Offers the Wi-Fi page from a sync that has no network to use. True if the
  // sync should be tried again.
  auto offerWifi = [&](const char* title, const char* note) {
    for (;;) {
      ui::Menu menu;
      menu.title = title;
      menu.add("Wi-Fi settings", {}, false, {}, true);
      menu.add("Try again");
      menu.add("Cancel");
      const int i = runMenu(menu, "Select", note);
      if (i == 0) {
        wifiMenu();
        continue;
      }
      return i == 1;
    }
  };
  if (saved.empty()) {
    return offerWifi("Wi-Fi is not set up", "Syncing needs your hotspot or home network.")
               ? runSync(conflictNote, action)
               : false;
  }

  const bool restartBt = !hw::hasTouch() || keyboard::hasPairedDevices() || keyboard::running();
  const char* firstStep = (restartBt || keyboard::running())
                              ? "Turning Bluetooth off while syncing (the keyboard reconnects afterwards)..."
                              : "Looking for your Wi-Fi network...";
  const bool wasFailed = saveFailed_;
  progress("Connecting...", firstStep);
  suspendNote();
  if (!wasFailed && saveFailed_) progress("Connecting...", firstStep);
  if (restartBt || keyboard::running()) {
    for (int tries = 0; tries < 50 && !keyboard::end(); ++tries) delay(100);
    progress(syncTitle_.c_str(), "Looking for your Wi-Fi network...");
  }
  logHeap("sync: BLE off");

  std::string failureTitle;
  std::string failure;
  if (!(restartBt || keyboard::running())) progress(syncTitle_.c_str(), "Looking for your Wi-Fi network...");
  const std::vector<net::Network> visible = net::scan();
  const storage::WifiCredential* use = nullptr;
  for (const auto& cred : saved) {
    for (const auto& n : visible) {
      if (n.ssid == cred.ssid) {
        use = &cred;
        break;
      }
    }
    if (use) break;
  }
  bool outOfRange = false;
  if (!use) {
    outOfRange = true;
    failureTitle = "No saved network in range";
    failure = "None of your saved Wi-Fi networks is in range. Turn on your hotspot and try again.";
  } else {
    char body[160];
    snprintf(body, sizeof(body), "Connecting to \"%s\"...", use->ssid.c_str());
    progress(syncTitle_.c_str(), body);
    const net::ConnectResult r = net::connect(use->ssid, use->password, kWifiTimeoutMs, backPressed);
    switch (r) {
      case net::ConnectResult::Connected:
        break;
      case net::ConnectResult::Cancelled:
        failureTitle = "Sync cancelled";
        failure = "Sync cancelled.";
        break;
      case net::ConnectResult::WrongPassword:
        failureTitle = "Wrong Wi-Fi password";
        failure = "\"" + use->ssid + "\" rejected the saved password.\n\nOpen Wi-Fi, forget \"" + use->ssid +
                  "\", and add it again with the new password.";
        break;
      case net::ConnectResult::NotFound:
        failureTitle = "Wi-Fi network lost";
        failure = "\"" + use->ssid +
                  "\" went out of range while connecting.\n\nMove closer to your router or hotspot, or switch "
                  "networks under Wi-Fi, then try again.";
        break;
      case net::ConnectResult::Timeout:
        failureTitle = "Wi-Fi timed out";
        failure = "Could not finish connecting to \"" + use->ssid +
                  "\".\n\nMove closer to your router, restart your hotspot, or switch networks under Wi-Fi, then try "
                  "again.";
        break;
    }
  }
  logHeap("sync: Wi-Fi up");

  syncapi::Result result;
  if (failure.empty()) {
    bool haveTime = false;
    bool cancelled = false;
    for (int attempt = 1; attempt <= 3; ++attempt) {
      if (attempt == 1) {
        progress(syncTitle_.c_str(), "Starting the handshake...");
      } else {
        char body[64];
        snprintf(body, sizeof(body), "Starting the handshake... (attempt %d of 3)", attempt);
        progress(syncTitle_.c_str(), body);
      }
      bool freshTime = false;
      haveTime = net::syncClock(storage::timezone().c_str(), storage::clockValid(), 15000, backPressed, &freshTime,
                                &cancelled);
      if (freshTime) storage::clockSynced();
      if (haveTime) break;
      if (cancelled) {
        failureTitle = "Sync cancelled";
        failure = "Sync cancelled.";
        break;
      }
      if (!net::connected()) break;
      if (attempt < 3) delay(500);
    }
    if (!haveTime && failure.empty()) {
      if (!net::connected()) {
        failureTitle = "Wi-Fi disconnected";
        failure = "Lost connection to \"" + use->ssid +
                  "\" while starting sync.\n\nMove closer to your router or hotspot, or switch networks under Wi-Fi, "
                  "then try again.";
      } else {
        failureTitle = "No internet access";
        failure = "Connected to \"" + use->ssid +
                  "\", but couldn't reach the internet to set the clock.\n\nCheck that this network has internet "
                  "(clear any login screen on your phone), or switch to a phone hotspot under Wi-Fi.";
      }
    } else if (haveTime) {
      if (conflictNote) {
        result = nextcloud::resolveConflict(*this, *conflictNote, action, use->ssid.c_str());
      } else {
        result = useNextcloud ? nextcloud::sync(*this, use->ssid.c_str()) : drive::sync(*this, use->ssid.c_str());
      }
      logHeap("sync: done");
      Serial.printf("[stack] loop task minimum free during sync: %u bytes\n",
                    static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
    }
  }

  net::off();
  if (restartBt && !keyboard::begin()) Serial.println("[bt] Bluetooth failed to restart");

  // Follow local renames and deletions the sync made, for the note that was
  // open and the recent list, before reopening anything.
  bool settingsChanged = false;
  for (const auto& r : result.renamed) {
    if (suspendedName_ == r.first) suspendedName_ = r.second;
    for (std::string& recent : settings_.recent) {
      if (recent == r.first) {
        recent = r.second;
        settingsChanged = true;
      }
    }
    if (settings_.lastNote == r.first) {
      settings_.lastNote = r.second;
      settingsChanged = true;
    }
  }
  for (const std::string& gone : result.removed) {
    if (suspendedName_ == gone) suspendedName_.clear();
    const size_t before = settings_.recent.size();
    settings_.recent.erase(std::remove(settings_.recent.begin(), settings_.recent.end(), gone), settings_.recent.end());
    if (settings_.recent.size() != before) settingsChanged = true;
    if (settings_.lastNote == gone) {
      settings_.lastNote.clear();
      settingsChanged = true;
    }
  }
  if (settingsChanged) storage::saveSettings(settings_);

  resumeNote();
  lastInputMs_ = millis();
  if (outOfRange) {
    return offerWifi("No saved network in range", "Turn on your hotspot, or add this network.")
               ? runSync(conflictNote, action)
               : false;
  }
  const char* title = syncTitle_.c_str();
  if (failure.empty()) {
    if (!result.title.empty()) {
      title = result.title.c_str();
    } else {
      title = result.ok ? "Backup complete" : syncTitle_.c_str();
    }
  } else {
    title = failureTitle.empty() ? syncTitle_.c_str() : failureTitle.c_str();
  }
  message(title, failure.empty() ? result.message.c_str() : failure.c_str());
  return failure.empty() && result.ok;
}

// --- Sharing files over Wi-Fi -----------------------------------------------------------
//
// Sync / Save -> Share over device hotspot / Share over your Wi-Fi. The device
// serves one plain page to a browser (Share.h): the notes to download or add
// to, and the rest of the card for books. The screen says where to point the
// browser, and sharing lasts as long as it shows: any button (or a tap) stops
// it, and so does ten minutes without a request.

namespace {

// Draws the sharing screen with its QR code.
void drawShare(xcore::Canvas& c, const share::Session& session, const share::Activity& a, bool touch) {
  ui::ShareScreen s;
  s.hotspot = session.hotspot;
  s.network = session.network;
  s.password = session.password;
  s.ip = session.ip;
  s.host = session.host;
  s.received = a.received;
  s.sent = a.sent;
  s.removed = a.removed;
  s.touch = touch;
  // Version 6 at low error correction holds 134 bytes; a Wi-Fi code is at most
  // about 60, an address under 30.
  constexpr uint8_t kVersion = 6;
  static uint8_t modules[211];  // qrcode_getBufferSize(6) = 211
  static QRCode qr;
  const std::string code = ui::shareQrText(s);
  const bool haveQr = code.size() <= 134 && qrcode_getBufferSize(kVersion) <= sizeof(modules) &&
                      qrcode_initText(&qr, modules, kVersion, ECC_LOW, code.c_str()) == 0;
  ui::drawShareScreen(c, s, haveQr ? qr.size : 0,
                      [](void* ctx, int x, int y) {
                        return qrcode_getModule(static_cast<QRCode*>(ctx), static_cast<uint8_t>(x),
                                                static_cast<uint8_t>(y));
                      },
                      &qr);
}

}  // namespace

void App::shareFiles(bool hotspot) {
  hw::setPowerSaving(false);
  const char* kTitle = "Share files";
  const std::vector<storage::WifiCredential> saved = storage::loadWifi();
  if (!hotspot && saved.empty()) {
    ui::Menu menu;
    menu.title = "Wi-Fi is not set up";
    menu.add("Wi-Fi settings", {}, false, {}, true);
    menu.add("Cancel");
    if (runMenu(menu, "Select", "Sharing over your Wi-Fi needs a network. The device's own hotspot does not.") != 0) return;
    wifiMenu();
    if (!storage::loadWifi().empty()) shareFiles(false);
    return;
  }

  const bool restartBt = !hw::hasTouch() || keyboard::hasPairedDevices() || keyboard::running();
  const char* firstStep = hotspot ? "Starting the hotspot..." : "Looking for your Wi-Fi network...";
  const bool btOff = restartBt || keyboard::running();
  const bool wasFailed = saveFailed_;
  progress(kTitle, btOff ? "Turning Bluetooth off while sharing (the keyboard reconnects afterwards)..." : firstStep);
  suspendNote();
  if (!wasFailed && saveFailed_) progress(kTitle, firstStep);
  if (btOff) {
    for (int tries = 0; tries < 50 && !keyboard::end(); ++tries) delay(100);
    progress(kTitle, firstStep);
  }
  logHeap("share: BLE off");

  share::Session session;
  std::string failureTitle;
  std::string failure;
  share::setNoteLimit(kNoteCapMax, heapAllowsAnotherBlock);  // a note saved from the page: as one typed here
  if (hotspot) {
    if (!share::startHotspot(session)) {
      failureTitle = "The hotspot did not start";
      failure = "The device could not start its own Wi-Fi network. Try again, or share over your Wi-Fi instead.";
    }
  } else {
    const std::vector<net::Network> visible = net::scan();
    const storage::WifiCredential* use = nullptr;
    for (const auto& cred : saved) {
      for (const auto& n : visible) {
        if (n.ssid == cred.ssid) {
          use = &cred;
          break;
        }
      }
      if (use) break;
    }
    if (!use) {
      failureTitle = "No saved network in range";
      failure = "None of your saved Wi-Fi networks is in range. Add this one under Wi-Fi, or share over the "
                "device's own hotspot, which needs no network.";
    } else {
      char body[160];
      snprintf(body, sizeof(body), "Connecting to \"%s\"...", use->ssid.c_str());
      progress(kTitle, body);
      switch (net::connect(use->ssid, use->password, kWifiTimeoutMs, backPressed)) {
        case net::ConnectResult::Connected:
          if (!share::startOnNetwork(use->ssid, session)) {
            failureTitle = "Wi-Fi disconnected";
            failure = "The connection to \"" + use->ssid + "\" was lost before sharing could start. Try again.";
          }
          break;
        case net::ConnectResult::Cancelled:
          failureTitle = "Sharing cancelled";
          failure = "Sharing cancelled.";
          break;
        case net::ConnectResult::WrongPassword:
          failureTitle = "Wrong Wi-Fi password";
          failure = "\"" + use->ssid + "\" rejected the saved password.\n\nOpen Wi-Fi, forget \"" + use->ssid +
                    "\", and add it again with the new password.";
          break;
        case net::ConnectResult::NotFound:
        case net::ConnectResult::Timeout:
          failureTitle = "Could not join the network";
          failure = "Could not connect to \"" + use->ssid +
                    "\".\n\nMove closer to your router, or share over the device's own hotspot instead.";
          break;
      }
    }
  }
  logHeap("share: started");

  bool timedOut = false;
  share::Activity done;
  if (failure.empty()) {
    xcore::Canvas& c = hw::canvas();
    const bool touch = hw::hasTouch();
    share::Activity shown = share::activity();
    uint32_t drawnMs = millis();
    c.clear();
    drawStatus("XType");
    drawShare(c, session, shown, touch);
    hw::show(hw::Refresh::Clean);
    for (;;) {
      share::poll();
      lastInputMs_ = millis();  // being shared from is being used: no idle sleep
      KeyEvent ev;
      if (nextEvent(ev, 0) && !ev.repeat) break;
      hw::idle();
      const share::Activity a = share::activity();
      if (millis() - a.lastMs > kShareIdleMs) {
        timedOut = true;
        break;
      }
      // What has been received and sent, now and then: the screen is slow, and
      // on some devices shares its wires with the card.
      if ((a.received != shown.received || a.sent != shown.sent || a.removed != shown.removed) &&
          millis() - drawnMs > 3000) {
        shown = a;
        drawnMs = millis();
        c.clear();
        drawStatus("XType");
        drawShare(c, session, shown, touch);
        hw::show(hw::Refresh::Fast);
      }
      delay(2);
    }
    done = share::activity();
    progress(kTitle, "Turning sharing off...");
    share::stop();
  } else {
    net::off();
  }
  logHeap("share: stopped");

  if (restartBt && !keyboard::begin()) Serial.println("[bt] Bluetooth failed to restart");
  // The note that was open may have been deleted from the browser.
  if (!suspendedName_.empty() && !storage::noteExists(suspendedName_)) suspendedName_.clear();
  resumeNote();
  lastInputMs_ = millis();
  if (!failure.empty()) {
    message(failureTitle.c_str(), failure.c_str());
  } else if (timedOut) {
    message("Sharing turned off", "No browser asked for anything for ten minutes, so sharing was turned off to save "
                                  "the battery.");
  }
}

// --- Sleep -----------------------------------------------------------------------------

void App::sleep(bool userRequested) {
  if (!saveNow()) {
    // Sleeping clears memory, and the unsaved text exists nowhere else.
    lastInputMs_ = millis();
    if (!userRequested) return;  // idle timer: stay awake and keep retrying the save
    xcore::Canvas& mc = hw::canvas();
    mc.clear();
    drawStatus("XType");
    ui::drawMessage(mc, "Unsaved changes", "Your latest changes could not be written to the SD card. Sleeping now "
                                           "would lose them.\n\nPress the power button again to sleep anyway, or any "
                                           "other key to keep working.");
    hw::show(hw::Refresh::Clean);
    hw::parkPanel();
    for (;;) {
      KeyEvent ev;
      keyboard::poll();
      if (keyboard::pop(ev) && !ev.repeat) return;
      if (hw::pollButton(ev)) {
        if (ev.key == Key::BtnPower || ev.key == Key::BtnPowerLong) break;
        return;
      }
      delay(10);
    }
  }
  const bool saved = buf_.revision() == savedRevision_ || noteName_.empty();
  rememberPosition();
  xcore::Canvas& c = hw::canvas();
  c.clear();
  ui::drawSleepScreen(c, saved ? nullptr : "The last changes could not be saved.");
  hw::show(hw::Refresh::Clean);
  storage::clockCheckpoint();
  for (int tries = 0; tries < 30 && !keyboard::end(); ++tries) delay(100);
  hw::deepSleep();
}
