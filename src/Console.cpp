#include "Console.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <BleKeyboardHost.h>
#include <SDCardManager.h>
#include <mbedtls/base64.h>

#include "Hw.h"
#include "Net.h"
#include "Keyboard.h"
#include "Storage.h"
#include "Version.h"
#include "xcore/KeyLayout.h"
#include "xcore/Ui.h"

namespace console {

namespace {

using xcore::Key;
using xcore::KeyEvent;

constexpr size_t kMaxLine = 400;
constexpr int kQueueLen = 96;

char g_line[kMaxLine + 1];
size_t g_len = 0;
bool g_overlong = false;

KeyEvent g_queue[kQueueLen];
int g_head = 0;
int g_tail = 0;

// How long a log line may wait for room in the USB serial buffer. 0 (the
// default, see hw::begin) never waits. "xt txwait <ms>" changes it, to
// reproduce what waiting costs when nobody reads the port.
uint32_t g_logWaitMs = 0;
// A reply to a command is worth waiting for: whoever sent it is reading.
constexpr uint32_t kReplyWaitMs = 100;

// "xt replay": types by itself, so the port can be closed while it runs. It
// alternates a letter and Backspace (leaving the text as it was) and records
// how late each key was handed to the app, which is how long the app was held
// up by something else.
struct Replay {
  int left = 0;
  int total = 0;
  uint32_t gapMs = 0;
  uint32_t nextMs = 0;
  uint32_t maxLateMs = 0;
  uint32_t sumLateMs = 0;
  uint32_t startedMs = 0;
  uint32_t finishedMs = 0;
} g_replay;

bool push(const KeyEvent& ev) {
  const int next = (g_head + 1) % kQueueLen;
  if (next == g_tail) return false;
  g_queue[g_head] = ev;
  g_head = next;
  return true;
}

struct NamedKey {
  const char* name;
  Key key;
  char ch;
  bool ctrl;
  bool shift;
};
constexpr NamedKey kKeys[] = {
    {"enter", Key::Enter, 0, false, false},          {"esc", Key::Escape, 0, false, false},
    {"bksp", Key::Backspace, 0, false, false},       {"del", Key::Delete, 0, false, false},
    {"tab", Key::Tab, 0, false, false},              {"up", Key::Up, 0, false, false},
    {"down", Key::Down, 0, false, false},            {"left", Key::Left, 0, false, false},
    {"right", Key::Right, 0, false, false},          {"home", Key::Home, 0, false, false},
    {"end", Key::End, 0, false, false},              {"pgup", Key::PageUp, 0, false, false},
    {"pgdn", Key::PageDown, 0, false, false},        {"shift-up", Key::Up, 0, false, true},
    {"shift-down", Key::Down, 0, false, true},       {"shift-left", Key::Left, 0, false, true},
    {"shift-right", Key::Right, 0, false, true},     {"shift-home", Key::Home, 0, false, true},
    {"shift-end", Key::End, 0, false, true},         {"shift-pgup", Key::PageUp, 0, false, true},
    {"shift-pgdn", Key::PageDown, 0, false, true},   {"shift-ctrl-left", Key::Left, 0, true, true},
    {"shift-ctrl-right", Key::Right, 0, true, true}, {"ctrl-home", Key::Home, 0, true, false},
    {"ctrl-shift-down", Key::Down, 0, true, true},   {"shift-ctrl-down", Key::Down, 0, true, true},
    {"ctrl-end", Key::End, 0, true, false},          {"ctrl-left", Key::Left, 0, true, false},
    {"ctrl-right", Key::Right, 0, true, false},      {"ctrl-bksp", Key::Backspace, 0, true, false},
    {"ctrl-s", Key::Char, 's', true, false},         {"ctrl-r", Key::Char, 'r', true, false},
    {"ctrl-o", Key::Char, 'o', true, false},         {"ctrl-m", Key::Char, 'm', true, false},
    {"ctrl-z", Key::Char, 'z', true, false},         {"ctrl-shift-z", Key::Char, 'z', true, true},
    {"ctrl-l", Key::Char, 'l', true, false},         {"ctrl-a", Key::Char, 'a', true, false},
    {"ctrl-f", Key::Char, 'f', true, false},         {"ctrl-h", Key::Char, 'h', true, false},
    {"ctrl-b", Key::Char, 'b', true, false},         {"ctrl-i", Key::Char, 'i', true, false},
    {"ctrl-u", Key::Char, 'u', true, false},         {"ctrl-comma", Key::Char, ',', true, false},
    {"ctrl-shift-1", Key::Char, '1', true, true},    {"ctrl-shift-2", Key::Char, '2', true, true},
    {"ctrl-shift-3", Key::Char, '3', true, true},
    {"ctrl-shift-7", Key::Char, '7', true, true},    {"ctrl-shift-8", Key::Char, '8', true, true},
    {"ctrl-c", Key::Char, 'c', true, false},         {"ctrl-x", Key::Char, 'x', true, false},
    {"ctrl-v", Key::Char, 'v', true, false},         {"ctrl-plus", Key::Char, '=', true, false},
    {"ctrl-minus", Key::Char, '-', true, false},     {"btn-back", Key::BtnBack, 0, false, false},
    {"btn-back-long", Key::BtnBackLong, 0, false, false},
    {"btn-ok", Key::BtnConfirm, 0, false, false},
    {"btn-ok-long", Key::BtnConfirmLong, 0, false, false},
    {"btn-left", Key::BtnLeft, 0, false, false},     {"btn-right", Key::BtnRight, 0, false, false},
    {"btn-up", Key::BtnUp, 0, false, false},         {"btn-down", Key::BtnDown, 0, false, false},
    {"btn-power", Key::BtnPower, 0, false, false},   {"btn-power-long", Key::BtnPowerLong, 0, false, false},
    {"light", Key::BtnLight, 0, false, false},
};

void cmdConfig(char* args) {
  char* id = strtok(args, " ");
  char* secret = strtok(nullptr, " ");
  if (!id || !secret || strtok(nullptr, " ")) {
    Serial.println("ERR usage: xt config <client_id> <client_secret>");
    return;
  }
  Serial.println(storage::setGoogleClient(id, secret) ? "OK config saved" : "ERR could not write /XType/config.json");
}

void cmdInfo() {
  Serial.printf("OK free=%u largest=%u battery=%d%% (%d mV) sd=%d ble_running=%d ble_connected=%d ble_paired=%u\n",
                static_cast<unsigned>(hw::freeHeap()), static_cast<unsigned>(hw::largestFreeBlock()),
                hw::batteryPercent(), hw::batteryMillivolts(), hw::sdReady() ? 1 : 0, BleHid.isRunning() ? 1 : 0, BleHid.isConnected() ? 1 : 0,
                static_cast<unsigned>(BleHid.pairedCount()));
}

void cmdType(const char* text) {
  int queued = 0;
  for (const char* p = text; *p; ++p) {
    KeyEvent ev;
    char c = *p;
    if (c == '\\' && p[1] == 'n') {
      ev.key = Key::Enter;
      ++p;
    } else {
      if (c == '\\' && p[1] == '\\') ++p;
      if (c < 0x20 || c > 0x7E) continue;
      ev.key = Key::Char;
      ev.ch = c;
    }
    if (!push(ev)) {
      Serial.printf("ERR queue full after %d keys\n", queued);
      return;
    }
    ++queued;
  }
  Serial.printf("OK %d keys\n", queued);
}

void cmdKey(const char* name) {
  char buf[32];
  const char* lookup = name;
  if (strncmp(name, "cmd-", 4) == 0) {
    snprintf(buf, sizeof(buf), "ctrl-%s", name + 4);
    lookup = buf;
  } else if (strncmp(name, "shift-cmd-", 10) == 0) {
    snprintf(buf, sizeof(buf), "shift-ctrl-%s", name + 10);
    lookup = buf;
  }
  for (const NamedKey& k : kKeys) {
    if (strcmp(k.name, lookup) != 0) continue;
    KeyEvent ev;
    ev.key = k.key;
    ev.ch = k.ch;
    ev.ctrl = k.ctrl;
    ev.shift = k.shift;
    Serial.println(push(ev) ? "OK" : "ERR queue full");
    return;
  }
  Serial.println("ERR unknown key");
}

void cmdScreen() {
  const uint8_t* fb = hw::frameBuffer();
  if (!fb) {
    Serial.println("ERR no framebuffer");
    return;
  }
  const size_t total = xcore::Canvas::kBufferBytes;
  Serial.printf("SCREEN %d %d %d\n", xcore::Canvas::kPanelW, xcore::Canvas::kPanelH,
                static_cast<int>(hw::canvas().orientation()));
  unsigned char out[80];
  for (size_t off = 0; off < total; off += 57) {
    const size_t n = total - off < 57 ? total - off : 57;
    size_t written = 0;
    mbedtls_base64_encode(out, sizeof(out), &written, fb + off, n);
    Serial.write(out, written);
    Serial.write('\n');
  }
  Serial.println("END");
}

void run(char* line) {
  if (strncmp(line, "xt ", 3) != 0) return;  // not for us (boot noise, stray input)
  char* cmd = line + 3;
  if (strncmp(cmd, "config ", 7) == 0) {
    cmdConfig(cmd + 7);
  } else if (strcmp(cmd, "info") == 0) {
    cmdInfo();
  } else if (strcmp(cmd, "version") == 0) {
    Serial.printf("OK XType %s commit %s built %s (%s)\n", version::firmware(), version::commit(), version::build(),
                  version::environment());
  } else if (strncmp(cmd, "type ", 5) == 0) {
    cmdType(cmd + 5);
  } else if (strncmp(cmd, "key ", 4) == 0) {
    cmdKey(cmd + 4);
  } else if (strcmp(cmd, "screen") == 0) {
    cmdScreen();
  } else if (strncmp(cmd, "tz ", 3) == 0) {
    Serial.println(storage::setTimezone(cmd + 3) ? "OK time zone saved" : "ERR could not write /XType/config.json");
  } else if (strcmp(cmd, "time") == 0) {
    Serial.printf("OK clock %s: %s (tz %s)\n", storage::clockValid() ? "set" : "not set",
                  storage::formatWhen(storage::now(), false).c_str(), storage::timezone().c_str());
  } else if (strncmp(cmd, "lut ", 4) == 0) {
    hw::setFastFrames(atoi(cmd + 4));
    Serial.printf("OK fast frames=%d (not saved)\n", hw::fastFrames());
  } else if (strcmp(cmd, "layout") == 0 || strncmp(cmd, "layout ", 7) == 0) {
    if (cmd[6] == ' ') {
      const int index = xcore::keyLayoutIndex(cmd + 7);
      if (index < 0) {
        Serial.println("ERR no such layout (ids: us, fr, de, es, uk, ro, ...; see Settings > Keyboard layout)");
        return;
      }
      keyboard::setLayout(index);
    }
    const xcore::KeyLayout& layout = xcore::keyLayout(keyboard::layout());
    Serial.printf("OK keyboard layout %s (%s)%s\n", layout.id, layout.name, cmd[6] == ' ' ? ", not saved" : "");
  } else if (strncmp(cmd, "hid ", 4) == 0) {
    // Keys as a keyboard would report them, decoded with the layout in use: a
    // layout can be tried without a keyboard of that country. The decoder is
    // this command's own, and keeps a dead key waiting from one line to the next.
    static xcore::HidKeyboard decoder;
    if (decoder.layout() != keyboard::layout()) decoder.setLayout(keyboard::layout());
    char* tok = strtok(cmd + 4, " ");
    const unsigned long mods = tok ? strtoul(tok, nullptr, 16) : 0x100;
    int keys = 0;
    int events = 0;
    while (mods <= 0xFF && (tok = strtok(nullptr, " ")) != nullptr) {
      const unsigned long usage = strtoul(tok, nullptr, 16);
      if (usage == 0 || usage > 0xFF) break;
      const uint8_t down[8] = {static_cast<uint8_t>(mods), 0, static_cast<uint8_t>(usage), 0, 0, 0, 0, 0};
      const uint8_t up[8] = {static_cast<uint8_t>(mods), 0, 0, 0, 0, 0, 0, 0};
      decoder.feed(down, sizeof(down), millis());
      decoder.feed(up, sizeof(up), millis());
      ++keys;
      KeyEvent ev;
      while (decoder.pop(ev)) {
        if (push(ev)) ++events;
      }
    }
    if (keys == 0) {
      Serial.println("ERR usage: xt hid <mods hex> <usage hex>...");
    } else {
      Serial.printf("OK %d keys, %d typed%s\n", keys, events, decoder.deadKeyPending() ? ", an accent waits for its letter" : "");
    }
  } else if (strncmp(cmd, "keylog ", 7) == 0) {
    keyboard::setKeyLog(atoi(cmd + 7) != 0);
    Serial.printf("OK key logging %s (not saved)\n", atoi(cmd + 7) ? "on" : "off");
  } else if (strncmp(cmd, "pll ", 4) == 0) {
    hw::setUcFrameRate(static_cast<int>(strtol(cmd + 4, nullptr, 0)));
    Serial.printf("OK frame-rate setting %ld for quick updates (not saved)\n", strtol(cmd + 4, nullptr, 0));
  } else if (strcmp(cmd, "pipe") == 0 || strcmp(cmd, "scan") == 0) {
    hw::printScanStatus();
  } else if (strncmp(cmd, "pipe ", 5) == 0) {
    hw::setScanMode(atoi(cmd + 5) != 0);
    Serial.printf("OK quick updates as %s (not saved)\n",
                  hw::scanMode() ? "short scans with per-pixel budgets" : "single refreshes");
  } else if (strncmp(cmd, "scan ", 5) == 0) {
    int first = -1, longest = -1, overdrive = -1, margin = -1;
    if (sscanf(cmd + 5, "%d %d %d %d", &first, &longest, &overdrive, &margin) < 1) {
      Serial.println("ERR usage: xt scan <first frames> [longest scan] [overdrive] [turn-back margin]");
    } else {
      hw::setScanTuning(first, longest, overdrive, margin);
      hw::printScanStatus();
    }
  } else if (strncmp(cmd, "scansave ", 9) == 0) {
    hw::setScanClockSave(atoi(cmd + 9) != 0);
    Serial.printf("OK CPU clock %s during a scan's refresh (not saved)\n", atoi(cmd + 9) ? "lowered" : "left alone");
  } else if (strcmp(cmd, "wifiscan") == 0) {
    // What the radio hears, strongest first: to tell a device that is out of
    // range (or hears poorly) from one that is refused. Names are given only
    // for the networks saved on the device.
    const std::vector<storage::WifiCredential> saved = storage::loadWifi();
    const std::vector<net::Network> seen = net::scan();
    net::off();
    Serial.printf("OK wifiscan: %u networks\n", static_cast<unsigned>(seen.size()));
    for (const net::Network& n : seen) {
      bool mine = false;
      for (const auto& c : saved) mine = mine || c.ssid == n.ssid;
      Serial.printf("  %4d dBm  %s\n", n.rssi, mine ? n.ssid.c_str() : (n.open ? "(another network, open)" : "(another network)"));
    }
  } else if (strcmp(cmd, "scanbench") == 0) {
    hw::benchScans();
  } else if (strncmp(cmd, "txwait ", 7) == 0) {
    g_logWaitMs = static_cast<uint32_t>(strtoul(cmd + 7, nullptr, 0));
    Serial.printf("OK log lines wait up to %u ms for the port (not saved)\n", static_cast<unsigned>(g_logWaitMs));
  } else if (strncmp(cmd, "replay ", 7) == 0) {
    int keys = 0;
    int gap = 0;
    if (sscanf(cmd + 7, "%d %d", &keys, &gap) != 2 || keys < 2 || keys > 2000 || gap < 20 || gap > 5000) {
      Serial.println("ERR usage: xt replay <keys 2..2000> <gap ms 20..5000>");
    } else {
      g_replay = Replay{};
      g_replay.left = g_replay.total = keys & ~1;  // pairs, so the text ends as it began
      g_replay.gapMs = static_cast<uint32_t>(gap);
      g_replay.nextMs = millis() + 3000;  // time to close the port
      Serial.printf("OK replay of %d keys starts in 3 s\n", g_replay.total);
    }
  } else if (strcmp(cmd, "replaystat") == 0) {
    const int done = g_replay.total - g_replay.left;
    Serial.printf("OK replay keys=%d of %d max_late=%u ms mean_late=%u ms took=%u ms (ideal %u ms)\n", done,
                  g_replay.total, static_cast<unsigned>(g_replay.maxLateMs),
                  static_cast<unsigned>(done ? g_replay.sumLateMs / done : 0),
                  static_cast<unsigned>(g_replay.finishedMs - g_replay.startedMs),
                  static_cast<unsigned>(done > 1 ? (done - 1) * g_replay.gapMs : 0));
  } else if (strcmp(cmd, "splash") == 0) {
    // Shows the sleep screen without sleeping, to look at it. The next key
    // pressed in the app redraws what was there.
    hw::canvas().clear();
    xcore::ui::drawSleepScreen(hw::canvas());
    hw::show(hw::Refresh::Clean);
    Serial.println("OK sleep screen shown");
  } else if (strcmp(cmd, "kb") == 0) {
    // Asks the keyboard for its key report now and says how the guard on
    // auto-repeat has fared. (It can only be asked after a key has been typed
    // on this connection, which is how the report to ask for is known.)
    const uint32_t before = BleHid.lastAnswerMs();
    const int asked = keyboard::askNow();
    uint32_t waited = 0;
    while (asked > 0 && BleHid.lastAnswerMs() == before && waited < 1000) {
      delay(5);
      waited += 5;
    }
    const keyboard::RepeatGuard g = keyboard::repeatGuard();
    Serial.printf("OK kb ask=%d answered=%d in=%u ms; guard asked=%u held_off=%u released=%u answers_current=%d\n", asked,
                  asked > 0 && BleHid.lastAnswerMs() != before ? 1 : 0, static_cast<unsigned>(g.answerMs),
                  static_cast<unsigned>(g.asked), static_cast<unsigned>(g.heldOff), static_cast<unsigned>(g.released),
                  g.answersCurrent ? 1 : 0);
    keyboard::dumpTrace();
  } else if (strcmp(cmd, "kbreconnect") == 0) {
    Serial.println(keyboard::reconnect() ? "OK reconnecting" : "ERR not connected");
  } else if (strcmp(cmd, "light") == 0) {
    Serial.printf("OK light present=%d warmth=%d\n", hw::hasFrontlight() ? 1 : 0,
                  hw::hasFrontlightWarmth() ? 1 : 0);
  } else if (strncmp(cmd, "light ", 6) == 0) {
    if (!hw::hasFrontlight()) {
      Serial.println("ERR no frontlight");
    } else {
      const char* arg = cmd + 6;
      int warm = 50;
      char first[16] = {};
      const int n = sscanf(arg, "%15s %d", first, &warm);
      if (n >= 1) {
        if (strcmp(first, "off") == 0) {
          hw::setFrontlight(false, 0, warm);
          Serial.println("OK light off");
        } else if (strcmp(first, "on") == 0) {
          hw::setFrontlight(true, 50, warm);
          Serial.printf("OK light on bri=50 warm=%d\n", warm);
        } else {
          int bri = atoi(first);
          if (bri < 0) bri = 0;
          if (bri > 100) bri = 100;
          if (warm < 0) warm = 0;
          if (warm > 100) warm = 100;
          hw::setFrontlight(bri > 0, bri, warm);
          Serial.printf("OK light on=%d bri=%d warm=%d\n", bri > 0 ? 1 : 0, bri, warm);
        }
      }
    }
  } else if (strcmp(cmd, "epd") == 0) {
    hw::printPanelRegisters();
  } else if (strcmp(cmd, "buttons") == 0) {
    hw::printButtons();
  } else if (strncmp(cmd, "btnlog ", 7) == 0) {
    const bool on = atoi(cmd + 7) != 0;
    hw::setButtonLog(on);
    Serial.printf("OK button logging %s (not saved)\n", on ? "on" : "off");
  } else if (strncmp(cmd, "vcom ", 5) == 0) {
    hw::setVcom(static_cast<int>(strtol(cmd + 5, nullptr, 0)));
    Serial.println("OK vcom set (not saved)");
  } else if (strncmp(cmd, "sdtest ", 7) == 0) {
    int cycles = atoi(cmd + 7);
    if (cycles < 1) cycles = 1;
    if (cycles > 500) cycles = 500;
    const storage::SelfTest r = storage::selfTest(cycles);
    Serial.printf("OK sdtest cycles=%d write_failures=%d dir_failures=%d ms=%u\n", r.cycles, r.writeFailures,
                  r.dirFailures, static_cast<unsigned>(r.elapsedMs));
  } else {
    Serial.println("ERR unknown command");
  }
}

}  // namespace

bool poll(KeyEvent& ev) {
  while (Serial.available() > 0) {
    const int c = Serial.read();
    if (c < 0) break;
    if (c == '\n' || c == '\r') {
      if (g_overlong) {
        Serial.println("ERR line too long");
      } else if (g_len > 0) {
        g_line[g_len] = '\0';
        Serial.setTxTimeoutMs(kReplyWaitMs);
        run(g_line);
        Serial.flush();
        Serial.setTxTimeoutMs(g_logWaitMs);
      }
      g_len = 0;
      g_overlong = false;
    } else if (g_len < kMaxLine) {
      g_line[g_len++] = static_cast<char>(c);
    } else {
      g_overlong = true;  // discard the whole line rather than run a truncated command
    }
  }
  if (g_tail == g_head) {
    if (g_replay.left <= 0) return false;
    const uint32_t now = millis();
    if (static_cast<int32_t>(now - g_replay.nextMs) < 0) return false;
    const uint32_t late = now - g_replay.nextMs;
    if (g_replay.left == g_replay.total) g_replay.startedMs = now;
    if (late > g_replay.maxLateMs) g_replay.maxLateMs = late;
    g_replay.sumLateMs += late;
    ev = KeyEvent{};
    if (g_replay.left % 2 == 0) {
      ev.key = Key::Char;
      ev.ch = 'x';
    } else {
      ev.key = Key::Backspace;
    }
    --g_replay.left;
    g_replay.finishedMs = now;
    g_replay.nextMs = now + g_replay.gapMs;  // from now, not from when it was due: lateness is not carried over
    return true;
  }
  ev = g_queue[g_tail];
  g_tail = (g_tail + 1) % kQueueLen;
  return true;
}

}  // namespace console
