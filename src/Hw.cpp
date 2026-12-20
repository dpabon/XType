#include "Hw.h"

#include <Arduino.h>
#include <BatteryMonitor.h>
#include <BoardConfig.h>
#include <EInkDisplay.h>
#include <InputManager.h>
#include <PowerManager.h>
#include <SDCardManager.h>
#include <SPI.h>
#include <WiFi.h>
#include <XteinkDetect.h>
#if FREEINK_DEVICE_X3
#include "../freeink-sdk/libs/display/FreeInkDisplay/src/lut/Uc8253X3Luts.h"
#include "../freeink-sdk/libs/display/FreeInkDisplay/src/lut/Uc8279X3Luts.h"
#endif
#include <driver/gpio.h>
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_rom_crc.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <esp_sleep.h>

#include <atomic>

#include "xcore/DrivePlan.h"

namespace hw {

namespace {

// Display and SD wiring comes from BoardConfig::ACTIVE so the same code builds
// for both the original X4 (ESP32-C3) and X4 Pro (ESP32-S3).
int8_t spiMisoPin() {
  return BoardConfig::ACTIVE.sdmmc.busWidth ? -1 : BoardConfig::ACTIVE.sd.miso;
}

uint32_t epdSpiHz() {
#if FREEINK_DEVICE_X4
  return 20000000;  // rated write clock on the X4 SSD1677
#elif FREEINK_DEVICE_X3
  return 16000000;  // UC8253 X3 SPI clock (matches Uc8253X3Driver::spiHz())
#else
  return BoardConfig::ACTIVE.displaySpiHz;
#endif
}

bool supportsQuickSsd1677() {
  return BoardConfig::ACTIVE.displayController == BoardConfig::DisplayController::SSD1677;
}

bool supportsQuickUc8179() {
  return BoardConfig::ACTIVE.displayController == BoardConfig::DisplayController::UC8179;
}

bool supportsQuickUc8253X3() {
  return FREEINK_DEVICE_X3 &&
         BoardConfig::ACTIVE.displayController == BoardConfig::DisplayController::UC8253;
}

bool supportsQuickUc8279X3() {
  return FREEINK_DEVICE_X3 &&
         BoardConfig::ACTIVE.displayController == BoardConfig::DisplayController::UC8279;
}

bool supportsQuickX3() { return supportsQuickUc8253X3() || supportsQuickUc8279X3(); }

bool supportsQuick() { return supportsQuickSsd1677() || supportsQuickUc8179() || supportsQuickX3(); }

constexpr uint32_t kBatteryCacheMs = 60000;
constexpr uint32_t kBatteryRetryMs = 2000;

SemaphoreHandle_t g_wireMutex = nullptr;

EInkDisplay g_display(-1, -1, -1, -1, -1, -1);  // begin() uses BoardConfig::ACTIVE.display
InputManager g_input;
xcore::Canvas g_canvas(nullptr);
bool g_sdReady = false;

// --- Quick updates: talking to the SSD1677 directly ------------------------------
//
// The SDK's fast refresh runs the panel's built-in partial waveform: about half
// a second, plus ~85 ms to cycle the panel's power rails and ~115 ms to send
// three full frames over SPI. For typing, XType sends its own update instead:
//
//   * only the bytes of the region that changed are sent;
//   * a short waveform drives only the pixels that change, for `frames` frames
//     of 20 ms at 50 Hz (so text appears cleanly with zero background blink);
//   * the rails stay up between updates, and are dropped after a pause;
//   * when typing pauses, one "settle" pass nudges every pixel towards the
//     colour it already has, which darkens recent text and clears faint ghosts.
//
// The controller compares its two memories pixel by pixel to pick a waveform
// row: RED RAM is what the panel shows now, BW RAM is what it should show. The
// SDK keeps RED equal to the last frame it displayed, and so does this code.
//
// Waveform tables are in the 110-byte layout of the controller's LUT register:
// five rows of ten voltage-select bytes (row = old/new pairing; two bits per
// phase, 01 = black voltage, 10 = white voltage), ten timing groups of five
// bytes, five frame-rate bytes, then VGH/VSH1/VSH2/VSL/VCOM. The voltages are
// the X4's own, taken from its grayscale table in the SDK.
constexpr uint8_t kCmdDriverOutput = 0x01;
constexpr uint8_t kCmdGateVoltage = 0x03;
constexpr uint8_t kCmdSourceVoltage = 0x04;
constexpr uint8_t kCmdBooster = 0x0C;
constexpr uint8_t kCmdDeepSleep = 0x10;
constexpr uint8_t kCmdDataEntry = 0x11;
constexpr uint8_t kCmdSoftReset = 0x12;
constexpr uint8_t kCmdTempSensor = 0x18;
constexpr uint8_t kCmdActivate = 0x20;
constexpr uint8_t kCmdUpdateCtrl1 = 0x21;
constexpr uint8_t kCmdUpdateCtrl2 = 0x22;
constexpr uint8_t kCmdWriteBw = 0x24;
constexpr uint8_t kCmdWriteRed = 0x26;
constexpr uint8_t kCmdVcom = 0x2C;
constexpr uint8_t kCmdWriteLut = 0x32;
constexpr uint8_t kCmdBorder = 0x3C;
constexpr uint8_t kCmdRamXRange = 0x44;
constexpr uint8_t kCmdRamYRange = 0x45;
constexpr uint8_t kCmdRamXCounter = 0x4E;
constexpr uint8_t kCmdRamYCounter = 0x4F;
// Update-control-2 sequences: bit 7 clock on, bit 6 analog on, bits 3..2 display
// using RED as the old image, bits 1..0 analog and clock off.
constexpr uint8_t kSeqPowerOnAndShow = 0xCC;
constexpr uint8_t kSeqShow = 0x0C;
constexpr uint8_t kSeqOtpPartialPowerOn = 0xFC;  // clock + analog on, load temp + OTP LUT, display mode 2
constexpr uint8_t kSeqOtpPartial = 0x3C;         // load temp + OTP LUT, display mode 2 (rails already up)
constexpr uint8_t kSeqPowerOff = 0x03;
constexpr uint8_t kBorderParked = 0x80;  // the SDK's value before powering the rails down
constexpr uint8_t kBorderActive = 0xC0;  // the SDK's value during refreshes
constexpr uint32_t kBusyTimeoutMs = 3000;
// Pause in typing before the settle pass. Long enough that it does not start in
// the gap between two words: a key pressed while it runs has to wait for it.
constexpr uint32_t kSettleAfterMs = 600;
// Every update scans the whole panel, and each scan nudges the pixels that are
// not changing a little towards grey; over a couple of hundred updates with no
// pause (a key held down) the whole screen turns speckled. So every so many
// quick updates, one of them also gives the unchanged pixels a brief hold at
// the colour they already have. Panel makers' own partial waveforms do this in
// every update (see lut_fast_metalio in the SDK); here updates come far more
// often, so it is done less often to avoid background blink on every keystroke.
constexpr int kHoldEvery = 16;
constexpr int kHoldEverySsd = 8;
// Pause before the rails are dropped. While they are up the panel's common
// electrode is held at its bias, and pixels that nothing is scanning drift
// towards grey, faster in bright light (what CrossPoint calls sunlight fading,
// and cures by powering down after every refresh). So they stay up for 1.5 s,
// just enough to cover brief pauses in steady writing while dropping quickly
// when idle on a note or menu; the price is about 85 ms (X4), 125 ms (X4 Pro),
// or 128 ms (X3) on the first keystroke after a pause.
constexpr uint32_t kRailsOffAfterMs = 1500;
// On SSD1677 (X4), dropping rails with 0x22=0x03 still leaves the controller in
// standby with logic/VCOM border circuits awake, so sitting idle on a bright
// desk still speckles and greys the panel. Entering Deep Sleep Mode 2 (0x10=0x03)
// after 2.5 s of inactivity disconnects the controller completely until the next
// update wakes and re-initializes it.
constexpr uint32_t kSsdDeepSleepAfterMs = 2500;

uint32_t g_normalCpuMhz = 0;
uint32_t g_currentCpuMhz = 0;
bool g_idlePowerSave = false;
bool g_busyPowerSave = false;
bool g_bleActive = false;
bool g_frontlightOn = false;
std::atomic<bool> g_buttonIdleMode{false};
std::atomic<uint32_t> g_buttonTicks{0};
std::atomic<bool> g_buttonLog{false};
DRAM_ATTR SemaphoreHandle_t g_epdBusySem = nullptr;

void IRAM_ATTR epdBusyIsr() {
  if (!g_epdBusySem) return;
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR(g_epdBusySem, &woken);
  if (woken) portYIELD_FROM_ISR();
}

void applyCpuPowerState() {
  if (g_normalCpuMhz == 0) return;
  const bool wantLow = (g_idlePowerSave || g_busyPowerSave) && (WiFi.getMode() == WIFI_MODE_NULL);
  // ESP32 BLE PHY needs APB >= 80 MHz; frontlight LEDC and active USB CDC stay at 80 MHz too.
  const uint32_t target =
      !wantLow ? g_normalCpuMhz : (g_bleActive || g_frontlightOn || static_cast<bool>(Serial)) ? 80u : 20u;
  if (target != g_currentCpuMhz && setCpuFrequencyMhz(target)) {
    g_currentCpuMhz = target;
  }
}

void beginBusyPowerSave() {
  g_busyPowerSave = true;
  applyCpuPowerState();
}

void endBusyPowerSave() {
  g_busyPowerSave = false;
  applyCpuPowerState();
}

enum class Lut : uint8_t { None, Type, TypeHold, Settle, Wake, WakePage };

int g_fastFrames = 0;
// VCOM register value used by the quick updates; negative leaves the register
// as the controller has it.
int g_vcom = 0x30;
bool g_cleanDone = false;     // a clean-up refresh has run since power-up
bool g_railsOn = false;       // we powered the panel's rails and have not dropped them
bool g_epdDeepSleep = false;  // SSD1677 is in Deep Sleep Mode 2 (0x10 = 0x03)
Lut g_lutLoaded = Lut::None;
bool g_settlePending = false;
int g_quickSinceHold = 0;
uint32_t g_lastQuickMs = 0;
uint32_t g_lastDisplayMs = 0;
// Where a quick update's time went, in microseconds: sending the new contents,
// setting up, and the panel driving. The rest of the total is drawing compare
// (before) and writing the old-image memory (after). For the log.
uint32_t g_stage[3] = {};

void epdWrite(uint8_t command, const uint8_t* data = nullptr, size_t len = 0) {
  const auto& d = BoardConfig::ACTIVE.display;
  SPI.beginTransaction(SPISettings(epdSpiHz(), MSBFIRST, SPI_MODE0));
  digitalWrite(d.dc, LOW);
  digitalWrite(d.cs, LOW);
  SPI.transfer(command);
  if (len > 0) {
    digitalWrite(d.dc, HIGH);
    SPI.writeBytes(data, len);
  }
  digitalWrite(d.cs, HIGH);
  SPI.endTransaction();
}

void epdWrite1(uint8_t command, uint8_t value) { epdWrite(command, &value, 1); }

// False if the panel stayed busy past the timeout (it is then left alone).
bool epdWaitIdle() {
  const int8_t busyPin = BoardConfig::ACTIVE.display.busy;
  for (int i = 0; i < 10 && digitalRead(busyPin) != HIGH; ++i) delay(1);
  if (digitalRead(busyPin) != HIGH) return true;
  if (g_epdBusySem) {
    beginBusyPowerSave();
    xSemaphoreTake(g_epdBusySem, 0);
    attachInterrupt(digitalPinToInterrupt(busyPin), epdBusyIsr, FALLING);
    if (digitalRead(busyPin) == HIGH) {
      xSemaphoreTake(g_epdBusySem, pdMS_TO_TICKS(kBusyTimeoutMs));
    }
    detachInterrupt(digitalPinToInterrupt(busyPin));
    endBusyPowerSave();
    return digitalRead(busyPin) == LOW;
  }
  beginBusyPowerSave();
  const uint32_t start = millis();
  while (digitalRead(busyPin) == HIGH) {
    if (millis() - start > kBusyTimeoutMs) {
      endBusyPowerSave();
      return false;
    }
    delay(1);
  }
  endBusyPowerSave();
  return true;
}

void epdLoadLut(Lut which) {
  if (g_lutLoaded == which) return;
  const uint8_t frames = static_cast<uint8_t>(g_fastFrames < 1 ? 1 : (g_fastFrames > 60 ? 60 : g_fastFrames));
  uint8_t lut[110] = {};
  uint8_t frameRate = 0x22;  // 50 Hz (20 ms/frame)
  if (which == Lut::Type) {
    // 50 Hz typing pass: drive only pixels that change (zero full-screen
    // background blink on every keystroke).
    lut[10] = 0x80;  // black -> white: phase A at white voltage
    lut[20] = 0x40;  // white -> black: phase A at black voltage
    lut[50] = frames;
  } else if (which == Lut::TypeHold) {
    // Run every kHoldEverySsd updates at 200 Hz (5 ms/frame) with a trailing
    // 2-frame (10 ms) black/white hold so sustained typing/scrolling never
    // greys while avoiding a visible flash.
    const uint8_t total = static_cast<uint8_t>(frames * 4 > 60 ? 60 : frames * 4);
    constexpr uint8_t kHoldFrames = 2;
    const bool split = total > kHoldFrames;
    lut[0] = split ? 0x10 : 0x40;   // black stays black: phase B at black voltage
    lut[10] = split ? 0xA0 : 0x80;  // black -> white: phases A and B
    lut[20] = split ? 0x50 : 0x40;  // white -> black: phases A and B
    lut[30] = split ? 0x20 : 0x80;  // white stays white: phase B at white voltage
    lut[50] = static_cast<uint8_t>(split ? total - kHoldFrames : total);
    lut[51] = split ? kHoldFrames : 0;
    frameRate = 0x88;  // 5 ms frames (200 Hz)
  } else if (which == Lut::Settle) {
    lut[0] = 0x40;   // black stays black: 2 frames (40 ms) at black voltage
    lut[30] = 0x80;  // white stays white: 2 frames (40 ms) at white voltage
    lut[50] = 2;
  } else if (which == Lut::Wake) {
    lut[0] = 0x40;   // BW==RED after sleep wake: drive every black pixel
    lut[30] = 0x80;  // and every white pixel toward its target for `frames`
    lut[50] = frames;
  } else {  // Lut::WakePage
    lut[0] = 0x40;
    lut[30] = 0x80;
    lut[50] = 8;  // 160 ms full-screen refresh when waking onto a new page
  }
  for (int i = 100; i < 105; ++i) lut[i] = frameRate;
  lut[105] = 0x17;
  lut[106] = 0x41;
  lut[107] = 0xA8;
  lut[108] = 0x32;
  lut[109] = 0x30;
  epdWrite(kCmdWriteLut, lut, 105);
  epdWrite(kCmdGateVoltage, &lut[105], 1);
  epdWrite(kCmdSourceVoltage, &lut[106], 3);
  if (g_vcom >= 0) epdWrite1(kCmdVcom, static_cast<uint8_t>(g_vcom));
  g_lutLoaded = which;
}

// Points the controller's RAM cursor at a window (panel coordinates; x and w
// in pixels, multiples of 8). Same addressing as the SDK: X counts up, Y counts
// down, and the gate order is reversed on this panel.
void epdSetWindow(int x, int y, int w, int h) {
  const int xEnd = x + w - 1;
  const int yFlipped = xcore::Canvas::kPanelH - y - h;
  const int yTop = yFlipped + h - 1;
  epdWrite1(kCmdDataEntry, 0x01);
  const uint8_t xr[4] = {static_cast<uint8_t>(x & 0xFF), static_cast<uint8_t>(x >> 8), static_cast<uint8_t>(xEnd & 0xFF),
                         static_cast<uint8_t>(xEnd >> 8)};
  epdWrite(kCmdRamXRange, xr, 4);
  const uint8_t yr[4] = {static_cast<uint8_t>(yTop & 0xFF), static_cast<uint8_t>(yTop >> 8),
                         static_cast<uint8_t>(yFlipped & 0xFF), static_cast<uint8_t>(yFlipped >> 8)};
  epdWrite(kCmdRamYRange, yr, 4);
  epdWrite(kCmdRamXCounter, xr, 2);
  epdWrite(kCmdRamYCounter, yr, 2);
}

// Sends the window's rows of the framebuffer into one of the controller's RAMs.
void epdSendWindow(uint8_t ramCommand, const uint8_t* fb, int col0, int row0, int cols, int rows) {
  const auto& d = BoardConfig::ACTIVE.display;
  SPI.beginTransaction(SPISettings(epdSpiHz(), MSBFIRST, SPI_MODE0));
  digitalWrite(d.dc, LOW);
  digitalWrite(d.cs, LOW);
  SPI.transfer(ramCommand);
  digitalWrite(d.dc, HIGH);
  for (int r = row0; r < row0 + rows; ++r) {
    SPI.writeBytes(fb + r * xcore::Canvas::kPanelStride + col0, static_cast<uint32_t>(cols));
  }
  digitalWrite(d.cs, HIGH);
  SPI.endTransaction();
}

bool epdActivate() {
  // Coming from powered-down rails the border is parked; give it back the value
  // the SDK's refreshes leave it with, so the screen edge is not driven.
  if (!g_railsOn) epdWrite1(kCmdBorder, kBorderActive);
  epdWrite1(kCmdUpdateCtrl1, 0x00);  // compare BW against RED
  epdWrite1(kCmdUpdateCtrl2, g_railsOn ? kSeqShow : kSeqPowerOnAndShow);
  epdWrite(kCmdActivate);
  g_railsOn = true;
  return epdWaitIdle();
}

void epdRailsOff() {
  if (!g_railsOn) return;
  epdWrite1(kCmdBorder, kBorderParked);
  epdWrite1(kCmdUpdateCtrl2, kSeqPowerOff);
  epdWrite(kCmdActivate);
  epdWaitIdle();
  g_railsOn = false;
}

void epdEnterIdleSleep() {
  if (!supportsQuickSsd1677() || g_epdDeepSleep) return;
  epdRailsOff();
  delay(2);
  epdWrite1(kCmdDeepSleep, 0x03);
  delay(2);
  g_epdDeepSleep = true;
  g_lutLoaded = Lut::None;
}

void epdWakeHardware() {
  if (!g_epdDeepSleep) return;
  const int8_t rst = BoardConfig::ACTIVE.display.rst;
  if (rst >= 0) {
    digitalWrite(rst, LOW);
    delay(10);
    digitalWrite(rst, HIGH);
    delay(10);
  }
  epdWrite(kCmdSoftReset);
  delay(10);
  epdWaitIdle();
  epdWrite1(kCmdTempSensor, 0x80);
  const uint8_t booster[5] = {0xAE, 0xC7, 0xC3, 0xC0, 0x80};
  epdWrite(kCmdBooster, booster, sizeof(booster));
  const uint16_t hMinus1 = xcore::Canvas::kPanelH - 1;
  const uint8_t scan = BoardConfig::ACTIVE.orientation.mirrorY ? 0x03 : 0x02;
  const uint8_t drvOut[3] = {static_cast<uint8_t>(hMinus1 & 0xFF), static_cast<uint8_t>(hMinus1 >> 8), scan};
  epdWrite(kCmdDriverOutput, drvOut, sizeof(drvOut));
  epdWrite1(kCmdBorder, kBorderParked);
  epdSetWindow(0, 0, xcore::Canvas::kPanelW, xcore::Canvas::kPanelH);
  g_epdDeepSleep = false;
  g_railsOn = false;
  g_lutLoaded = Lut::None;
}

void epdWriteFullPlanes(const uint8_t* fb) {
  epdSetWindow(0, 0, xcore::Canvas::kPanelW, xcore::Canvas::kPanelH);
  epdSendWindow(kCmdWriteBw, fb, 0, 0, xcore::Canvas::kPanelStride, xcore::Canvas::kPanelH);
  epdSetWindow(0, 0, xcore::Canvas::kPanelW, xcore::Canvas::kPanelH);
  epdSendWindow(kCmdWriteRed, fb, 0, 0, xcore::Canvas::kPanelStride, xcore::Canvas::kPanelH);
}

bool epdWakeAndPaint(Lut wakeLut, const uint8_t* fb) {
  const uint32_t t0 = micros();
  epdWakeHardware();
  epdLoadLut(wakeLut);
  const uint32_t t1 = micros();
  epdWriteFullPlanes(fb);
  const uint32_t t2 = micros();
  const bool ok = epdActivate();
  const uint32_t t3 = micros();
  g_stage[0] += t2 - t1;
  g_stage[1] += t1 - t0;
  g_stage[2] += t3 - t2;
  epdWriteFullPlanes(fb);
  g_quickSinceHold = 0;
  g_lastDisplayMs = millis();
  return ok;
}

// Shows the window's new contents with the typing waveform (Type or TypeHold).
bool epdQuickUpdate(Lut lut, const uint8_t* fb, int col0, int row0, int cols, int rows) {
  if (g_epdDeepSleep) return epdWakeAndPaint(Lut::Wake, fb);
  const uint32_t t0 = micros();
  epdLoadLut(lut);
  const uint32_t t1 = micros();
  epdSetWindow(col0 * 8, row0, cols * 8, rows);
  epdSendWindow(kCmdWriteBw, fb, col0, row0, cols, rows);
  const uint32_t t2 = micros();
  const bool ok = epdActivate();
  const uint32_t t3 = micros();
  g_stage[0] += t2 - t1;  // sending the new contents
  g_stage[1] += t1 - t0;  // waveform
  g_stage[2] += t3 - t2;  // the panel driving (and powering up)
  // The panel now shows the new contents: write them to BOTH memories, as the
  // SDK does. Writing only RED is not enough: after an update the controller
  // no longer has the new contents behind the BW write address for this
  // window, and the next update then drags the region back towards what it
  // showed two updates ago (old menu rows reappearing over a new screen).
  epdSetWindow(col0 * 8, row0, cols * 8, rows);
  epdSendWindow(kCmdWriteBw, fb, col0, row0, cols, rows);
  epdSetWindow(col0 * 8, row0, cols * 8, rows);
  epdSendWindow(kCmdWriteRed, fb, col0, row0, cols, rows);
  g_lastDisplayMs = millis();
  return ok;
}

// Whole-screen transition using the panel's built-in factory partial waveform
// (same as CrossPoint's FAST_REFRESH), keeping rails up between updates.
bool epdFactoryPartial(const uint8_t* fb) {
  if (g_epdDeepSleep) {
    const bool ok = epdWakeAndPaint(Lut::WakePage, fb);
    g_lutLoaded = Lut::None;
    return ok;
  }
  epdSetWindow(0, 0, xcore::Canvas::kPanelW, xcore::Canvas::kPanelH);
  epdSendWindow(kCmdWriteBw, fb, 0, 0, xcore::Canvas::kPanelStride, xcore::Canvas::kPanelH);
  if (!g_railsOn) epdWrite1(kCmdBorder, kBorderActive);
  epdWrite1(kCmdTempSensor, 0x80);
  epdWrite1(kCmdUpdateCtrl1, 0x00);
  epdWrite1(kCmdUpdateCtrl2, g_railsOn ? kSeqOtpPartial : kSeqOtpPartialPowerOn);
  epdWrite(kCmdActivate);
  g_railsOn = true;
  g_lutLoaded = Lut::None;
  const bool ok = epdWaitIdle();
  epdWriteFullPlanes(fb);
  g_lastDisplayMs = millis();
  return ok;
}

// Nudges every pixel towards the colour it already has: darkens text drawn by
// the short typing waveform, and whitens paper that scanning has greyed.
bool epdSettle() {
  epdLoadLut(Lut::Settle);
  g_settlePending = false;
  g_quickSinceHold = 0;
  return epdActivate();
}

// After an SDK refresh the controller has reloaded its own waveform and, for the
// clean-up sequences, switched its rails off.
void epdAfterSdkRefresh() {
  g_lutLoaded = Lut::None;
  g_railsOn = false;
  g_epdDeepSleep = false;
  g_settlePending = false;
  g_quickSinceHold = 0;
  g_lastDisplayMs = millis();
}

// --- Quick updates: talking to the UC8179 (X4 Pro) directly -------------------

constexpr uint8_t kUcCmdPsr = 0x00;
constexpr uint8_t kUcCmdPof = 0x02;
constexpr uint8_t kUcCmdPfs = 0x03;
constexpr uint8_t kUcCmdPon = 0x04;
constexpr uint8_t kUcCmdBtst = 0x06;
constexpr uint8_t kUcCmdDtm1 = 0x10;
constexpr uint8_t kUcCmdDsp = 0x11;
constexpr uint8_t kUcCmdDrf = 0x12;
constexpr uint8_t kUcCmdDtm2 = 0x13;
constexpr uint8_t kUcCmdLutVcom = 0x20;
constexpr uint8_t kUcCmdCdi = 0x50;
constexpr uint8_t kUcCmdTres = 0x61;
constexpr uint8_t kUcCmdGsst = 0x65;
constexpr uint8_t kUcCmdPtl = 0x90;
constexpr uint8_t kUcCmdPtin = 0x91;
constexpr uint8_t kUcCmdPtout = 0x92;
constexpr uint8_t kUcCmdCcset = 0xE0;
constexpr uint8_t kUcCmdGateScan = 0xE1;
constexpr uint8_t kUcCmdPws = 0xE3;
constexpr uint8_t kUcCmdTsset = 0xE5;

constexpr uint8_t kUcPsrCustom[2] = {0x3F, 0x0A};  // REG=1 (custom LUT) + KW + SHL
constexpr uint8_t kUcPsrOtp[2] = {0x1F, 0x0A};     // REG=0 (factory OTP LUT) + KW + SHL
constexpr uint8_t kUcCdiActive[2] = {0x29, 0x07};
constexpr uint8_t kUcCdiIdle[2] = {0xA9, 0x07};
constexpr uint8_t kUcPfs = 0x20;
constexpr uint8_t kUcCcset = 0x02;
constexpr uint8_t kUcGateScan = 0x02;
constexpr uint8_t kUcTssetFull = 0x1E;
constexpr uint8_t kUcTssetFast = 0x5A;
constexpr size_t kUcLutLen = 42;
constexpr int kUcTresH = 600;
constexpr uint32_t kUcPofBeforeResetMs = 100;
constexpr uint32_t kUcPofBeforePonMs = 300;
uint32_t g_ucLastPofMs = 0;
constexpr uint8_t kUcCmdPll = 0x30;
constexpr uint8_t kUcPllDefault = 0x06;  // 50 Hz frames: what the panel's own waveforms are written for
// Frame-rate setting for the quick updates; negative leaves the controller's own.
// Measured on an X4 Pro, a quick update takes about 102 ms plus 20 ms a frame at
// the default rate, and about 27 ms plus 5 ms a frame at the fastest (0x0F): the
// fixed part shrinks with the frame time. So the quick updates run at 0x0F with
// four times as many frames, and the rate is put back after each one.
int g_ucPll = 0x0F;
// How many of the quick updates' frames make one frame at the default rate.
int ucFrameScale() { return g_ucPll >= 0x0F ? 4 : (g_ucPll >= 0x0C ? 2 : 1); }

bool uc8179WaitIdle(bool waitForStart, bool requireBusy = false) {
  const int8_t busyPin = BoardConfig::ACTIVE.display.busy;
  if (waitForStart) {
    const uint32_t us0 = micros();
    while (digitalRead(busyPin) == HIGH && (micros() - us0) < 2000u) delayMicroseconds(20);
    if (digitalRead(busyPin) == HIGH) {
      const uint32_t t0 = millis();
      while (digitalRead(busyPin) == HIGH && millis() - t0 < 200) delay(1);
    }
    if (digitalRead(busyPin) != LOW) {
      if (requireBusy) {
        Serial.println("[epd] uc8179 busy did not assert");
        return false;
      }
      return true;
    }
  } else if (digitalRead(busyPin) == HIGH) {
    return true;
  }
  if (waitForStart) beginBusyPowerSave();
  const uint32_t start = millis();
  while (digitalRead(busyPin) == LOW) {
    if (millis() - start > kBusyTimeoutMs) {
      if (waitForStart) endBusyPowerSave();
      Serial.println("[epd] uc8179 busy timed out");
      return false;
    }
    vTaskDelay(pdMS_TO_TICKS((millis() - start) >= 10 ? 2 : 1));
  }
  if (waitForStart) endBusyPowerSave();
  return true;
}

// Writes the five waveform tables (VCOM, WW, KW, WK, KK): one group of two
// phases, p0 and p1 frames long, with each table's own voltage selection.
void uc8179WriteLuts(const uint8_t sel[5], uint8_t p0, uint8_t p1) {
  uint8_t lut[kUcLutLen] = {};
  lut[5] = 1;  // repeat count = 1
  for (int i = 0; i < 5; ++i) {
    lut[0] = sel[i];
    lut[1] = p0;
    lut[2] = p1;
    epdWrite(static_cast<uint8_t>(kUcCmdLutVcom + i), lut, kUcLutLen);
  }
}

void uc8179LoadLut(Lut which) {
  const int rawFrames = g_fastFrames < 1 ? 1 : (g_fastFrames > 60 ? 60 : g_fastFrames);
  const uint8_t frames = static_cast<uint8_t>(rawFrames);
  uint8_t sel[5] = {};  // VCOM(0x20), WW(0x21), KW(0x22), WK(0x23), KK(0x24)
  uint8_t p0 = frames;
  uint8_t p1 = 0;
  if (which == Lut::Type) {
    sel[2] = 0x80;  // black -> white
    sel[3] = 0x40;  // white -> black
  } else if (which == Lut::TypeHold) {
    const int holdFrames = ucFrameScale();  // one ordinary frame's worth
    if (frames > holdFrames) {
      p0 = static_cast<uint8_t>(holdFrames);
      p1 = static_cast<uint8_t>(frames - holdFrames);
      sel[1] = 0x80;  // white holds white (phase 0)
      sel[2] = 0xA0;  // black -> white (phases 0 & 1)
      sel[3] = 0x50;  // white -> black (phases 0 & 1)
      sel[4] = 0x40;  // black holds black (phase 0)
    } else {
      sel[1] = 0x80;
      sel[2] = 0x80;
      sel[3] = 0x40;
      sel[4] = 0x40;
    }
  } else {  // Lut::Settle
    p0 = static_cast<uint8_t>(4 * ucFrameScale());
    sel[1] = 0x80;  // nudge white -> white
    sel[4] = 0x40;  // nudge black -> black
  }
  uc8179WriteLuts(sel, p0, p1);
  g_lutLoaded = which;
}

void uc8179SetPartialWindow(int col0, int row0, int cols, int rows) {
  const uint16_t x0 = static_cast<uint16_t>(col0 * 8);
  const uint16_t x1 = static_cast<uint16_t>((col0 + cols) * 8 - 1);
  const uint16_t y0 = static_cast<uint16_t>(xcore::Canvas::kPanelH - (row0 + rows));
  const uint16_t y1 = static_cast<uint16_t>(xcore::Canvas::kPanelH - row0 - 1);
  const uint8_t win[9] = {
      static_cast<uint8_t>(x0 >> 8), static_cast<uint8_t>(x0 & 0xF8),
      static_cast<uint8_t>(x1 >> 8), static_cast<uint8_t>(x1 | 0x07),
      static_cast<uint8_t>(y0 >> 8), static_cast<uint8_t>(y0 & 0xFF),
      static_cast<uint8_t>(y1 >> 8), static_cast<uint8_t>(y1 & 0xFF),
      0x01,
  };
  epdWrite(kUcCmdPtl, win, sizeof(win));
}

// Clear any tiny quick-update PTL window before leaving partial mode so a
// subsequent FreeInk FAST_REFRESH (which sends PTIN without PTL) spans the full
// panel instead of clipping to the last keystroke box.
void uc8179ResetPartialWindow() {
  uc8179SetPartialWindow(0, 0, xcore::Canvas::kPanelStride, xcore::Canvas::kPanelH);
}

void uc8179SendWindow(uint8_t ramCmd, const uint8_t* fb, int col0, int row0, int cols, int rows) {
  const auto& d = BoardConfig::ACTIVE.display;
  epdWrite(ramCmd);
  SPI.beginTransaction(SPISettings(epdSpiHz(), MSBFIRST, SPI_MODE0));
  digitalWrite(d.dc, HIGH);
  digitalWrite(d.cs, LOW);
  for (int y = row0 + rows - 1; y >= row0; --y) {
    SPI.writeBytes(fb + y * xcore::Canvas::kPanelStride + col0, static_cast<uint32_t>(cols));
  }
  digitalWrite(d.cs, HIGH);
  SPI.endTransaction();
}

void uc8179StreamFullPlane(uint8_t ramCmd, const uint8_t* fb, bool invert = false) {
  const auto& d = BoardConfig::ACTIVE.display;
  uint8_t row[xcore::Canvas::kPanelStride];
  epdWrite(ramCmd);
  SPI.beginTransaction(SPISettings(epdSpiHz(), MSBFIRST, SPI_MODE0));
  digitalWrite(d.dc, HIGH);
  digitalWrite(d.cs, LOW);
  for (int y = xcore::Canvas::kPanelH - 1; y >= 0; --y) {
    const uint8_t* src = fb + y * xcore::Canvas::kPanelStride;
    if (invert) {
      for (int x = 0; x < xcore::Canvas::kPanelStride; ++x) row[x] = static_cast<uint8_t>(~src[x]);
      SPI.writeBytes(row, xcore::Canvas::kPanelStride);
    } else {
      SPI.writeBytes(src, xcore::Canvas::kPanelStride);
    }
  }
  memset(row, 0xFF, sizeof(row));
  for (int y = xcore::Canvas::kPanelH; y < kUcTresH; ++y) {
    SPI.writeBytes(row, xcore::Canvas::kPanelStride);
  }
  digitalWrite(d.cs, HIGH);
  SPI.endTransaction();
}

void uc8179RecordPof() {
  const uint32_t now = millis();
  g_ucLastPofMs = now ? now : 1;
}

void uc8179WaitPofCooldown(uint32_t minMs) {
  if (g_ucLastPofMs == 0) return;
  const uint32_t elapsed = millis() - g_ucLastPofMs;
  if (elapsed < minMs) delay(minMs - elapsed);
}

void uc8179RailsOff() {
  if (!g_railsOn) return;
  uc8179WaitIdle(false);
  epdWrite(kUcCmdPof);
  uc8179WaitIdle(true, false);
  delay(5);
  g_railsOn = false;
  uc8179RecordPof();
}

// Powers the rails up, never sooner than kUcPofBeforePonMs after they were
// powered down. Powered up within a few milliseconds of a power-down, the
// controller answers as usual (BUSY for 127 ms, then every update for its
// normal time) but the panel is not driven: nothing shows until the rails have
// been down and up again. That is what a key typed during a clean-up refresh
// used to run into, and a key typed just as the idle timer dropped the rails.
bool uc8179PowerOn() {
  uc8179WaitPofCooldown(kUcPofBeforePonMs);
  epdWrite(kUcCmdPon);
  if (!uc8179WaitIdle(true, true)) return false;
  g_railsOn = true;
  return true;
}

bool uc8179PrepareWaveform(Lut lut) {
  epdWrite(kUcCmdPsr, kUcPsrCustom, sizeof(kUcPsrCustom));
  epdWrite1(kUcCmdPfs, kUcPfs);
  epdWrite1(kUcCmdGateScan, kUcGateScan);
  epdWrite(kUcCmdCdi, kUcCdiActive, sizeof(kUcCdiActive));
  epdWrite1(kUcCmdCcset, kUcCcset);
  epdWrite1(kUcCmdTsset, kUcTssetFast);
  if (g_ucPll >= 0) epdWrite1(kUcCmdPll, kUcPllDefault);
  uc8179LoadLut(lut);
  if (!g_railsOn && !uc8179PowerOn()) return false;
  return true;
}

bool uc8179QuickUpdate(Lut lut, const uint8_t* fb, int col0, int row0, int cols, int rows) {
  const uint32_t t0 = micros();
  if (!uc8179WaitIdle(false)) return false;
  if (!uc8179PrepareWaveform(lut)) return false;
  const uint32_t t1 = micros();
  epdWrite(kUcCmdPtin);
  uc8179SetPartialWindow(col0, row0, cols, rows);
  uc8179SendWindow(kUcCmdDtm2, fb, col0, row0, cols, rows);
  if (lut == Lut::TypeHold) uc8179ResetPartialWindow();
  if (g_ucPll >= 0) epdWrite1(kUcCmdPll, static_cast<uint8_t>(g_ucPll));
  const uint32_t t2 = micros();
  epdWrite(kUcCmdDrf);
  const bool ok = uc8179WaitIdle(true, true);
  const uint32_t t3 = micros();
  g_stage[0] += t2 - t1;  // sending the new contents
  g_stage[1] += t1 - t0;  // registers, waveform, power-up
  g_stage[2] += t3 - t2;  // the panel driving
  if (g_ucPll >= 0) epdWrite1(kUcCmdPll, kUcPllDefault);  // the SDK's refreshes expect it
  if (ok) {
    uc8179SetPartialWindow(col0, row0, cols, rows);
    uc8179SendWindow(kUcCmdDtm1, fb, col0, row0, cols, rows);
  }
  uc8179ResetPartialWindow();
  epdWrite(kUcCmdPtout);
  epdWrite(kUcCmdCdi, kUcCdiIdle, sizeof(kUcCdiIdle));
  if (!ok) {
    uc8179RailsOff();
    g_lutLoaded = Lut::None;
  }
  return ok;
}

// Whole-screen transition using the UC8179's built-in factory partial waveform
// (same as CrossPoint's FAST_REFRESH). The rails are powered up if they are
// down and left up afterwards, as with the quick updates.
bool uc8179FactoryPartial(const uint8_t* fb) {
  if (!uc8179WaitIdle(false)) return false;
  uc8179StreamFullPlane(kUcCmdDtm2, fb);
  epdWrite(kUcCmdCdi, kUcCdiActive, sizeof(kUcCdiActive));
  epdWrite1(kUcCmdCcset, kUcCcset);
  epdWrite1(kUcCmdTsset, kUcTssetFast);
  epdWrite(kUcCmdPsr, kUcPsrOtp, sizeof(kUcPsrOtp));
  epdWrite1(kUcCmdPfs, kUcPfs);
  epdWrite1(kUcCmdGateScan, kUcGateScan);
  if (g_ucPll >= 0) epdWrite1(kUcCmdPll, kUcPllDefault);
  if (!g_railsOn && !uc8179PowerOn()) {
    g_lutLoaded = Lut::None;
    return false;
  }
  epdWrite(kUcCmdPtin);
  uc8179ResetPartialWindow();
  epdWrite(kUcCmdDrf);
  const bool ok = uc8179WaitIdle(true, true);
  epdWrite(kUcCmdPtout);
  epdWrite(kUcCmdCdi, kUcCdiIdle, sizeof(kUcCdiIdle));
  if (ok) uc8179StreamFullPlane(kUcCmdDtm1, fb);
  if (!ok) uc8179RailsOff();
  g_lutLoaded = Lut::None;
  return ok;
}

bool uc8179Settle() {
  if (!uc8179WaitIdle(false)) return false;
  g_settlePending = false;
  g_quickSinceHold = 0;
  if (!uc8179PrepareWaveform(Lut::Settle)) {
    uc8179RailsOff();
    g_lutLoaded = Lut::None;
    return false;
  }
  epdWrite(kUcCmdPtin);
  uc8179ResetPartialWindow();
  if (g_ucPll >= 0) epdWrite1(kUcCmdPll, static_cast<uint8_t>(g_ucPll));
  epdWrite(kUcCmdDrf);
  const bool ok = uc8179WaitIdle(true, true);
  if (g_ucPll >= 0) epdWrite1(kUcCmdPll, kUcPllDefault);
  epdWrite(kUcCmdPtout);
  epdWrite(kUcCmdCdi, kUcCdiIdle, sizeof(kUcCdiIdle));
  if (!ok) {
    uc8179RailsOff();
    g_lutLoaded = Lut::None;
  }
  return ok;
}

void uc8179HardwareReset() {
  const auto& d = BoardConfig::ACTIVE.display;
  if (d.rst >= 0) {
    digitalWrite(d.rst, HIGH);
    delay(10);
    digitalWrite(d.rst, LOW);
    delay(10);
    digitalWrite(d.rst, HIGH);
    delay(10);
    delay(50);
  }
  uc8179WaitIdle(false);
  epdWrite(kUcCmdPsr, kUcPsrCustom, sizeof(kUcPsrCustom));
  constexpr uint8_t kUcTres[4] = {
      static_cast<uint8_t>((xcore::Canvas::kPanelW >> 8) & 0xFF),
      static_cast<uint8_t>(xcore::Canvas::kPanelW & 0xFF),
      static_cast<uint8_t>((kUcTresH >> 8) & 0xFF),
      static_cast<uint8_t>(kUcTresH & 0xFF),
  };
  epdWrite(kUcCmdTres, kUcTres, sizeof(kUcTres));
  constexpr uint8_t kUcGsst[4] = {0x00, 0x00, 0x00, 0x00};
  epdWrite(kUcCmdGsst, kUcGsst, sizeof(kUcGsst));
  epdWrite1(kUcCmdPfs, kUcPfs);
  constexpr uint8_t kUcBtst[4] = {0x25, 0x25, 0x3C, 0x25};
  epdWrite(kUcCmdBtst, kUcBtst, sizeof(kUcBtst));
  epdWrite1(kUcCmdGateScan, kUcGateScan);
  epdWrite1(kUcCmdPws, 0x22);
  epdWrite1(kUcCmdPll, kUcPllDefault);
  g_railsOn = false;
  g_lutLoaded = Lut::None;
}

bool uc8179CleanRefreshOnce(const uint8_t* fb) {
  uc8179RailsOff();
  uc8179WaitIdle(false);
  uc8179WaitPofCooldown(kUcPofBeforeResetMs);
  uc8179HardwareReset();
  uc8179StreamFullPlane(kUcCmdDtm2, fb, false);
  uc8179StreamFullPlane(kUcCmdDtm1, fb, true);
  epdWrite(kUcCmdCdi, kUcCdiActive, sizeof(kUcCdiActive));
  epdWrite1(kUcCmdCcset, kUcCcset);
  epdWrite1(kUcCmdTsset, kUcTssetFull);
  epdWrite(kUcCmdPsr, kUcPsrOtp, sizeof(kUcPsrOtp));
  epdWrite1(kUcCmdPll, kUcPllDefault);
  uc8179WaitPofCooldown(kUcPofBeforePonMs);
  const uint32_t ponT0 = millis();
  epdWrite(kUcCmdPon);
  const bool ponOk = uc8179WaitIdle(true, true);
  const uint32_t ponMs = millis() - ponT0;
  if (!ponOk) {
    Serial.printf("[epd] uc8179 clean PON failed (%u ms)\n", static_cast<unsigned>(ponMs));
    epdWrite(kUcCmdPof);
    uc8179WaitIdle(true, false);
    delay(5);
    g_railsOn = false;
    uc8179RecordPof();
    return false;
  }
  g_railsOn = true;
  const uint32_t drfT0 = millis();
  epdWrite(kUcCmdDrf);
  const bool drfOk = uc8179WaitIdle(true, true);
  const uint32_t drfMs = millis() - drfT0;
  epdWrite(kUcCmdCdi, kUcCdiIdle, sizeof(kUcCdiIdle));
  if (drfOk) uc8179StreamFullPlane(kUcCmdDtm1, fb, false);
  Serial.printf("[epd] uc8179 clean pon=%u drf=%u ms\n", static_cast<unsigned>(ponMs),
                static_cast<unsigned>(drfMs));
  const bool ok = drfOk && drfMs >= 800;
  // The rails stay up, as they do after a quick update: what is typed next
  // (often while this refresh was still running) then shows at once, with no
  // power-down and power-up in between. idle() and parkPanel() drop them.
  if (!ok) uc8179RailsOff();
  return ok;
}

void uc8179CleanRefresh(const uint8_t* fb) {
  if (uc8179CleanRefreshOnce(fb)) return;
  Serial.println("[epd] uc8179 clean retry after reset");
  delay(200);
  uc8179CleanRefreshOnce(fb);
}

// --- Quick updates: talking to the X3 (UC8253 / UC8279d) directly ----------------

#if FREEINK_DEVICE_X3
constexpr uint8_t kX3PllDefault = 0x09;  // matches Uc8253X3Driver::initController()
int g_x3Pll = 0x0F;

int x3Uc8253PllLow() { return g_x3Pll >= 0 ? (g_x3Pll & 0x0F) : kX3PllDefault; }

bool x3WaitBusy(bool waitForStart) {
  const int8_t busyPin = BoardConfig::ACTIVE.display.busy;
  if (waitForStart) {
    const uint32_t us0 = micros();
    while (digitalRead(busyPin) == HIGH && (micros() - us0) < 2000u) delayMicroseconds(20);
    if (digitalRead(busyPin) == HIGH) {
      const uint32_t t0 = millis();
      while (digitalRead(busyPin) == HIGH && millis() - t0 < 200) delay(1);
    }
    if (digitalRead(busyPin) != LOW) {
      Serial.println("[epd] x3 busy did not assert");
      return false;
    }
  } else if (digitalRead(busyPin) == HIGH) {
    return true;
  }
  if (waitForStart) beginBusyPowerSave();
  if (g_epdBusySem) {
    xSemaphoreTake(g_epdBusySem, 0);
    attachInterrupt(digitalPinToInterrupt(busyPin), epdBusyIsr, RISING);
    const uint32_t start = millis();
    while (digitalRead(busyPin) == LOW) {
      const uint32_t elapsed = millis() - start;
      if (elapsed >= kBusyTimeoutMs) break;
      const uint32_t rem = kBusyTimeoutMs - elapsed;
      const TickType_t ticks = pdMS_TO_TICKS(rem);
      xSemaphoreTake(g_epdBusySem, ticks > 0 ? ticks : 1);
    }
    detachInterrupt(digitalPinToInterrupt(busyPin));
    if (waitForStart) endBusyPowerSave();
    return digitalRead(busyPin) == HIGH;
  }
  const uint32_t start = millis();
  while (digitalRead(busyPin) == LOW) {
    if (millis() - start > kBusyTimeoutMs) {
      if (waitForStart) endBusyPowerSave();
      return false;
    }
    vTaskDelay(pdMS_TO_TICKS((millis() - start) >= 10 ? 2 : 1));
  }
  if (waitForStart) endBusyPowerSave();
  return true;
}

void x3SetPartialWindow(int col0, int row0, int cols, int rows) {
  const uint16_t x0 = static_cast<uint16_t>(col0 * 8);
  const uint16_t x1 = static_cast<uint16_t>((col0 + cols) * 8 - 1);
  const uint16_t y0 = static_cast<uint16_t>(xcore::Canvas::kPanelH - (row0 + rows));
  const uint16_t y1 = static_cast<uint16_t>(xcore::Canvas::kPanelH - row0 - 1);
  const uint8_t win[9] = {
      static_cast<uint8_t>(x0 >> 8), static_cast<uint8_t>(x0 & 0xF8),
      static_cast<uint8_t>(x1 >> 8), static_cast<uint8_t>(x1 | 0x07),
      static_cast<uint8_t>(y0 >> 8), static_cast<uint8_t>(y0 & 0xFF),
      static_cast<uint8_t>(y1 >> 8), static_cast<uint8_t>(y1 & 0xFF),
      0x01,
  };
  epdWrite(kUcCmdPtl, win, sizeof(win));
}

void x3ResetPartialWindow() { x3SetPartialWindow(0, 0, xcore::Canvas::kPanelStride, xcore::Canvas::kPanelH); }

void x3SendWindow(uint8_t ramCmd, const uint8_t* fb, int col0, int row0, int cols, int rows, bool sendDsp = true) {
  const auto& d = BoardConfig::ACTIVE.display;
  // OEM UC8253/UC8279 sequence: command gets its own CS pulse, then pixel
  // data streams in a single CS-low burst (matches EpdBus::sendPlaneFlipped).
  epdWrite(ramCmd);
  SPI.beginTransaction(SPISettings(epdSpiHz(), MSBFIRST, SPI_MODE0));
  digitalWrite(d.dc, HIGH);
  digitalWrite(d.cs, LOW);
  for (int y = row0 + rows - 1; y >= row0; --y) {
    SPI.writeBytes(fb + y * xcore::Canvas::kPanelStride + col0, static_cast<uint32_t>(cols));
  }
  digitalWrite(d.cs, HIGH);
  SPI.endTransaction();
  if (sendDsp) epdWrite(kUcCmdDsp);
}

void x3LoadLut(Lut which) {
  if (g_lutLoaded == which) return;
  if (supportsQuickUc8279X3()) {
    const int rawFrames = g_fastFrames < 1 ? 1 : (g_fastFrames > 63 ? 63 : g_fastFrames);
    const uint8_t frames = static_cast<uint8_t>(rawFrames);
    uint8_t lvl0[5] = {};  // 0 = VSS, 1 = VSH (black), 2 = VSL (white)
    uint8_t lvl1[5] = {};
    uint8_t p0 = frames;
    uint8_t p1 = 0;
    if (which == Lut::Type) {
      lvl0[2] = 2;  // BW -> white
      lvl0[3] = 1;  // WB -> black
    } else if (which == Lut::TypeHold) {
      constexpr uint8_t kHoldFrames = 3;
      lvl0[1] = 2;  // WW hold
      lvl0[2] = 2;  // BW -> white
      lvl0[3] = 1;  // WB -> black
      lvl0[4] = 1;  // BB hold
      if (frames > kHoldFrames) {
        p0 = kHoldFrames;
        p1 = static_cast<uint8_t>(frames - kHoldFrames);
        lvl1[2] = 2;
        lvl1[3] = 1;
      }
    } else {  // Lut::Settle
      p0 = 8;
      lvl0[1] = 2;
      lvl0[4] = 1;
    }
    epdWrite1(kUcCmdCdi, freeink::kUc8279X3_CdiLater);
    uint8_t lut[kUcLutLen] = {};
    lut[0] = 0x01;
    lut[5] = 0x01;
    lut[6] = 0x01;
    for (int i = 0; i < 5; ++i) {
      lut[1] = static_cast<uint8_t>((lvl0[i] << 6) | p0);
      lut[2] = p1 ? static_cast<uint8_t>((lvl1[i] << 6) | p1) : 0x00;
      epdWrite(static_cast<uint8_t>(kUcCmdLutVcom + i), lut, kUcLutLen);
    }
  } else {
    const int rawFrames = g_fastFrames < 1 ? 1 : (g_fastFrames > 60 ? 60 : g_fastFrames);
    const uint8_t frames = static_cast<uint8_t>(rawFrames);
    uint8_t sel[5] = {};
    uint8_t p0 = frames;
    uint8_t p1 = 0;
    const int pllLow = x3Uc8253PllLow();
    if (which == Lut::Type) {
      sel[2] = 0x80;
      sel[3] = 0x40;
    } else if (which == Lut::TypeHold) {
      const uint8_t kHoldFrames = pllLow >= 0x0F ? 5 : (pllLow >= 0x0C ? 3 : 2);
      if (frames > kHoldFrames) {
        p0 = kHoldFrames;
        p1 = static_cast<uint8_t>(frames - kHoldFrames);
        sel[1] = 0x80;
        sel[2] = 0xA0;
        sel[3] = 0x50;
        sel[4] = 0x40;
      } else {
        sel[1] = 0x80;
        sel[2] = 0x80;
        sel[3] = 0x40;
        sel[4] = 0x40;
      }
    } else {  // Lut::Settle
      p0 = static_cast<uint8_t>(pllLow >= 0x0F ? 10 : (pllLow >= 0x0C ? 6 : 4));
      sel[1] = 0x80;
      sel[4] = 0x40;
    }
    const uint8_t cdi[2] = {static_cast<uint8_t>(which == Lut::Settle ? 0xA9 : 0x29), 0x07};
    epdWrite(kUcCmdCdi, cdi, sizeof(cdi));
    uint8_t lut[kUcLutLen] = {};
    lut[5] = 1;
    for (int i = 0; i < 5; ++i) {
      lut[0] = sel[i];
      lut[1] = p0;
      lut[2] = p1;
      epdWrite(static_cast<uint8_t>(kUcCmdLutVcom + i), lut, kUcLutLen);
    }
  }
  g_lutLoaded = which;
}

bool x3QuickUpdate(Lut lut, const uint8_t* fb, int col0, int row0, int cols, int rows) {
  const uint32_t t0 = micros();
  if (!x3WaitBusy(false)) return false;
  if (!supportsQuickUc8279X3()) {
    // Run DRF inside PTIN with CDI 0x29 to avoid the ~72 ms full-mode penalty.
    // On TypeHold passes, temporarily reset PTL to the full panel so every
    // unchanged pixel still receives a hold frame.
    epdWrite(kUcCmdPtin);
    x3SetPartialWindow(col0, row0, cols, rows);
    x3SendWindow(kUcCmdDtm2, fb, col0, row0, cols, rows, false);
    const uint32_t t1 = micros();
    x3LoadLut(lut);
    const uint8_t cdiActive[2] = {0x29, 0x07};
    epdWrite(kUcCmdCdi, cdiActive, sizeof(cdiActive));
    if (lut == Lut::TypeHold) x3ResetPartialWindow();
    if (!g_railsOn) {
      epdWrite(kUcCmdPon);
      if (!x3WaitBusy(true)) {
        x3ResetPartialWindow();
        epdWrite(kUcCmdPtout);
        return false;
      }
      g_railsOn = true;
    }
    if (g_x3Pll >= 0) epdWrite1(kUcCmdPll, static_cast<uint8_t>(g_x3Pll));
    const uint32_t t2 = micros();
    epdWrite(kUcCmdDrf);
    const bool ok = x3WaitBusy(true);
    const uint32_t t3 = micros();
    if (g_x3Pll >= 0) epdWrite1(kUcCmdPll, kX3PllDefault);
    g_stage[0] += t1 - t0;  // sending the new contents
    g_stage[1] += t2 - t1;  // waveform + power-up
    g_stage[2] += t3 - t2;  // the panel driving
    x3SetPartialWindow(col0, row0, cols, rows);
    x3SendWindow(kUcCmdDtm1, fb, col0, row0, cols, rows, false);
    x3ResetPartialWindow();
    epdWrite(kUcCmdPtout);
    return ok;
  }
  epdWrite(kUcCmdPtin);
  x3SetPartialWindow(col0, row0, cols, rows);
  x3SendWindow(kUcCmdDtm2, fb, col0, row0, cols, rows);
  const uint32_t t1 = micros();
  x3LoadLut(lut);
  if (!g_railsOn) {
    epdWrite(kUcCmdPon);
    if (!x3WaitBusy(true)) return false;
    g_railsOn = true;
  }
  const uint32_t t2 = micros();
  epdWrite(kUcCmdDrf);
  const bool ok = x3WaitBusy(true);
  const uint32_t t3 = micros();
  g_stage[0] += t1 - t0;  // sending the new contents
  g_stage[1] += t2 - t1;  // waveform + power-up
  g_stage[2] += t3 - t2;  // the panel driving
  x3SetPartialWindow(col0, row0, cols, rows);
  x3SendWindow(kUcCmdDtm1, fb, col0, row0, cols, rows);
  x3ResetPartialWindow();
  epdWrite(kUcCmdPtout);
  return ok;
}

bool x3FactoryPartial(const uint8_t* fb) {
  if (!x3WaitBusy(false)) return false;
  if (!supportsQuickUc8279X3()) {
    const uint8_t cdi[2] = {0x29, 0x07};
    epdWrite(kUcCmdCdi, cdi, sizeof(cdi));
    const uint8_t* const bank[5] = {freeink::lut_x3_vcom_fast, freeink::lut_x3_ww_fast, freeink::lut_x3_bw_fast,
                                    freeink::lut_x3_wb_fast, freeink::lut_x3_bb_fast};
    for (int i = 0; i < 5; ++i) {
      epdWrite(static_cast<uint8_t>(kUcCmdLutVcom + i), bank[i], kUcLutLen);
    }
    x3SendWindow(kUcCmdDtm2, fb, 0, 0, xcore::Canvas::kPanelStride, xcore::Canvas::kPanelH, true);
    epdWrite1(kUcCmdPll, kX3PllDefault);
    if (!g_railsOn) {
      epdWrite(kUcCmdPon);
      if (!x3WaitBusy(true)) return false;
      g_railsOn = true;
    }
    epdWrite(kUcCmdDrf);
    const bool ok = x3WaitBusy(true);
    x3SendWindow(kUcCmdDtm1, fb, 0, 0, xcore::Canvas::kPanelStride, xcore::Canvas::kPanelH, true);
    g_lutLoaded = Lut::None;
    return ok;
  }
  epdWrite(kUcCmdPtin);
  x3ResetPartialWindow();
  x3SendWindow(kUcCmdDtm2, fb, 0, 0, xcore::Canvas::kPanelStride, xcore::Canvas::kPanelH);
  epdWrite1(kUcCmdCdi, freeink::kUc8279X3_CdiLater);
  for (int i = 0; i < 5; ++i) {
    epdWrite(freeink::kUc8279X3_BwDu[i][0], &freeink::kUc8279X3_BwDu[i][1], kUcLutLen);
  }
  if (!g_railsOn) {
    epdWrite(kUcCmdPon);
    if (!x3WaitBusy(true)) return false;
    g_railsOn = true;
  }
  epdWrite(kUcCmdDrf);
  const bool ok = x3WaitBusy(true);
  x3ResetPartialWindow();
  x3SendWindow(kUcCmdDtm1, fb, 0, 0, xcore::Canvas::kPanelStride, xcore::Canvas::kPanelH);
  epdWrite(kUcCmdPtout);
  g_lutLoaded = Lut::None;
  return ok;
}

bool x3Settle() {
  if (!x3WaitBusy(false)) return false;
  g_settlePending = false;
  g_quickSinceHold = 0;
  if (!supportsQuickUc8279X3()) {
    epdWrite(kUcCmdPtin);
    x3ResetPartialWindow();
    x3LoadLut(Lut::Settle);
    if (g_x3Pll >= 0) epdWrite1(kUcCmdPll, static_cast<uint8_t>(g_x3Pll));
    epdWrite(kUcCmdDrf);
    const bool ok = x3WaitBusy(true);
    if (g_x3Pll >= 0) epdWrite1(kUcCmdPll, kX3PllDefault);
    epdWrite(kUcCmdPtout);
    return ok;
  }
  epdWrite(kUcCmdPtin);
  x3ResetPartialWindow();
  x3LoadLut(Lut::Settle);
  epdWrite(kUcCmdDrf);
  const bool ok = x3WaitBusy(true);
  epdWrite(kUcCmdPtout);
  return ok;
}

void x3RailsOff() {
  if (!g_railsOn) return;
  x3WaitBusy(false);
  if (!supportsQuickUc8279X3()) {
    epdWrite(kUcCmdPtin);
    x3ResetPartialWindow();
    epdWrite(kUcCmdPtout);
    epdWrite(kUcCmdDsp);
    x3WaitBusy(false);
    const uint8_t cdi[2] = {0x29, 0x07};
    epdWrite(kUcCmdCdi, cdi, sizeof(cdi));
    g_lutLoaded = Lut::None;
    if (g_x3Pll >= 0) epdWrite1(kUcCmdPll, static_cast<uint8_t>(g_x3Pll));
  }
  epdWrite(kUcCmdPof);
  x3WaitBusy(true);
  if (!supportsQuickUc8279X3() && g_x3Pll >= 0) epdWrite1(kUcCmdPll, kX3PllDefault);
  delay(5);
  g_railsOn = false;
}
#else
bool x3WaitBusy(bool) { return false; }
bool x3QuickUpdate(Lut, const uint8_t*, int, int, int, int) { return false; }
bool x3FactoryPartial(const uint8_t*) { return false; }
bool x3Settle() { return false; }
void x3RailsOff() {}
#endif

void uc8179FinishScans();

void railsOff() {
  if (supportsQuickUc8179()) {
    uc8179FinishScans();  // whatever is still being driven arrives first
    uc8179RailsOff();
  } else if (supportsQuickX3()) {
    x3RailsOff();
  } else if (supportsQuickSsd1677()) {
    epdRailsOff();
  }
}

// Reads a controller register. The controller answers on its data line (our
// MOSI), so the SPI bus is let go of and the bits are clocked by hand.
void epdRead(uint8_t command, uint8_t* out, size_t len) {
  const auto& d = BoardConfig::ACTIVE.display;
  SPI.end();
  pinMode(d.sclk, OUTPUT);
  digitalWrite(d.sclk, LOW);
  pinMode(d.mosi, OUTPUT);
  digitalWrite(d.dc, LOW);
  digitalWrite(d.cs, LOW);
  for (int bit = 7; bit >= 0; --bit) {
    digitalWrite(d.mosi, (command >> bit) & 1);
    delayMicroseconds(2);
    digitalWrite(d.sclk, HIGH);
    delayMicroseconds(2);
    digitalWrite(d.sclk, LOW);
  }
  digitalWrite(d.dc, HIGH);
  pinMode(d.mosi, INPUT_PULLUP);
  for (size_t i = 0; i < len; ++i) {
    uint8_t b = 0;
    for (int bit = 0; bit < 8; ++bit) {
      delayMicroseconds(2);
      digitalWrite(d.sclk, HIGH);
      delayMicroseconds(2);
      b = static_cast<uint8_t>((b << 1) | (digitalRead(d.mosi) == HIGH ? 1 : 0));
      digitalWrite(d.sclk, LOW);
    }
    out[i] = b;
  }
  digitalWrite(d.cs, HIGH);
  pinMode(d.mosi, OUTPUT);
  SPI.begin(d.sclk, spiMisoPin(), d.mosi, d.cs);
}

// Hashes of what the panel currently shows, per panel row and per byte column.
// Comparing them with the new frame gives the bounding box of the change, so a
// keystroke sends a few hundred bytes to the panel instead of the whole frame.
constexpr int kRows = xcore::Canvas::kPanelH;
constexpr int kCols = xcore::Canvas::kPanelStride;
constexpr int kColGroups = (kCols + 3) / 4;
constexpr int kFullWords = kCols / 4;
constexpr int kTailBytes = kCols % 4;
uint32_t g_rowHash[kRows];
uint32_t g_colHash[kColGroups];
bool g_hashValid = false;
// A window larger than this is sent as a whole frame (the driver copies the
// window into a temporary buffer of this size).
constexpr uint32_t kMaxWindowBytes = 8192;
// On UC8179 the plain typing waveform leaves the pixels it does not change
// undriven, and over a large window that dims them. So a window larger than a
// burst of typing is either split into the small places that changed or, if it
// really is large (a page turn, a new screen), shown with the waveform that
// also holds the unchanged pixels at their colour.
constexpr uint32_t kMaxUcQuickBytes = 4096;
// Minimum changed area for a Refresh::Page call to use the crisp factory
// partial waveform (menu transitions, page flips) instead of the typing LUT.
constexpr uint32_t kFastPageMinBytes = 8192;

struct Dirty {
  int r0 = kRows, r1 = -1, c0 = kCols, c1 = -1;
  bool any() const { return r1 >= 0; }
};

// X4 Pro: a copy of the frame the panel shows, so that a change in two places
// far apart (the cursor leaving one line and arriving on another) can be sent
// as two small windows rather than one large one around both. Lives in PSRAM;
// without it the single bounding box is used.
uint8_t* g_shadow = nullptr;
bool g_shadowValid = false;
constexpr int kMaxDirtyRects = 4;
constexpr int kDirtyColGap = 3;   // unchanged byte columns that part two changes side by side
constexpr int kDirtyBandGap = 8;  // unchanged rows that still join two changes into one window

// X4 Pro: the per-pixel drive budgets behind the quick updates (see the scans
// further down). The shadow is its target, so the two never disagree.
xcore::DrivePlanner g_plan;

void syncShadow(const uint8_t* fb) {
  if (!g_shadow) return;
  if (g_plan.ready()) {
    g_plan.reset(fb);  // the panel shows exactly this; nothing is on its way
  } else {
    memcpy(g_shadow, fb, static_cast<size_t>(kRows) * kCols);
  }
  g_shadowValid = true;
}

// The changed parts of the frame as up to kMaxDirtyRects windows, one per band
// of changed rows. 0 if there is no shadow to compare with or there are more
// bands than that.
int splitDirty(const uint8_t* fb, Dirty* out) {
  if (!g_shadow || !g_shadowValid) return 0;
  int n = 0;
  int lastChanged = -1;
  for (int r = 0; r < kRows; ++r) {
    const uint8_t* now = fb + r * kCols;
    const uint8_t* was = g_shadow + r * kCols;
    if (memcmp(now, was, kCols) == 0) continue;
    int c0 = 0;
    while (now[c0] == was[c0]) ++c0;
    int c1 = kCols - 1;
    while (now[c1] == was[c1]) --c1;
    if (n == 0 || r - lastChanged > kDirtyBandGap) {
      if (n == kMaxDirtyRects) return 0;
      out[n] = Dirty{};
      out[n].r0 = r;
      ++n;
    }
    Dirty& d = out[n - 1];
    d.r1 = r;
    if (c0 < d.c0) d.c0 = c0;
    if (c1 > d.c1) d.c1 = c1;
    lastChanged = r;
  }
  // A band can still be two small changes side by side with nothing between
  // them (the cursor leaving the end of one line for the start of the next, as
  // a jump by a word often does). Part such a band at its widest run of
  // unchanged columns, so it too goes as small windows and not as a large one.
  auto changedIn = [&](int r, int c0, int c1) {
    return memcmp(fb + r * kCols + c0, g_shadow + r * kCols + c0, static_cast<size_t>(c1 - c0 + 1)) != 0;
  };
  auto fitRows = [&](Dirty& d) {
    while (d.r0 < d.r1 && !changedIn(d.r0, d.c0, d.c1)) ++d.r0;
    while (d.r1 > d.r0 && !changedIn(d.r1, d.c0, d.c1)) --d.r1;
  };
  const int bands = n;
  for (int i = 0; i < bands && n < kMaxDirtyRects; ++i) {
    Dirty& d = out[i];
    if (d.c1 - d.c0 + 1 < 2 * kDirtyColGap) continue;
    bool changed[kCols] = {};
    for (int r = d.r0; r <= d.r1; ++r) {
      const uint8_t* now = fb + r * kCols;
      const uint8_t* was = g_shadow + r * kCols;
      for (int c = d.c0; c <= d.c1; ++c) {
        if (now[c] != was[c]) changed[c] = true;
      }
    }
    int bestStart = -1, bestLen = 0;
    for (int c = d.c0; c <= d.c1;) {
      if (changed[c]) {
        ++c;
        continue;
      }
      int e = c;
      while (e <= d.c1 && !changed[e]) ++e;
      if (e - c > bestLen) {
        bestLen = e - c;
        bestStart = c;
      }
      c = e;
    }
    if (bestLen < kDirtyColGap) continue;
    Dirty right = d;
    right.c0 = bestStart + bestLen;
    d.c1 = bestStart - 1;
    fitRows(d);
    fitRows(right);
    out[n++] = right;
  }
  return n;
}

// Hashes the frame into the tables and reports which rows/columns differ from
// what the tables held.
Dirty rehash(const uint8_t* fb) {
  static uint32_t cols[kColGroups];
  for (int g = 0; g < kColGroups; ++g) cols[g] = 2166136261u;
  Dirty d;
  for (int r = 0; r < kRows; ++r) {
    const uint8_t* row = fb + r * kCols;
    uint32_t h = 2166136261u;
    for (int g = 0; g < kFullWords; ++g) {
      uint32_t w = 0;
      memcpy(&w, row + g * 4, 4);
      h = (h ^ w) * 16777619u;
      cols[g] = (cols[g] ^ w) * 16777619u;
    }
    if constexpr (kTailBytes > 0) {
      uint32_t tail = 0;
      for (int b = 0; b < kTailBytes; ++b) {
        tail |= static_cast<uint32_t>(row[kFullWords * 4 + b]) << (b * 8);
      }
      h = (h ^ tail) * 16777619u;
      cols[kFullWords] = (cols[kFullWords] ^ tail) * 16777619u;
    }
    if (h != g_rowHash[r]) {
      if (r < d.r0) d.r0 = r;
      d.r1 = r;
      g_rowHash[r] = h;
    }
  }
  for (int g = 0; g < kColGroups; ++g) {
    if (cols[g] != g_colHash[g]) {
      const int c0 = g * 4;
      const int c1 = c0 + 3 < kCols ? c0 + 3 : kCols - 1;
      if (c0 < d.c0) d.c0 = c0;
      if (c1 > d.c1) d.c1 = c1;
      g_colHash[g] = cols[g];
    }
  }
  return d;
}

// --- X4 Pro: quick updates as short scans, a drive budget for every pixel --------
//
// The single-shot quick update (uc8179QuickUpdate) drives what changed for all
// of its frames in one refresh, about 97 ms during which nothing else can
// start: a key typed 10 ms into it shows no sooner than one typed at the end.
//
// After InkBoy (github.com/kuslota/InkBoy, itself after PaperBoy), the drive is
// instead accounted for pixel by pixel in software (xcore/DrivePlan.h). A pixel
// that changes is given a budget of frames. The panel is then refreshed in
// short scans: each drives the pixels that still have budget, for a few frames,
// and whatever changed in the meantime joins the next one. show() runs the
// first scan, so a change is on the screen (lighter, to begin with) in about
// half the time; idle() runs the rest between keystrokes.
//
// The controller picks a pixel's waveform from its two memories: it drives
// towards the new image where the old image differs, and leaves alone where
// they agree (the Type waveform above). So a scan sends, as the old image, the
// target with the pixels to drive inverted: only they are driven, however many
// scans ago they changed. Once nothing is left to drive, the old image is put
// right (it must equal what is shown for every other kind of refresh).
//
// What InkBoy's approach brings here:
//   - a short first scan: a change shows after ~4 frames, not ~12;
//   - changes merge into a transition already under way, no waiting for it;
//   - a pixel turned back mid-way (the caret moving on) is driven back only as
//     far as it had come, not for a whole budget: less overdrive, less ghost;
//   - budget is spent only by scans the panel acknowledged;
//   - the refresh wait is woken by BUSY's edge, not by polling every 1-2 ms,
//     and the new image is sent only when it has changed.
// Per-scan cost on this controller is about 5 frame times on top of the frames
// driven (measure it: `xt scanbench`), which is what keeps this from being a
// run of single-frame scans like InkBoy's.
xcore::DriveConfig g_drive;
uint8_t* g_planMem = nullptr;
bool g_planTried = false;
// X4 Pro only: no other build sets up the budgets (allocPlanner), so there the
// quick updates are single-shot whatever this says. Off: single-shot here too.
bool g_scanMode = FREEINK_DEVICE_X4PRO != 0;
bool g_scanHoldNext = false;  // the next scan also holds the pixels that do not change
// Lower the CPU clock while a scan's refresh runs, as the single refresh does.
// Down to 80 MHz and back takes 0.23 ms (measured, `xt scanbench`), against
// refreshes of 47 ms and more.
bool g_scanClockSave = true;
struct ScanTotals {
  uint32_t scans = 0, frames = 0, holds = 0, newSends = 0;
  uint64_t totalUs = 0, driveUs = 0;
} g_scanTotals;

void allocPlanner() {
  if (!FREEINK_DEVICE_X4PRO) return;  // tuned and used on the X4 Pro's panel only
  if (g_planTried || !g_shadow) return;
  g_planTried = true;
  const size_t planes = xcore::DrivePlanner::planeBytes(kCols, kRows);
  g_planMem = static_cast<uint8_t*>(
      heap_caps_malloc(planes + xcore::DrivePlanner::rowStateBytes(kRows), MALLOC_CAP_SPIRAM));
  if (!g_planMem) {
    Serial.println("[epd] no memory for scan budgets; single-shot quick updates");
    return;
  }
  g_plan.begin(g_shadow, g_planMem, g_planMem + planes, kCols, kRows);
  g_drive.unionBytes = kMaxUcQuickBytes;  // the same sizes as the single-shot update's windows
  g_drive.bandGapRows = kDirtyBandGap;
}

bool scanModeActive() { return g_scanMode && supportsQuickUc8179() && g_plan.ready() && g_shadowValid; }

// Waits out a refresh, woken by BUSY rising. With `lowerClock` the CPU clock
// is lowered for the wait and restored after it (see applyCpuPowerState).
bool uc8179WaitRefresh(bool lowerClock = false) {
  const int8_t busyPin = BoardConfig::ACTIVE.display.busy;
  const uint32_t us0 = micros();
  while (digitalRead(busyPin) == HIGH && (micros() - us0) < 2000u) delayMicroseconds(20);
  if (digitalRead(busyPin) == HIGH) {
    const uint32_t t0 = millis();
    while (digitalRead(busyPin) == HIGH && millis() - t0 < 200) delay(1);
  }
  if (digitalRead(busyPin) != LOW) {
    Serial.println("[epd] uc8179 busy did not assert");
    return false;
  }
  if (!g_epdBusySem) return uc8179WaitIdle(false);
  if (lowerClock) beginBusyPowerSave();
  xSemaphoreTake(g_epdBusySem, 0);
  attachInterrupt(digitalPinToInterrupt(busyPin), epdBusyIsr, RISING);
  const uint32_t start = millis();
  while (digitalRead(busyPin) == LOW) {
    const uint32_t elapsed = millis() - start;
    if (elapsed >= kBusyTimeoutMs) break;
    const TickType_t ticks = pdMS_TO_TICKS(kBusyTimeoutMs - elapsed);
    xSemaphoreTake(g_epdBusySem, ticks > 0 ? ticks : 1);
  }
  detachInterrupt(digitalPinToInterrupt(busyPin));
  if (lowerClock) endBusyPowerSave();
  if (digitalRead(busyPin) != HIGH) {
    Serial.println("[epd] uc8179 busy timed out");
    return false;
  }
  return true;
}

// Sends rows of the old image for a window: the target with the pixels still
// to drive inverted or, for a page turn taking over (`takeoverFb`), with them
// set against the page so that its waveform drives them in full.
void uc8179SendOldRows(int col0, int row0, int cols, int rows, const uint8_t* takeoverFb = nullptr) {
  const auto& d = BoardConfig::ACTIVE.display;
  uint8_t line[kCols];
  epdWrite(kUcCmdDtm1);
  SPI.beginTransaction(SPISettings(epdSpiHz(), MSBFIRST, SPI_MODE0));
  digitalWrite(d.dc, HIGH);
  digitalWrite(d.cs, LOW);
  for (int y = row0 + rows - 1; y >= row0; --y) {
    if (takeoverFb) {
      g_plan.takeoverOldRow(y, col0, cols, takeoverFb, line);
    } else {
      g_plan.oldRow(y, col0, cols, line);
    }
    SPI.writeBytes(line, static_cast<uint32_t>(cols));
  }
  digitalWrite(d.cs, HIGH);
  SPI.endTransaction();
}

// The waveform of a scan: pixels whose old and new images differ are driven to
// the new one for `frames` frames. With `hold`, those that do not change are
// also held at their colour for one ordinary frame's worth (see kHoldEvery).
void uc8179LoadScanLut(int frames, bool hold) {
  uint8_t sel[5] = {0x00, 0x00, 0x80, 0x40, 0x00};  // VCOM, WW, KW (to white), WK (to black), KK
  uint8_t p0 = static_cast<uint8_t>(frames);
  uint8_t p1 = 0;
  if (hold) {
    const int holdFrames = ucFrameScale();
    sel[1] = 0x80;  // white holds white (phase 0)
    sel[4] = 0x40;  // black holds black (phase 0)
    if (frames > holdFrames) {
      p0 = static_cast<uint8_t>(holdFrames);
      p1 = static_cast<uint8_t>(frames - holdFrames);
      sel[2] = 0xA0;  // black -> white (phases 0 & 1)
      sel[3] = 0x50;  // white -> black (phases 0 & 1)
    }
  }
  uc8179WriteLuts(sel, p0, p1);
  g_lutLoaded = Lut::None;  // not one of the named waveforms
}

// Runs one scan, if anything has budget left. False if the panel did not
// answer: nothing was spent, and the caller cleans (uc8179ScanFailed).
bool uc8179Scan(const char* why, uint32_t beforeUs = 0) {
  const uint32_t t0 = micros();
  xcore::DriveScan s;
  bool hold = g_scanHoldNext;
  if (!g_plan.plan(g_drive, &s, hold)) return true;
  // A large window gets the hold too: over it the plain waveform dims the
  // pixels that do not change (see kMaxUcQuickBytes). And it goes out in one
  // scan, as it did as a single refresh: sending it costs as much as driving it.
  if (!hold && s.sendNew && s.bytes() > kMaxUcQuickBytes) {
    hold = true;
    xcore::DriveConfig atOnce = g_drive;
    atOnce.firstFrames = 0;
    g_plan.plan(atOnce, &s, true);
  }
  const uint32_t t1 = micros();
  if (!uc8179WaitIdle(false)) return false;
  epdWrite(kUcCmdPsr, kUcPsrCustom, sizeof(kUcPsrCustom));
  epdWrite1(kUcCmdPfs, kUcPfs);
  epdWrite1(kUcCmdGateScan, kUcGateScan);
  epdWrite(kUcCmdCdi, kUcCdiActive, sizeof(kUcCdiActive));
  epdWrite1(kUcCmdCcset, kUcCcset);
  epdWrite1(kUcCmdTsset, kUcTssetFast);
  if (g_ucPll >= 0) epdWrite1(kUcCmdPll, kUcPllDefault);
  uc8179LoadScanLut(s.frames, hold);
  if (!g_railsOn && !uc8179PowerOn()) return false;
  const uint32_t t2 = micros();
  epdWrite(kUcCmdPtin);
  if (hold) {
    // The hold refreshes the whole panel, so the old image has to be right
    // everywhere: also where earlier scans left it and this one does not reach.
    int r0 = s.r0, r1 = s.r1, c0 = s.c0, c1 = s.c1;
    int sr0 = 0, sr1 = 0, sc0 = 0, sc1 = 0;
    if (g_plan.oldStale(&sr0, &sr1, &sc0, &sc1)) {
      if (sr0 < r0) r0 = sr0;
      if (sr1 > r1) r1 = sr1;
      if (sc0 < c0) c0 = sc0;
      if (sc1 > c1) c1 = sc1;
    }
    uc8179SetPartialWindow(c0, r0, c1 - c0 + 1, r1 - r0 + 1);
    uc8179SendOldRows(c0, r0, c1 - c0 + 1, r1 - r0 + 1);
    g_plan.oldSynced();
    if (s.sendNew) {
      uc8179SetPartialWindow(s.c0, s.r0, s.cols(), s.rows());
      uc8179SendWindow(kUcCmdDtm2, g_plan.target(), s.c0, s.r0, s.cols(), s.rows());
    }
    uc8179ResetPartialWindow();
  } else {
    uc8179SetPartialWindow(s.c0, s.r0, s.cols(), s.rows());
    if (s.sendNew) uc8179SendWindow(kUcCmdDtm2, g_plan.target(), s.c0, s.r0, s.cols(), s.rows());
    uc8179SendOldRows(s.c0, s.r0, s.cols(), s.rows());
  }
  if (g_ucPll >= 0) epdWrite1(kUcCmdPll, static_cast<uint8_t>(g_ucPll));
  const uint32_t t3 = micros();
  epdWrite(kUcCmdDrf);
  const bool ok = uc8179WaitRefresh(g_scanClockSave);
  const uint32_t t4 = micros();
  if (g_ucPll >= 0) epdWrite1(kUcCmdPll, kUcPllDefault);  // the SDK's refreshes expect it
  if (ok) {
    g_plan.complete(s);
    if (hold) g_scanHoldNext = false;
    if (!g_plan.pending()) {
      // Everything has arrived: put the old image right wherever scans sent it
      // otherwise, so that the next refresh of any kind starts from the truth.
      int r0 = 0, r1 = 0, c0 = 0, c1 = 0;
      if (g_plan.oldStale(&r0, &r1, &c0, &c1)) {
        uc8179SetPartialWindow(c0, r0, c1 - c0 + 1, r1 - r0 + 1);
        uc8179SendOldRows(c0, r0, c1 - c0 + 1, r1 - r0 + 1);
        g_plan.oldSynced();
      }
    }
  }
  uc8179ResetPartialWindow();
  epdWrite(kUcCmdPtout);
  epdWrite(kUcCmdCdi, kUcCdiIdle, sizeof(kUcCdiIdle));
  if (!ok) {
    uc8179RailsOff();
    return false;
  }
  const uint32_t t5 = micros();
  ++g_scanTotals.scans;
  g_scanTotals.frames += s.frames;
  g_scanTotals.holds += hold ? 1 : 0;
  g_scanTotals.newSends += s.sendNew ? 1 : 0;
  g_scanTotals.totalUs += t5 - t0;
  g_scanTotals.driveUs += t4 - t3;
  Serial.printf("[epd] scan %s %u.%u ms: %u frames%s, %u px (%u left), win %dx%d%s%s; compare %u, plan %u, setup %u, "
                "send %u, drive %u, after %u us\n",
                why, static_cast<unsigned>((beforeUs + t5 - t0) / 1000), static_cast<unsigned>((beforeUs + t5 - t0) / 100 % 10),
                static_cast<unsigned>(s.frames), hold ? " +hold" : "", static_cast<unsigned>(s.pixels),
                static_cast<unsigned>(g_plan.pendingPixels()), s.cols(), s.rows(), s.sendNew ? " new" : "",
                s.bands > 1 ? " bands" : "", static_cast<unsigned>(beforeUs), static_cast<unsigned>(t1 - t0),
                static_cast<unsigned>(t2 - t1), static_cast<unsigned>(t3 - t2), static_cast<unsigned>(t4 - t3),
                static_cast<unsigned>(t5 - t4));
  return true;
}

// The panel did not answer a scan: a clean refresh of the target, after which
// the screen and the controller's memories are known to agree again.
void uc8179ScanFailed() {
  Serial.println("[epd] scan timed out; cleaning");
  uc8179CleanRefresh(g_shadow);
  g_lutLoaded = Lut::None;
  g_settlePending = false;
  g_quickSinceHold = 0;
  g_scanHoldNext = false;
  g_lastDisplayMs = millis();
  g_lastQuickMs = millis();
  g_plan.reset(nullptr);
  g_cleanDone = true;
}

// Runs scans until nothing has budget left: before the rails are dropped,
// before work during which idle() will not run, before a refresh by other means.
void uc8179FinishScans() {
  if (!g_plan.pending()) return;
  for (int guard = 0; g_plan.pending() && guard < 256; ++guard) {
    if (!uc8179Scan("finish")) {
      uc8179ScanFailed();
      return;
    }
  }
  g_lastQuickMs = millis();
}

// A page turn with the panel's own waveform, while pixels are still on their
// way: instead of waiting for them, hand them over. The waveform drives a pixel
// whose old and new images differ, so the old image is written to say exactly
// that of each of them.
void uc8179TakeoverForPage(const uint8_t* fb) {
  int r0 = 0, r1 = 0, c0 = 0, c1 = 0;
  if (!g_plan.ready() || !g_plan.oldStale(&r0, &r1, &c0, &c1)) return;
  if (!uc8179WaitIdle(false)) return;
  epdWrite(kUcCmdPtin);
  uc8179SetPartialWindow(c0, r0, c1 - c0 + 1, r1 - r0 + 1);
  uc8179SendOldRows(c0, r0, c1 - c0 + 1, r1 - r0 + 1, fb);
  uc8179ResetPartialWindow();
  epdWrite(kUcCmdPtout);
}

// Times refreshes that drive nothing (no voltage in any table, and the two
// memories agree), to find what a scan costs beyond its frames and whether the
// waveform's layout changes that. Nothing shows on the screen.
void uc8179BenchScans() {
  struct Run {
    const char* name;
    int8_t pll;  // negative: the quick updates' own
    bool full;   // the whole panel rather than an 8x8 window
    uint8_t groups;
    uint8_t g[7][5];  // per group: four phase lengths in frames, repeat count
  };
  static const Run kRuns[] = {
      {"1 frame", -1, false, 1, {{1, 0, 0, 0, 1}}},
      {"2 frames", -1, false, 1, {{2, 0, 0, 0, 1}}},
      {"4 frames", -1, false, 1, {{4, 0, 0, 0, 1}}},
      {"8 frames", -1, false, 1, {{8, 0, 0, 0, 1}}},
      {"12 frames", -1, false, 1, {{12, 0, 0, 0, 1}}},
      {"4 as phases 1+1+1+1", -1, false, 1, {{1, 1, 1, 1, 1}}},
      {"4 as 1 frame, 4 repeats", -1, false, 1, {{1, 0, 0, 0, 4}}},
      {"7 as 7 groups of 1", -1, false, 7,
       {{1, 0, 0, 0, 1}, {1, 0, 0, 0, 1}, {1, 0, 0, 0, 1}, {1, 0, 0, 0, 1}, {1, 0, 0, 0, 1}, {1, 0, 0, 0, 1}, {1, 0, 0, 0, 1}}},
      {"12 as 6 groups of 2", -1, false, 6,
       {{2, 0, 0, 0, 1}, {2, 0, 0, 0, 1}, {2, 0, 0, 0, 1}, {2, 0, 0, 0, 1}, {2, 0, 0, 0, 1}, {2, 0, 0, 0, 1}}},
      {"1 frame, empty groups repeat 1", -1, false, 7,
       {{1, 0, 0, 0, 1}, {0, 0, 0, 0, 1}, {0, 0, 0, 0, 1}, {0, 0, 0, 0, 1}, {0, 0, 0, 0, 1}, {0, 0, 0, 0, 1}, {0, 0, 0, 0, 1}}},
      {"1 frame, whole panel", -1, true, 1, {{1, 0, 0, 0, 1}}},
      {"12 frames, whole panel", -1, true, 1, {{12, 0, 0, 0, 1}}},
      {"1 frame at 50 Hz", kUcPllDefault, false, 1, {{1, 0, 0, 0, 1}}},
      {"4 frames at 50 Hz", kUcPllDefault, false, 1, {{4, 0, 0, 0, 1}}},
      {"0 frames", -1, false, 1, {{0, 0, 0, 0, 1}}},
  };
  if (!supportsQuickUc8179() || !g_cleanDone) {
    Serial.println("ERR needs the X4 Pro's UC8179 panel, after its first refresh");
    return;
  }
  setPowerSaving(false);  // at the working clock, as a refresh that follows a key is
  uc8179FinishScans();
  Serial.printf("OK scanbench: refreshes that drive nothing, frame-rate setting 0x%02x\n",
                static_cast<unsigned>(g_ucPll >= 0 ? g_ucPll : kUcPllDefault));
  for (const Run& run : kRuns) {
    if (!uc8179WaitIdle(false)) break;
    epdWrite(kUcCmdPsr, kUcPsrCustom, sizeof(kUcPsrCustom));
    epdWrite1(kUcCmdPfs, kUcPfs);
    epdWrite1(kUcCmdGateScan, kUcGateScan);
    epdWrite(kUcCmdCdi, kUcCdiActive, sizeof(kUcCdiActive));
    epdWrite1(kUcCmdCcset, kUcCcset);
    epdWrite1(kUcCmdTsset, kUcTssetFast);
    epdWrite1(kUcCmdPll, kUcPllDefault);
    uint8_t lut[kUcLutLen] = {};
    for (int g = 0; g < run.groups; ++g) {
      for (int i = 0; i < 5; ++i) lut[g * 6 + 1 + i] = run.g[g][i];  // byte 0 of a group, its voltages, stays 0
    }
    for (int i = 0; i < 5; ++i) epdWrite(static_cast<uint8_t>(kUcCmdLutVcom + i), lut, kUcLutLen);
    g_lutLoaded = Lut::None;
    if (!g_railsOn && !uc8179PowerOn()) break;
    epdWrite(kUcCmdPtin);
    if (run.full) {
      uc8179ResetPartialWindow();
    } else {
      uc8179SetPartialWindow(0, 0, 1, 8);
    }
    const int pll = run.pll >= 0 ? run.pll : g_ucPll;
    if (pll >= 0) epdWrite1(kUcCmdPll, static_cast<uint8_t>(pll));
    uint32_t best = 0;
    bool ok = true;
    for (int rep = 0; rep < 3 && ok; ++rep) {
      const uint32_t t0 = micros();
      epdWrite(kUcCmdDrf);
      ok = uc8179WaitRefresh();
      const uint32_t took = micros() - t0;
      if (ok && (best == 0 || took < best)) best = took;
    }
    epdWrite1(kUcCmdPll, kUcPllDefault);
    uc8179ResetPartialWindow();
    epdWrite(kUcCmdPtout);
    epdWrite(kUcCmdCdi, kUcCdiIdle, sizeof(kUcCdiIdle));
    if (ok) {
      Serial.printf("  %-32s %3u.%02u ms\n", run.name, static_cast<unsigned>(best / 1000),
                    static_cast<unsigned>(best / 10 % 100));
    } else {
      Serial.printf("  %-32s no answer\n", run.name);
      uc8179RailsOff();
    }
  }
  g_lastQuickMs = millis();  // the rails are up: idle() drops them from now
  // What lowering the CPU clock for a refresh's wait costs in time: down and
  // back, as the waits do it. (Which clock it goes down to depends on what is
  // running: see applyCpuPowerState.)
  const uint32_t before = getCpuFrequencyMhz();
  uint32_t low = before;
  uint32_t bestSwitch = 0;
  for (int rep = 0; rep < 5; ++rep) {
    const uint32_t t0 = micros();
    beginBusyPowerSave();
    const uint32_t t1 = micros();
    low = getCpuFrequencyMhz();
    const uint32_t t2 = micros();
    endBusyPowerSave();
    const uint32_t took = (micros() - t2) + (t1 - t0);
    if (bestSwitch == 0 || took < bestSwitch) bestSwitch = took;
  }
  Serial.printf("  CPU clock %u MHz, down to %u and back      %u us\n", static_cast<unsigned>(before),
                static_cast<unsigned>(low), static_cast<unsigned>(bestSwitch));
  Serial.println("OK scanbench done");
}

struct ButtonMap {
  uint8_t index;
  xcore::Key key;
};
constexpr ButtonMap kButtons[] = {
    {InputManager::BTN_BACK, xcore::Key::BtnBack},     {InputManager::BTN_CONFIRM, xcore::Key::BtnConfirm},
    {InputManager::BTN_LEFT, xcore::Key::BtnLeft},     {InputManager::BTN_RIGHT, xcore::Key::BtnRight},
    {InputManager::BTN_UP, xcore::Key::BtnUp},         {InputManager::BTN_DOWN, xcore::Key::BtnDown},
    {InputManager::BTN_POWER, xcore::Key::BtnPower},
};
constexpr int kButtonCount = sizeof(kButtons) / sizeof(kButtons[0]);

// Buttons are sampled by their own task every 10 ms and presses are queued, so
// a press made while the main loop is busy (a screen update, a save) is still
// seen, and several quick presses are all counted.
constexpr int kButtonQueueLen = 16;
constexpr int kTouchQueueLen = 16;
constexpr uint32_t kButtonSampleMs = 10;
constexpr uint32_t kButtonIdleSampleMs = 40;
QueueHandle_t g_buttonQueue = nullptr;
QueueHandle_t g_touchQueue = nullptr;
std::atomic<TaskHandle_t> g_inputTask{nullptr};
portMUX_TYPE g_touchLiveMux = portMUX_INITIALIZER_UNLOCKED;
bool g_touchDown = false;
float g_touchLiveNx = 0;
float g_touchLiveNy = 0;

// The power and OK buttons each have two meanings: a short press is reported
// when the button is released, a long press as soon as it has been held this
// long (without waiting for the release). The other buttons report on press.
constexpr uint32_t kLongPressMs = 700;
constexpr uint8_t kArmReleaseSamples = 5;  // 50 ms of continuous release before arming power

struct HoldButton {
  uint8_t index;
  xcore::Key shortKey;
  xcore::Key longKey;
  bool armed;  // false until seen released continuously (see buttonTask)
  uint8_t releasedSamples = 0;
  bool down = false;
  bool longSent = false;
  uint32_t downAt = 0;
};

void buttonTask(void*) {
  auto send = [](xcore::Key k) {
    const auto key = static_cast<uint8_t>(k);
    if (g_buttonLog.load(std::memory_order_relaxed)) {
      Serial.printf("[btn] key=%u\n", static_cast<unsigned>(k));
    }
    if (xQueueSend(g_buttonQueue, &key, 0) == pdTRUE) notifyInput();  // queue full: the press is dropped
  };
  // The press that woke the device must not count as a new press (it would put
  // the device straight back to sleep), so the power button is ignored until it
  // has been continuously released for kArmReleaseSamples ticks. Checking the
  // physical pin as well prevents arming on the first tick before InputManager's
  // debounce has populated currentState.
  HoldButton holds[] = {
      {InputManager::BTN_POWER, xcore::Key::BtnPower, xcore::Key::BtnPowerLong, false},
      {InputManager::BTN_CONFIRM, xcore::Key::BtnConfirm, xcore::Key::BtnConfirmLong, true},
  };
  bool holdActive = false;
  float holdAnchorNx = 0, holdAnchorNy = 0;
  float holdLastNx = 0, holdLastNy = 0;
  float holdCurNx = 0, holdCurNy = 0;
  uint32_t holdLastSentMs = 0;
  bool contactActive = false;
  float contactStartNx = 0, contactStartNy = 0;
  float contactCurNx = 0, contactCurNy = 0;
  int lastRaw1 = -1, lastRaw2 = -1, lastPwr = -1;
  for (;;) {
    g_buttonTicks.fetch_add(1, std::memory_order_relaxed);
    bool anyActive = false;
    if (g_wireMutex) xSemaphoreTake(g_wireMutex, portMAX_DELAY);
    g_input.update();
    if (g_buttonLog.load(std::memory_order_relaxed) &&
        BoardConfig::ACTIVE.inputStyle == BoardConfig::InputStyle::XteinkAdcLadder) {
      InputManager::ButtonAdcSample g1{}, g2{};
      g_input.readButtonAdc(g1, g2);
      const int pwr = BoardConfig::ACTIVE.input.power >= 0 ? digitalRead(BoardConfig::ACTIVE.input.power) : -1;
      auto absDiff = [](int a, int b) { return a >= b ? a - b : b - a; };
      if (lastRaw1 < 0 || absDiff(g1.raw, lastRaw1) >= 120 || absDiff(g2.raw, lastRaw2) >= 120 || pwr != lastPwr) {
        lastRaw1 = g1.raw;
        lastRaw2 = g2.raw;
        lastPwr = pwr;
        Serial.printf("[btn] adc1=%d(b=%d) adc2=%d(b=%d) pwr=%d\n", g1.raw, g1.button, g2.raw, g2.button, pwr);
      }
    } else if (!g_buttonLog.load(std::memory_order_relaxed)) {
      lastRaw1 = lastRaw2 = lastPwr = -1;
    }
    if (g_wireMutex) xSemaphoreGive(g_wireMutex);
    for (HoldButton& b : holds) {
      const bool pressed = g_input.isPressed(b.index);
      const bool rawPressed =
          b.index == InputManager::BTN_POWER && g_input.isPowerButtonPhysicallyPressed();
      if (pressed || b.down) anyActive = true;
      if (!b.armed) {
        if (!pressed && !rawPressed) {
          if (++b.releasedSamples >= kArmReleaseSamples) b.armed = true;
        } else {
          b.releasedSamples = 0;
        }
      } else if (pressed && !b.down) {
        b.down = true;
        b.longSent = false;
        b.downAt = millis();
      } else if (pressed && !b.longSent && millis() - b.downAt >= kLongPressMs) {
        b.longSent = true;
        send(b.longKey);
      } else if (!pressed && b.down) {
        b.down = false;
        if (!b.longSent) send(b.shortKey);
      }
    }
    for (int i = 0; i < kButtonCount; ++i) {
      const xcore::Key key = kButtons[i].key;
      if (key == xcore::Key::BtnPower || key == xcore::Key::BtnConfirm) continue;  // handled above
      if (g_input.wasPressed(kButtons[i].index)) {
        send(key);
        anyActive = true;
      }
    }
    if (g_input.hasTouch()) {
      float liveNx = 0, liveNy = 0;
      const bool liveDown = g_input.isTouchHeldAt(liveNx, liveNy);
      if (liveDown) {
        anyActive = true;
        if (!contactActive) {
          contactActive = true;
          contactStartNx = liveNx;
          contactStartNy = liveNy;
        }
        contactCurNx = liveNx;
        contactCurNy = liveNy;
      }

      // X4 Pro has no physical OK/Back GPIO buttons; map touch coordinates to
      // touch events and the GT911 capacitive Home key to Back.
      if (g_input.wasHomeKeyTapped()) {
        send(xcore::Key::BtnBack);
        anyActive = true;
      }
      if (g_input.wasHomeKeyLongPressed()) {
        send(xcore::Key::BtnBackLong);
        anyActive = true;
      }
      auto sendTouch = [](float nx, float ny, float endNx, float endNy, bool longPress, bool swipe,
                          bool holdMove = false, bool holdEnd = false) {
        if (!g_touchQueue) return;
        const TouchEvent tev{nx, ny, endNx, endNy, millis(), longPress, swipe, holdMove, holdEnd};
        if (xQueueSend(g_touchQueue, &tev, 0) == pdTRUE) notifyInput();
      };
      float nx = 0, ny = 0, endNx = 0, endNy = 0;
      bool emitted = false;
      if (holdActive) {
        if (g_input.isTouchHeldAt(endNx, endNy)) {
          holdCurNx = endNx;
          holdCurNy = endNy;
          const float dx = endNx - holdLastNx;
          const float dy = endNy - holdLastNy;
          const uint32_t now = millis();
          if (dx * dx + dy * dy >= 0.015f * 0.015f && now - holdLastSentMs >= 160) {
            holdLastNx = endNx;
            holdLastNy = endNy;
            holdLastSentMs = now;
            sendTouch(holdAnchorNx, holdAnchorNy, endNx, endNy, false, false, true, false);
          }
        } else {
          holdActive = false;
          sendTouch(holdAnchorNx, holdAnchorNy, holdCurNx, holdCurNy, false, false, false, true);
        }
        emitted = true;
      } else if (g_input.wasTouchLongPress(nx, ny)) {
        holdActive = true;
        holdAnchorNx = holdLastNx = holdCurNx = nx;
        holdAnchorNy = holdLastNy = holdCurNy = ny;
        holdLastSentMs = millis();
        sendTouch(nx, ny, nx, ny, true, false);
        emitted = true;
      } else if (g_input.wasSwipe(nx, ny, endNx, endNy)) {
        sendTouch(nx, ny, endNx, endNy, false, true);
        emitted = true;
      } else if (g_input.wasTouchTap(nx, ny)) {
        sendTouch(nx, ny, nx, ny, false, false);
        emitted = true;
      }
      if (!liveDown && contactActive) {
        contactActive = false;
        if (!emitted) {
          const float dx = contactCurNx - contactStartNx;
          const float dy = contactCurNy - contactStartNy;
          if (dx * dx + dy * dy >= 0.08f * 0.08f) {
            sendTouch(contactStartNx, contactStartNy, contactCurNx, contactCurNy, false, true);
          }
        }
      }
      if (contactActive || holdActive || emitted) anyActive = true;
      portENTER_CRITICAL(&g_touchLiveMux);
      g_touchDown = liveDown;
      if (liveDown) {
        g_touchLiveNx = liveNx;
        g_touchLiveNy = liveNy;
      }
      portEXIT_CRITICAL(&g_touchLiveMux);
    }
    if (anyActive) g_buttonIdleMode.store(false, std::memory_order_relaxed);
    const uint32_t sampleMs =
        (g_buttonIdleMode.load(std::memory_order_relaxed) && !anyActive) ? kButtonIdleSampleMs : kButtonSampleMs;
    vTaskDelay(pdMS_TO_TICKS(sampleMs));
  }
}

// Perceptual gamma 1.6554 curve matching FreeInk's FrontlightManager.
constexpr uint16_t kFrontlightGamma[101] = {
    0,     32,    101,   197,   318,   460,   622,   803,   1001,  1217,  1449,  1697,  1960,  2237,  2529,
    2835,  3155,  3488,  3834,  4193,  4565,  4949,  5345,  5753,  6173,  6604,  7047,  7502,  7967,  8444,
    8931,  9429,  9938,  10457, 10987, 11527, 12077, 12638, 13208, 13789, 14379, 14979, 15588, 16208, 16836,
    17474, 18122, 18779, 19445, 20120, 20804, 21497, 22200, 22911, 23631, 24360, 25097, 25843, 26598, 27362,
    28134, 28914, 29703, 30500, 31306, 32120, 32942, 33772, 34611, 35457, 36312, 37175, 38045, 38924, 39811,
    40705, 41608, 42518, 43436, 44361, 45295, 46236, 47185, 48141, 49105, 50076, 51055, 52042, 53036, 54037,
    55046, 56062, 57086, 58117, 59155, 60200, 61253, 62313, 63380, 64454, 65535};

bool g_frontlightReady = false;

void initFrontlight() {
  const auto& fl = BoardConfig::ACTIVE.frontlight;
  if (fl.gpio == BoardConfig::PIN_UNASSIGNED) return;
  gpio_hold_dis(static_cast<gpio_num_t>(fl.gpio));
  if (fl.gpioWarm != BoardConfig::PIN_UNASSIGNED) gpio_hold_dis(static_cast<gpio_num_t>(fl.gpioWarm));
  bool ok = ledcAttach(fl.gpio, fl.pwmFrequency, fl.pwmResolutionBits);
  if (fl.gpioWarm != BoardConfig::PIN_UNASSIGNED) {
    ok = ledcAttach(fl.gpioWarm, fl.pwmFrequency, fl.pwmResolutionBits) || ok;
  }
  g_frontlightReady = ok;
  if (!ok) return;
  const uint32_t full = (1u << fl.pwmResolutionBits) - 1u;
  const uint32_t offDuty = fl.activeHigh ? 0u : full;
  ledcWrite(fl.gpio, offDuty);
  if (fl.gpioWarm != BoardConfig::PIN_UNASSIGNED) ledcWrite(fl.gpioWarm, offDuty);
}

void parkFrontlight(bool hold) {
  const auto& fl = BoardConfig::ACTIVE.frontlight;
  if (fl.gpio == BoardConfig::PIN_UNASSIGNED) return;
  g_frontlightReady = false;
  auto parkPin = [&](int8_t gpio) {
    if (gpio == BoardConfig::PIN_UNASSIGNED) return;
    ledcDetach(gpio);
    const auto g = static_cast<gpio_num_t>(gpio);
    gpio_hold_dis(g);
    pinMode(gpio, OUTPUT);
    digitalWrite(gpio, fl.activeHigh ? LOW : HIGH);
    if (hold) gpio_hold_en(g);
  };
  parkPin(fl.gpio);
  parkPin(fl.gpioWarm);
}

}  // namespace

namespace {
// Presses refused in a row; kept in the memory that stays powered in deep sleep.
RTC_DATA_ATTR uint8_t g_wakeRefusals = 0;
constexpr uint32_t kWakeHoldMs = 500;      // on top of the ~0.3 s the chip takes to get here
constexpr uint8_t kMaxWakeRefusals = 3;
}  // namespace

void confirmWake() {
  const esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  const bool buttonWake = cause == ESP_SLEEP_WAKEUP_GPIO || cause == ESP_SLEEP_WAKEUP_EXT1;
  if (!buttonWake) {
    g_wakeRefusals = 0;  // switched on, restarted or flashed: not a wake by the button
    return;
  }
  const int8_t pin = BoardConfig::ACTIVE.input.power;
  if (pin < 0) return;
  // A way out if the button should ever read as let go while it is held: after
  // three refusals running, the next press wakes the device whatever it reads.
  if (g_wakeRefusals >= kMaxWakeRefusals) {
    g_wakeRefusals = 0;
    return;
  }
  const bool activeHigh = BoardConfig::ACTIVE.input.powerActiveHigh;
  pinMode(pin, activeHigh ? INPUT_PULLDOWN : INPUT_PULLUP);
  const int pressed = activeHigh ? HIGH : LOW;
  const uint32_t start = millis();
  int released = 0;
  while (millis() - start < kWakeHoldMs) {
    released = digitalRead(pin) == pressed ? 0 : released + 1;
    if (released >= 3) {  // three readings 5 ms apart: let go, not a contact bouncing
      ++g_wakeRefusals;
      freeink::PowerManager::deepSleepUntilPowerButton();
    }
    delay(5);
  }
  g_wakeRefusals = 0;
}

bool begin() {
  Serial.begin(115200);
  // Log output must never hold the app up. The default is to wait for room in
  // the USB serial buffer: with the X4 plugged into a computer that is not
  // reading the port (charging from a laptop), the buffer fills and every
  // further log line then blocks for two seconds (20 tries of 100 ms). With no
  // wait, a line that does not fit is dropped instead. The console switches the
  // wait back on while it answers a command (Console.cpp).
  Serial.setTxTimeoutMs(0);

  // X4 Pro needs power.latch0 (GPIO1) asserted before peripherals and GT911
  // touch come up; X4 asserts GPIO13. On X3, GPIO13 feeds the SD rail on the
  // shared SPI bus: release and power it before probing the display pins.
  BoardConfig::holdPowerRails();
  BoardConfig::releaseSdRail();
  initFrontlight();

  // X4, X4 Pro, and X3 batches use different panel controllers; identify
  // this one before SPI takes over the display pins.
  freeink::applyXteinkDisplayController();
#if FREEINK_DEVICE_X3
  if (BoardConfig::ACTIVE.displayController == BoardConfig::DisplayController::UC8279) {
    BoardConfig::selectDevice(BoardConfig::Board::XteinkX3Uc8279);
  }
  g_display.setDisplayX3();
#endif
  const auto& d = BoardConfig::ACTIVE.display;
  SPI.begin(d.sclk, spiMisoPin(), d.mosi, d.cs);

  g_normalCpuMhz = getCpuFrequencyMhz();
  g_currentCpuMhz = g_normalCpuMhz;
  g_wireMutex = xSemaphoreCreateMutex();
  if (!g_epdBusySem) g_epdBusySem = xSemaphoreCreateBinary();
  g_input.begin();
  // Seed the I2C fuel gauge before the touch polling task starts using Wire.
  batteryPercent();
  g_buttonQueue = xQueueCreate(kButtonQueueLen, sizeof(uint8_t));
  if (g_input.hasTouch()) g_touchQueue = xQueueCreate(kTouchQueueLen, sizeof(TouchEvent));
  if (g_buttonQueue) xTaskCreate(buttonTask, "buttons", 3072, nullptr, 3, nullptr);
  g_sdReady = SdMan.begin();
  g_display.setBusyWaitHooks(beginBusyPowerSave, endBusyPowerSave);
  g_display.begin();
  Serial.printf("[hw] board=%s epd=%s (%ux%u)\n", BoardConfig::ACTIVE.name,
                g_display.getControllerName() ? g_display.getControllerName() : "?",
                static_cast<unsigned>(g_display.getDisplayWidth()),
                static_cast<unsigned>(g_display.getDisplayHeight()));
  g_canvas.setFramebuffer(g_display.getFrameBuffer());
  g_canvas.clear();
  return g_sdReady;
}

bool sdReady() { return g_sdReady; }

xcore::Canvas& canvas() { return g_canvas; }

const char* displayControllerName() { return g_display.getControllerName(); }
uint16_t displayWidth() { return g_display.getDisplayWidth(); }
uint16_t displayHeight() { return g_display.getDisplayHeight(); }

const uint8_t* frameBuffer() { return g_display.getFrameBuffer(); }

void restoreFrameBuffer(const uint8_t* src) {
  uint8_t* dst = g_display.getFrameBuffer();
  if (dst && src) memcpy(dst, src, xcore::Canvas::kBufferBytes);
}

bool hasFrontlight() { return BoardConfig::ACTIVE.frontlight.gpio != BoardConfig::PIN_UNASSIGNED; }

bool hasFrontlightWarmth() {
  return hasFrontlight() && BoardConfig::ACTIVE.frontlight.gpioWarm != BoardConfig::PIN_UNASSIGNED;
}

void setFrontlight(bool on, int brightness, int warmth) {
  if (!g_frontlightReady) return;
  const auto& fl = BoardConfig::ACTIVE.frontlight;
  if (fl.gpio == BoardConfig::PIN_UNASSIGNED) return;
  if (brightness < 0) brightness = 0;
  if (brightness > 100) brightness = 100;
  if (warmth < 0) warmth = 0;
  if (warmth > 100) warmth = 100;

  const uint32_t full = (1u << fl.pwmResolutionBits) - 1u;
  uint32_t totalDuty = 0;
  if (on && brightness > 0) {
    totalDuty = (full * kFrontlightGamma[brightness] + 32767u) / 65535u;
    if (totalDuty == 0) totalDuty = 1u;
  }
  const bool dual = fl.gpioWarm != BoardConfig::PIN_UNASSIGNED;
  const uint32_t warmDuty = dual ? (totalDuty * static_cast<uint32_t>(warmth) + 50u) / 100u : 0u;
  const uint32_t coolDuty = totalDuty - warmDuty;
  auto phys = [&](uint32_t logical) { return fl.activeHigh ? logical : full - logical; };
  ledcWrite(fl.gpio, phys(coolDuty));
  if (dual) ledcWrite(fl.gpioWarm, phys(warmDuty));
  g_frontlightOn = (on && brightness > 0);
  applyCpuPowerState();
}

void setPowerSaving(bool idle) {
  g_idlePowerSave = idle;
  g_buttonIdleMode.store(idle, std::memory_order_relaxed);
  applyCpuPowerState();
}

void setBleActive(bool active) {
  g_bleActive = active;
  applyCpuPowerState();
}

// The flashing clean-up refresh of whatever the canvas holds: every pixel is
// driven, so no ghosting survives it.
static void cleanRefresh() {
  const bool uc = supportsQuickUc8179();
  const bool x3 = supportsQuickX3();
  if (uc) {
    uc8179CleanRefresh(g_display.getFrameBuffer());
    g_lutLoaded = Lut::None;
    g_settlePending = false;
    g_quickSinceHold = 0;
    g_lastDisplayMs = millis();
    g_lastQuickMs = millis();  // the rails are up: idle() drops them kRailsOffAfterMs from now
    syncShadow(g_display.getFrameBuffer());
    g_cleanDone = true;
    return;
  }
  railsOff();
  if (supportsQuickSsd1677() && g_epdDeepSleep) epdWakeHardware();
  if (x3) x3WaitBusy(false);
  g_display.displayBuffer(x3 ? EInkDisplay::FULL_REFRESH : EInkDisplay::HALF_REFRESH, true);
  epdAfterSdkRefresh();
  syncShadow(g_display.getFrameBuffer());
  g_cleanDone = true;
}

void show(Refresh mode) {
  setPowerSaving(false);
  if (g_busyPowerSave) endBusyPowerSave();
  const bool uc = supportsQuickUc8179();
  const bool x3 = supportsQuickX3();
  if (uc && !g_shadow) {
    g_shadow = static_cast<uint8_t*>(heap_caps_malloc(static_cast<size_t>(kRows) * kCols, MALLOC_CAP_SPIRAM));
  }
  if (uc) allocPlanner();
  // Every update that is not a clean-up refresh is a quick one: typing, moving
  // about and whole-screen changes alike. The flashing clean-up refresh runs
  // only when asked for by name (every new screen asks for it), and for the
  // first screen after power-up: the panel still shows whatever was left on it.
  // It is never slipped in on its own account: a flash in the middle of typing
  // or of moving along a menu is not what was asked for.
  const bool quick = g_fastFrames > 0 && supportsQuick();
  const bool clean = mode == Refresh::Clean || !g_cleanDone;
  const uint32_t start = millis();
  const uint8_t* fb = g_display.getFrameBuffer();
  const Dirty dirty = rehash(fb);
  const uint32_t hashedMs = millis() - start;
  g_stage[0] = g_stage[1] = g_stage[2] = 0;
  const bool hadBaseline = g_hashValid;
  g_hashValid = true;
  if (clean) {
    cleanRefresh();
    Serial.printf("[epd] clean %u ms\n", static_cast<unsigned>(millis() - start));
    return;
  }
  if (hadBaseline && !dirty.any()) return;  // the panel already shows exactly this

  const int cols = dirty.c1 - dirty.c0 + 1;
  const int rows = dirty.r1 - dirty.r0 + 1;
  const uint32_t windowBytes = static_cast<uint32_t>(cols) * static_cast<uint32_t>(rows);
  // What the quick update sends: the one window around everything that changed
  // or, on the X4 Pro when that is too large, a window for each place.
  Dirty rects[kMaxDirtyRects];
  int nRects = 1;
  rects[0] = dirty;
  uint32_t quickBytes = windowBytes;
  bool large = false;  // X4 Pro: a large window, shown holding the pixels that do not change
  if (uc && quick && windowBytes > kMaxUcQuickBytes) {
    nRects = splitDirty(fb, rects);
    quickBytes = 0;
    for (int i = 0; i < nRects; ++i) {
      quickBytes += static_cast<uint32_t>(rects[i].c1 - rects[i].c0 + 1) * static_cast<uint32_t>(rects[i].r1 - rects[i].r0 + 1);
    }
    if (nRects == 0 || quickBytes > kMaxUcQuickBytes) {
      nRects = 1;
      rects[0] = dirty;
      quickBytes = windowBytes;
      large = true;
    }
  }
  if (quick && (mode == Refresh::ForcePage || (mode == Refresh::Page && quickBytes > kFastPageMinBytes))) {
    if (uc) uc8179TakeoverForPage(fb);  // pixels a quick update left on their way go with the page
    const bool ok = uc ? uc8179FactoryPartial(fb) : (x3 ? x3FactoryPartial(fb) : epdFactoryPartial(fb));
    if (!ok) {
      Serial.println("[epd] page partial timed out; cleaning");
      cleanRefresh();
      return;
    }
    syncShadow(fb);
    g_settlePending = false;   // OTP partial already drives full darkness; no settle pass needed
    g_quickSinceHold = 0;
    g_lastQuickMs = millis();  // keep rails-off idle timer running
    Serial.printf("[epd] page %u ms (%u bytes)\n", static_cast<unsigned>(millis() - start),
                  static_cast<unsigned>(quickBytes));
    return;
  }
  if (quick && scanModeActive()) {
    // X4 Pro: what changed is given its drive budget and the first, short scan
    // runs now; idle() runs the scans that finish it, and a change made before
    // then joins them.
    g_plan.merge(fb, g_drive, dirty.r0, dirty.r1);
    if (++g_quickSinceHold >= kHoldEvery) {
      g_quickSinceHold = 0;
      g_scanHoldNext = true;
    }
    if (!uc8179Scan("show", (millis() - start) * 1000u)) {
      uc8179ScanFailed();
      return;
    }
    g_settlePending = true;
    g_lastQuickMs = millis();
    return;
  }
  if (quick) {
    bool ok = true;
    bool anyHold = false;
    const int holdEvery = supportsQuickSsd1677() ? kHoldEverySsd : kHoldEvery;
    for (int i = 0; i < nRects && ok; ++i) {
      const bool hold = large || ++g_quickSinceHold >= holdEvery;
      if (hold) g_quickSinceHold = 0;
      anyHold = anyHold || hold;
      const Lut lut = hold ? Lut::TypeHold : Lut::Type;
      const Dirty& d = rects[i];
      const int dc = d.c1 - d.c0 + 1;
      const int dr = d.r1 - d.r0 + 1;
      ok = uc ? uc8179QuickUpdate(lut, fb, d.c0, d.r0, dc, dr)
              : (x3 ? x3QuickUpdate(lut, fb, d.c0, d.r0, dc, dr) : epdQuickUpdate(lut, fb, d.c0, d.r0, dc, dr));
    }
    if (!ok) {
      // The panel did not answer in time: fall back to a full clean refresh so
      // the screen and the controller's memories are known to agree again.
      Serial.println("[epd] quick update timed out; cleaning");
      cleanRefresh();
      return;
    }
    syncShadow(fb);
    g_settlePending = true;
    g_lastQuickMs = millis();
    Serial.printf("[epd] quick %u ms (%u bytes, %d window%s)%s  compare %u, send %u, setup %u, drive %u ms\n",
                  static_cast<unsigned>(millis() - start), static_cast<unsigned>(quickBytes), nRects,
                  nRects == 1 ? "" : "s", anyHold ? " hold" : "", static_cast<unsigned>(hashedMs),
                  static_cast<unsigned>(g_stage[0] / 1000), static_cast<unsigned>(g_stage[1] / 1000),
                  static_cast<unsigned>(g_stage[2] / 1000));
    return;
  }
  // Panel's own waveform, through the SDK; small changes as a window.
  if (supportsQuickSsd1677() && g_epdDeepSleep) {
    cleanRefresh();
    return;
  }
  if (uc || x3) {
    railsOff();
    if (uc) {
      uc8179WaitIdle(false);
      uc8179WaitPofCooldown(kUcPofBeforePonMs);  // the SDK powers the rails up itself
    } else {
      x3WaitBusy(false);
    }
  }
  const bool turnOff = uc || BoardConfig::ACTIVE.displayController == BoardConfig::DisplayController::UC8279;
  const bool window =
      mode == Refresh::Fast && windowBytes <= kMaxWindowBytes && largestFreeBlock() > windowBytes + 4096;
  if (window) {
    g_display.displayWindow(static_cast<uint16_t>(dirty.c0 * 8), static_cast<uint16_t>(dirty.r0),
                            static_cast<uint16_t>(cols * 8), static_cast<uint16_t>(rows), turnOff);
  } else {
    g_display.displayBuffer(EInkDisplay::FAST_REFRESH, turnOff);
  }
  epdAfterSdkRefresh();
  if (uc) uc8179RecordPof();  // turnOff: the SDK powered the rails down again
  syncShadow(fb);
  Serial.printf("[epd] fast %s %u ms (%u bytes)\n", window ? "window" : "frame",
                static_cast<unsigned>(millis() - start), static_cast<unsigned>(window ? windowBytes : kRows * kCols));
}

void idle() {
  if (!supportsQuick()) return;
  if (g_plan.pending()) {
    // X4 Pro: carry on driving what the last quick update began, a scan at a
    // time, so that a key typed meanwhile waits for one scan at most.
    setPowerSaving(false);
    if (!uc8179Scan("idle")) uc8179ScanFailed();
    g_lastQuickMs = millis();
    return;
  }
  if (g_railsOn) {
    const uint32_t since = millis() - g_lastQuickMs;
    if (g_settlePending && since >= kSettleAfterMs) {
      setPowerSaving(false);
      if (supportsQuickUc8179()) {
        uc8179Settle();
      } else if (supportsQuickX3()) {
        x3Settle();
      } else {
        epdSettle();
      }
      g_lastQuickMs = millis() - kSettleAfterMs;  // keep the rails-off timer measuring from the last real update
    }
    if (since >= kRailsOffAfterMs) {
      setPowerSaving(false);
      railsOff();
    }
  }
  if (supportsQuickSsd1677() && g_fastFrames > 0 && !g_railsOn && !g_epdDeepSleep && g_cleanDone &&
      (millis() - g_lastDisplayMs >= kSsdDeepSleepAfterMs)) {
    setPowerSaving(false);
    epdEnterIdleSleep();
  }
}

void parkPanel() {
  if (!supportsQuick()) return;
  if (g_plan.pending()) {
    setPowerSaving(false);
    uc8179FinishScans();
  }
  if (g_railsOn) {
    setPowerSaving(false);
    if (g_settlePending) {
      if (supportsQuickUc8179()) {
        uc8179Settle();
      } else if (supportsQuickX3()) {
        x3Settle();
      } else {
        epdSettle();
      }
    }
    railsOff();
  }
  if (supportsQuickSsd1677() && g_fastFrames > 0 && g_cleanDone && !g_epdDeepSleep) {
    setPowerSaving(false);
    epdEnterIdleSleep();
  }
}

void printPanelRegisters() {
  if (!supportsQuickSsd1677()) {
    Serial.printf("OK epd board=%s ctrl=%s frames=%d rails=%d\n", BoardConfig::ACTIVE.name,
                  g_display.getControllerName() ? g_display.getControllerName() : "?", g_fastFrames,
                  g_railsOn ? 1 : 0);
    return;
  }
  if (g_epdDeepSleep) {
    Serial.printf("OK epd sleep=1 vcom_written=%d rails=0\n", g_vcom);
    return;
  }
  // 0x2F status (bits 1..0 are the chip id, 01), 0x2D the factory settings:
  // VCOM selection, VCOM, five display-mode bytes, four waveform-version bytes.
  uint8_t status[2] = {};
  uint8_t otp[12] = {};
  uint8_t temp[3] = {};
  epdRead(0x2F, status, sizeof(status));
  epdRead(0x2D, otp, sizeof(otp));
  epdRead(0x1B, temp, sizeof(temp));
  Serial.printf("OK epd status=%02x %02x otp=", status[0], status[1]);
  for (uint8_t b : otp) Serial.printf("%02x ", b);
  Serial.printf("temp=%02x %02x %02x vcom_written=%d rails=%d sleep=0\n", temp[0], temp[1], temp[2], g_vcom,
                g_railsOn ? 1 : 0);
}

void setVcom(int value) {
  g_vcom = value;
  g_lutLoaded = Lut::None;
}

void setButtonLog(bool enabled) { g_buttonLog.store(enabled, std::memory_order_relaxed); }

void printButtons() {
  InputManager::ButtonAdcSample g1{-1, -1, -1}, g2{-1, -1, -1};
  int mv1 = -1, mv2 = -1;
  uint8_t pressedMask = 0;
  bool pwrPhys = false;
  const int8_t pwrPin = BoardConfig::ACTIVE.input.power;
  int pwrLevel = -1;
  const bool adcLadder = BoardConfig::ACTIVE.inputStyle == BoardConfig::InputStyle::XteinkAdcLadder;
  if (g_wireMutex) xSemaphoreTake(g_wireMutex, portMAX_DELAY);
  if (adcLadder) {
    g_input.readButtonAdc(g1, g2);
    mv1 = analogReadMilliVolts(InputManager::BUTTON_ADC_PIN_1);
    mv2 = analogReadMilliVolts(InputManager::BUTTON_ADC_PIN_2);
  }
  for (uint8_t idx = 0; idx <= InputManager::BTN_POWER; ++idx) {
    if (g_input.isPressed(idx)) pressedMask |= static_cast<uint8_t>(1u << idx);
  }
  if (pwrPin >= 0) pwrLevel = digitalRead(pwrPin);
  pwrPhys = g_input.isPowerButtonPhysicallyPressed();
  if (g_wireMutex) xSemaphoreGive(g_wireMutex);
  Serial.printf(
      "OK buttons style=%d ticks=%u pressed=0x%02x adc1=pin%d:%d(%dmV,btn=%d) adc2=pin%d:%d(%dmV,btn=%d) "
      "pwr=pin%d:%d(phys=%d)\n",
      static_cast<int>(BoardConfig::ACTIVE.inputStyle),
      static_cast<unsigned>(g_buttonTicks.load(std::memory_order_relaxed)), static_cast<unsigned>(pressedMask),
      g1.pin, g1.raw, mv1, g1.button, g2.pin, g2.raw, mv2, g2.button, static_cast<int>(pwrPin), pwrLevel,
      pwrPhys ? 1 : 0);
}

void setUcFrameRate(int pll) {
#if FREEINK_DEVICE_X3
  if (supportsQuickUc8253X3()) {
    g_x3Pll = pll > 0x0F ? 0x0F : pll;
    g_lutLoaded = Lut::None;
    return;
  }
#endif
  g_ucPll = pll > 0x0F ? 0x0F : pll;
  g_lutLoaded = Lut::None;  // the hold and settle lengths follow the rate
}

void setFastFrames(int frames) {
  if (frames < 0) frames = 0;
  if (frames > 60) frames = 60;
  if (frames != g_fastFrames) g_lutLoaded = Lut::None;
  g_fastFrames = frames;
  // The scans' budget per pixel is the same number of frames, as far as its
  // counter goes.
  if (frames > 0) {
    g_drive.frames = static_cast<uint8_t>(frames > xcore::DrivePlanner::kMaxFrames ? xcore::DrivePlanner::kMaxFrames : frames);
  }
  if (frames == 0) railsOff();
}

void setScanMode(bool on) {
  if (on == g_scanMode) return;
  if (!on && supportsQuickUc8179()) uc8179FinishScans();  // the single-shot update starts from a settled panel
  g_scanMode = on;
}

bool scanMode() { return g_scanMode; }

bool scanModeAvailable() { return supportsQuickUc8179() && g_plan.ready(); }

void setScanClockSave(bool on) { g_scanClockSave = on; }

void setScanTuning(int firstFrames, int maxFrames, int overdrive, int reverseMargin) {
  const int top = xcore::DrivePlanner::kMaxFrames;
  auto clamp = [](int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); };
  if (firstFrames >= 0) g_drive.firstFrames = static_cast<uint8_t>(clamp(firstFrames, 0, top));
  if (maxFrames >= 0) g_drive.maxFrames = static_cast<uint8_t>(clamp(maxFrames, 1, top));
  if (overdrive >= 0) g_drive.overdrive = static_cast<uint8_t>(clamp(overdrive, 0, top));
  if (reverseMargin >= 0) g_drive.reverseMargin = static_cast<uint8_t>(clamp(reverseMargin, 0, top));
}

void printScanStatus() {
  const ScanTotals& t = g_scanTotals;
  const unsigned n = t.scans ? t.scans : 1;
  Serial.printf("OK scan mode=%d active=%d clocksave=%d budget=%u first=%u max=%u overdrive=%u margin=%u pending=%u px; "
                "%u scans (%u with hold, %u sent a new image), mean %u.%u ms a scan of which refresh %u.%u ms, "
                "mean %u.%u frames\n",
                g_scanMode ? 1 : 0, scanModeActive() ? 1 : 0, g_scanClockSave ? 1 : 0, static_cast<unsigned>(g_drive.frames),
                static_cast<unsigned>(g_drive.firstFrames), static_cast<unsigned>(g_drive.maxFrames),
                static_cast<unsigned>(g_drive.overdrive), static_cast<unsigned>(g_drive.reverseMargin),
                static_cast<unsigned>(g_plan.pendingPixels()), static_cast<unsigned>(t.scans),
                static_cast<unsigned>(t.holds), static_cast<unsigned>(t.newSends),
                static_cast<unsigned>(t.totalUs / n / 1000), static_cast<unsigned>(t.totalUs / n / 100 % 10),
                static_cast<unsigned>(t.driveUs / n / 1000), static_cast<unsigned>(t.driveUs / n / 100 % 10),
                static_cast<unsigned>(t.frames / n), static_cast<unsigned>(t.frames * 10 / n % 10));
  g_scanTotals = ScanTotals{};
}

void benchScans() { uc8179BenchScans(); }

int defaultFastFrames() {
  switch (BoardConfig::ACTIVE.displayController) {
    case BoardConfig::DisplayController::SSD1677:
      return 4;
    case BoardConfig::DisplayController::UC8179:
      return 12;
    case BoardConfig::DisplayController::UC8253:
      return 11;
    case BoardConfig::DisplayController::UC8279:
      return FREEINK_DEVICE_X3 ? 12 : 0;
    default:
      return 0;
  }
}

int fastFrames() { return g_fastFrames; }

bool pollButton(xcore::KeyEvent& ev) {
  uint8_t key = 0;
  if (!g_buttonQueue || xQueueReceive(g_buttonQueue, &key, 0) != pdTRUE) return false;
  ev = xcore::KeyEvent{};
  ev.key = static_cast<xcore::Key>(key);
  return true;
}

void drainBackButtons() {
  if (!g_buttonQueue) return;
  uint8_t kept[kButtonQueueLen];
  int keptCount = 0;
  uint8_t raw = 0;
  for (int i = 0; i < kButtonQueueLen && xQueueReceive(g_buttonQueue, &raw, 0) == pdTRUE; ++i) {
    const auto k = static_cast<xcore::Key>(raw);
    if (k == xcore::Key::BtnBack || k == xcore::Key::BtnBackLong) continue;
    kept[keptCount++] = raw;
  }
  for (int i = 0; i < keptCount; ++i) xQueueSend(g_buttonQueue, &kept[i], 0);
}

void registerInputTask() { g_inputTask.store(xTaskGetCurrentTaskHandle(), std::memory_order_release); }

void notifyInput() {
  TaskHandle_t t = g_inputTask.load(std::memory_order_acquire);
  if (t) xTaskNotifyGive(t);
}

void waitInput(uint32_t maxMs) {
  if (maxMs == 0) return;
  const TickType_t ticks = pdMS_TO_TICKS(maxMs);
  ulTaskNotifyTake(pdTRUE, ticks > 0 ? ticks : 1);
}

bool hasTouch() { return g_input.hasTouch(); }

bool pollTouch(TouchEvent& ev) {
  return g_touchQueue && xQueueReceive(g_touchQueue, &ev, 0) == pdTRUE;
}

bool touchDown(float& nx, float& ny) {
  if (!g_input.hasTouch()) return false;
  portENTER_CRITICAL(&g_touchLiveMux);
  const bool down = g_touchDown;
  if (down) {
    nx = g_touchLiveNx;
    ny = g_touchLiveNy;
  }
  portEXIT_CRITICAL(&g_touchLiveMux);
  return down;
}

int batteryPercent() {
  static const BatteryMonitor battery;
  static uint32_t readAt = 0;
  static int cached = 0;
  static bool hasValid = false;
  const uint32_t now = millis();
  // The reading taken while starting up is made under load and comes out low,
  // so in the first half minute it is replaced after a few seconds, not a minute.
  const uint32_t maxAge = !hasValid ? kBatteryRetryMs : now < 30000 ? 5000 : kBatteryCacheMs;
  if (readAt == 0 || now - readAt > maxAge) {
    if (g_wireMutex) xSemaphoreTake(g_wireMutex, portMAX_DELAY);
    uint16_t pct = 0;
    bool ok = false;
#if FREEINK_DEVICE_X4
    // The X4 measures the cell's voltage, which dips for a moment whenever the
    // radio or the screen draws current: one sample caught in a dip showed a
    // full battery as 90%. The highest of a few samples is the nearest to the
    // cell at rest; and a change of level has to clear its boundary by a margin
    // (the SDK's hysteresis) before it is shown.
    uint16_t mv = 0;
    for (int i = 0; i < 4; ++i) {
      const uint16_t sample = battery.readMillivolts();
      if (sample > mv) mv = sample;
      if (i < 3) delay(2);
    }
    if (mv > 0) {
      pct = BatteryMonitor::percentageFromMillivolts(mv, hasValid ? static_cast<uint16_t>(cached) : 0xFFFF);
      ok = true;
    }
#else
    ok = battery.readPercentageChecked(pct);
#endif
    if (g_wireMutex) xSemaphoreGive(g_wireMutex);
    readAt = now ? now : 1;
    if (ok) {
      cached = static_cast<int>(pct > 100 ? 100 : pct);
      hasValid = true;
    }
  }
  return cached;
}

int batteryMillivolts() {
  static const BatteryMonitor battery;
  if (g_wireMutex) xSemaphoreTake(g_wireMutex, portMAX_DELAY);
  const int mv = battery.readMillivolts();
  if (g_wireMutex) xSemaphoreGive(g_wireMutex);
  return mv;
}

uint32_t freeHeap() { return ESP.getFreeHeap(); }

uint32_t largestFreeBlock() { return heap_caps_get_largest_free_block(MALLOC_CAP_8BIT); }

void deepSleep() {
  setPowerSaving(false);
  endBusyPowerSave();
  parkFrontlight(true);
  railsOff();
  g_input.prepareForDeepSleep();
  SdMan.shutdown();
  if (!(supportsQuickSsd1677() && g_epdDeepSleep)) {
    g_display.deepSleep();
  }
  freeink::PowerManager::deepSleepUntilPowerButton();
}

void restart() {
  setPowerSaving(false);
  endBusyPowerSave();
  parkFrontlight(false);
  railsOff();
  SdMan.shutdown();
  ESP.restart();
  for (;;) {
  }
}

bool launcherPresent() { return false; }

void exitToLauncher() {
  setPowerSaving(false);
  endBusyPowerSave();
  parkFrontlight(true);
  railsOff();
  SdMan.shutdown();
  esp_sleep_enable_timer_wakeup(200 * 1000ULL);
  esp_deep_sleep_start();
  for (;;) {
  }
}

// --- Two firmwares on one device -------------------------------------------
//
// With the two-slot layout (partitions_dual.csv) the bootloader starts whichever
// app slot the "otadata" partition names. That partition is two 4 KB sectors,
// each holding one 32-byte record; the valid record with the higher sequence
// number wins, and (sequence - 1) % 2 is the slot. Switching means writing a
// record with the next suitable sequence number into the sector not in use.
//
// The record is written directly rather than with esp_ota_set_boot_partition(),
// whose image check fails on this hardware. The method is the one CrossPoint
// Reader uses to switch slots (src/network/OtaBootSwitch.cpp, MIT licence).

namespace {

struct BootRecord {
  uint32_t sequence;
  uint8_t label[20];
  uint32_t state;
  uint32_t crc;
};
static_assert(sizeof(BootRecord) == 32, "must match the bootloader's esp_ota_select_entry_t");

constexpr uint32_t kSector = 4096;
constexpr uint32_t kStateInvalid = 3;
constexpr uint32_t kStateAborted = 4;
constexpr uint32_t kStateUndefined = 0xFFFFFFFFu;  // "use it, nothing to verify"

uint32_t bootRecordCrc(uint32_t sequence) {
  return esp_rom_crc32_le(UINT32_MAX, reinterpret_cast<const uint8_t*>(&sequence), sizeof(sequence));
}

const esp_partition_t* bootRecords() {
  const esp_partition_t* p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, nullptr);
  return p && p->size >= 2 * kSector ? p : nullptr;
}

const esp_partition_t* otherApp() {
  static const esp_partition_t* const found = []() -> const esp_partition_t* {
    const esp_partition_t* running = esp_ota_get_running_partition();
    if (!running || !bootRecords()) return nullptr;
    esp_partition_subtype_t wanted;
    if (running->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0) {
      wanted = ESP_PARTITION_SUBTYPE_APP_OTA_1;
    } else if (running->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1) {
      wanted = ESP_PARTITION_SUBTYPE_APP_OTA_0;
    } else {
      return nullptr;
    }
    const esp_partition_t* other = esp_partition_find_first(ESP_PARTITION_TYPE_APP, wanted, nullptr);
    if (!other) return nullptr;
    // An app image starts with the image magic and, after the image header (24
    // bytes) and the first segment header (8), the app descriptor's magic word.
    uint8_t head[36] = {};
    if (esp_partition_read(other, 0, head, sizeof(head)) != ESP_OK) return nullptr;
    uint32_t descriptorMagic = 0;
    memcpy(&descriptorMagic, head + 32, sizeof(descriptorMagic));
    if (head[0] != 0xE9 || descriptorMagic != 0xABCD5432u) return nullptr;
    return other;
  }();
  return found;
}

}  // namespace

bool otherAppPresent() { return otherApp() != nullptr; }

bool switchToOtherApp() {
  const esp_partition_t* dest = otherApp();
  const esp_partition_t* records = bootRecords();
  if (!dest || !records) return false;

  BootRecord slots[2] = {};
  if (esp_partition_read(records, 0, &slots[0], sizeof(BootRecord)) != ESP_OK ||
      esp_partition_read(records, kSector, &slots[1], sizeof(BootRecord)) != ESP_OK) {
    return false;
  }
  int active = -1;
  uint32_t activeSequence = 0;
  for (int i = 0; i < 2; ++i) {
    if (slots[i].sequence == 0xFFFFFFFFu || slots[i].crc != bootRecordCrc(slots[i].sequence)) continue;
    if (slots[i].state == kStateInvalid || slots[i].state == kStateAborted) continue;
    if (active < 0 || slots[i].sequence > activeSequence) {
      active = i;
      activeSequence = slots[i].sequence;
    }
  }

  const uint32_t numOta = std::max<uint32_t>(2u, esp_ota_get_app_partition_count());
  const uint32_t destIndex =
      static_cast<uint32_t>(dest->subtype) - static_cast<uint32_t>(ESP_PARTITION_SUBTYPE_APP_OTA_0);
  uint32_t sequence = activeSequence + 1;
  while ((sequence - 1u) % numOta != destIndex) ++sequence;

  BootRecord next = {};
  next.sequence = sequence;
  memset(next.label, 0xFF, sizeof(next.label));
  next.state = kStateUndefined;
  next.crc = bootRecordCrc(sequence);

  // Into the sector not in use, so the record in force stays intact until the
  // new one is complete: a power cut in between leaves the device on XType.
  const uint32_t offset = active == 0 ? kSector : 0;
  BootRecord check = {};
  if (esp_partition_erase_range(records, offset, kSector) != ESP_OK ||
      esp_partition_write(records, offset, &next, sizeof(next)) != ESP_OK ||
      esp_partition_read(records, offset, &check, sizeof(check)) != ESP_OK ||
      memcmp(&check, &next, sizeof(next)) != 0) {
    Serial.println("[boot] could not write the boot record");
    return false;
  }
  Serial.printf("[boot] next start: %s (record %u, sequence %u)\n", dest->label, static_cast<unsigned>(offset / kSector),
                static_cast<unsigned>(sequence));
  setPowerSaving(false);
  endBusyPowerSave();
  parkFrontlight(false);
  railsOff();
  SdMan.shutdown();
  ESP.restart();
  for (;;) {
  }
}

}  // namespace hw
