// Board glue for the Xteink X4: display, buttons, SD card, battery, sleep.
#pragma once
#include <cstdint>

#include "xcore/Canvas.h"
#include "xcore/HidKeyboard.h"

namespace hw {

// Brings up serial, buttons, SD card and the display. Returns false when no SD
// card could be mounted (the display still works, to say so).
bool begin();
bool sdReady();

xcore::Canvas& canvas();
// Runtime display identity/geometry reported by the active panel driver.
const char* displayControllerName();
uint16_t displayWidth();
uint16_t displayHeight();
// The panel-layout framebuffer behind the canvas (for the console's screen dump).
const uint8_t* frameBuffer();
void restoreFrameBuffer(const uint8_t* src);

// Backlight / frontlight (X4 Pro dual cool/warm PWM). Safe no-op on X4.
bool hasFrontlight();
bool hasFrontlightWarmth();
void setFrontlight(bool on, int brightness, int warmth);

// Two kinds of update make up the whole experience:
//   Fast  - typing, moving along a menu, typing a name: only what changed is
//           driven, at once, with no flash.
//   Clean - a new screen: a note opened or created, a menu or submenu opened,
//           the text moved on by half a page, another page of a long list. The
//           whole screen is refreshed (it flashes), and quick updates follow.
// Page and ForcePage are whole-screen updates without the flash, for panels
// that come up over the current screen (the backlight panel, the touch
// keyboard, the selection bar) and for the notices shown before long work.
enum class Refresh {
  Fast,       // quick black/white update; leaves faint ghosting that accumulates
  Page,       // whole-screen change without a flash; cleans up if enough updates have piled up
  Clean,      // always a flashing clean-up refresh
  ForcePage,  // always use crisp full-panel partial waveform even when only one row changed
};
// Pushes the canvas to the panel. Blocks until the panel has finished.
void show(Refresh mode = Refresh::Fast);

// Fast updates normally use the panel's built-in partial waveform (about half a
// second). With frames > 0 they use XType's own quick update instead, which
// drives only the pixels that changed, for that many 20 ms frames: much quicker,
// with lighter blacks and more ghosting until the next clean-up refresh.
void setFastFrames(int frames);
int defaultFastFrames();
// X4 Pro: the UC8179's frame-rate setting (register 0x30, 0..15) during quick
// updates; negative leaves the controller's own (50 Hz).
void setUcFrameRate(int pll);
int fastFrames();
// X4 Pro (UC8179) only: how the quick updates are driven. On (the default), a
// change is given a per-pixel budget of drive frames and goes out as a run of
// short scans: the first within show(), so that it is on the screen sooner,
// the rest from idle() between keystrokes, joined by whatever changes
// meanwhile. Off, each quick update is a single refresh that drives all its
// frames at once, as on every other device (where this does nothing).
void setScanMode(bool on);
bool scanMode();
// Whether this device has the choice at all (an X4 Pro with the UC8179 panel,
// after its first refresh): Settings offers it only then.
bool scanModeAvailable();
// Whether the CPU clock is lowered while a scan's refresh runs, as it is during
// a single refresh.
void setScanClockSave(bool on);
// Frames in the first scan of a change (0: no short first scan), the longest
// scan, how far past its budget a pixel may be driven so that a scan finishes
// others, and the extra frames for a pixel turned back mid-way. Negative
// leaves a value as it is.
void setScanTuning(int firstFrames, int maxFrames, int overdrive, int reverseMargin);
// Over the USB console: the scan settings and timings since last asked; and a
// timing of refreshes of every shape that drive nothing, to see what a scan
// costs beyond its frames.
void printScanStatus();
void benchScans();
// Diagnostics over the USB console: prints the panel controller's status and
// factory settings; sets the VCOM value the quick updates write (negative:
// leave the controller's own).
void printPanelRegisters();
void setVcom(int value);
void printButtons();
void setButtonLog(bool enabled);
// Call often while waiting for input: runs the settle pass after a pause in
// quick updates, and powers the panel's rails down after a longer one.
void idle();
// Settles any pending quick update and powers the panel's rails down before
// long blocking work (Wi-Fi/BLE/TLS) where idle() will not run.
void parkPanel();

// Polls the device buttons; returns true and fills `ev` for one press edge.
bool pollButton(xcore::KeyEvent& ev);
// Discards stale Back / Home-key presses queued before a screen settled.
void drainBackButtons();

// Wakes the app input loop immediately when BLE HID reports or buttons arrive.
void registerInputTask();
void notifyInput();
void waitInput(uint32_t maxMs);

// Adaptive power saving (lowers CPU clock and polling cadence when idle).
void setPowerSaving(bool idle);
void setBleActive(bool active);

// Touch support (X4 Pro GT911). When hasTouch() is false, pollTouch() returns false.
bool hasTouch();
struct TouchEvent {
  float nx = 0;
  float ny = 0;
  float endNx = 0;
  float endNy = 0;
  uint32_t atMs = 0;
  bool longPress = false;
  bool swipe = false;
  bool holdMove = false;
  bool holdEnd = false;
};
bool pollTouch(TouchEvent& ev);
// True while a finger is currently on the glass; writes the current normalized
// native-panel coordinates [0, 1] for live slider dragging.
bool touchDown(float& nx, float& ny);

// 0..100, cached for a minute at a time.
int batteryPercent();
// The battery voltage as measured now, in millivolts (0 if it could not be read).
int batteryMillivolts();

uint32_t freeHeap();
uint32_t largestFreeBlock();

// Call first thing at start-up, before begin(). Waking from sleep takes a long
// press: if the power button woke the device and is let go within half a second
// of the firmware starting, the device goes straight back to sleep, with the
// sleep screen untouched. Returns only if the device is to start.
void confirmWake();

// Puts the panel and the chip to sleep until the power button is pressed.
// The caller draws the sleep screen first. Does not return.
[[noreturn]] void deepSleep();
[[noreturn]] void restart();
// Hands control back to Launcher. Launcher's bootloader starts Launcher after a
// power-on or a deep-sleep wake and the installed app after any other reset, so
// this takes a 0.2 s deep sleep rather than a plain restart. Does not return.
[[noreturn]] void exitToLauncher();
// Whether Launcher-X4 is installed alongside XType. False when XType is the
// only firmware on the device (see scripts/flash_standalone.sh).
bool launcherPresent();

// Whether a second firmware (CrossPoint) is installed next to XType: the device
// has the two-slot layout of scripts/flash_dual.sh and the slot XType is not
// running from holds an app.
bool otherAppPresent();
// Makes the other app the one the device starts from now on (until it switches
// back) and restarts into it. The caller saves everything first. Returns, with
// false, only if the change could not be written.
bool switchToOtherApp();

}  // namespace hw
