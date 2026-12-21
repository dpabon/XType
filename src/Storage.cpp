#include "Storage.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <BoardConfig.h>
#include <Preferences.h>
#include <esp_random.h>
#if FREEINK_CAP_RTC
#include <Rtc.h>
#endif
#include <SDCardManager.h>

#include <esp_private/esp_clk.h>
#include <soc/rtc.h>
#include <sys/time.h>
#include <time.h>

#include <algorithm>
#include <functional>

#include "xcore/Font.h"
#include "xcore/FontData.h"
#include "xcore/KeyLayout.h"
#include "xcore/Nextcloud.h"
#include "xcore/RichText.h"
#include "xcore/Rtf.h"
#include "xcore/Util.h"

namespace storage {

namespace {

constexpr const char* kSettingsPath = "/XType/settings.json";
constexpr const char* kNvsNamespace = "xtype";
constexpr const char* kExt = ".rtf";
constexpr const char* kOldExt = ".md";  // notes of earlier versions, converted once (convertMarkdownNotes)
constexpr const char* kIndexPath = "/XType/index.json";
constexpr time_t kPlausibleEpoch = 1700000000;  // Nov 2023: any real clock is later
constexpr const char* kDefaultTz = "UTC0";

bool endsWith(const std::string& s, const char* suffix) {
  const size_t n = strlen(suffix);
  return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

// Writes `data` fully or reports failure.
bool writeAll(FsFile& f, const char* data, size_t len) { return len == 0 || f.write(data, len) == len; }

}  // namespace

namespace {

// Makes sure `path` is a directory. SdFat creates a directory as an empty file
// and then converts it, so an mkdir that fails halfway (a transient card error)
// leaves a zero-byte file with the folder's name; that leftover is removed and
// the mkdir retried. A non-empty file of that name is someone's data: left alone.
bool ensureDir(const char* path) {
  for (int attempt = 0; attempt < 2; ++attempt) {
    FsFile e = SdMan.open(path);
    if (e) {
      const bool isDir = e.isDirectory();
      const bool emptyFile = e.isFile() && e.fileSize() == 0;
      e.close();
      if (isDir) return true;
      if (!emptyFile) {
        Serial.printf("[sd] %s exists and is not a folder\n", path);
        return false;
      }
      Serial.printf("[sd] removing empty leftover file %s\n", path);
      if (!SdMan.remove(path)) return false;
    }
    if (SdMan.mkdir(path)) return true;
    Serial.printf("[sd] mkdir %s failed (attempt %d)\n", path, attempt + 1);
  }
  return false;
}

// CRC and length of a file on the card; false if it cannot be read in full.
bool fileCrc(const char* path, uint32_t& crc, size_t& size) {
  FsFile f = SdMan.open(path, O_RDONLY);
  if (!f) return false;
  char chunk[512];
  crc = 0;
  size = 0;
  for (;;) {
    const int n = f.read(chunk, sizeof(chunk));
    if (n < 0) {
      f.close();
      return false;
    }
    if (n == 0) break;
    crc = xcore::crc32Update(crc, chunk, static_cast<size_t>(n));
    size += static_cast<size_t>(n);
  }
  f.close();
  return true;
}

// Writes the buffer to `path` (replacing it) via a temporary file that is read
// back and compared before it takes the real file's place, so neither a power
// cut nor a bad write can leave damaged text where good text was.
bool writeVerified(const std::string& path, const xcore::TextBuffer& buf) {
  const std::string tmp = path + ".tmp";
  FsFile f = SdMan.open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  if (!f) return false;
  uint32_t want = 0;
  bool ok = true;
  for (size_t pos = 0; ok;) {
    const xcore::TextBuffer::Span s = buf.span(pos);
    if (s.len == 0) break;
    want = xcore::crc32Update(want, s.data, s.len);
    ok = writeAll(f, s.data, s.len);
    pos += s.len;
  }
  ok = ok && f.sync();
  ok = f.close() && ok;
  uint32_t got = 0;
  size_t size = 0;
  ok = ok && fileCrc(tmp.c_str(), got, size) && size == buf.size() && got == want;
  if (!ok) {
    SdMan.remove(tmp.c_str());
    return false;
  }
  return SdMan.replaceFile(tmp.c_str(), path.c_str());
}

}  // namespace

namespace {

// Replaces a small JSON file safely (temporary file, then swap).
bool writeJson(const char* path, JsonDocument& doc, bool pretty = false) {
  const std::string tmp = std::string(path) + ".tmp";
  FsFile f = SdMan.open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  if (!f) return false;
  bool ok = (pretty ? serializeJsonPretty(doc, f) : serializeJson(doc, f)) > 0;
  ok = ok && f.sync();
  ok = f.close() && ok;
  if (!ok) {
    SdMan.remove(tmp.c_str());
    return false;
  }
  return SdMan.replaceFile(tmp.c_str(), path);
}

// Reads a JSON file; the document is left empty if it is missing or damaged.
void readJson(const char* path, JsonDocument& doc) {
  SdMan.recoverWrittenFile(path);
  FsFile f = SdMan.open(path, O_RDONLY);
  if (!f) return;
  if (deserializeJson(doc, f)) doc.clear();
  f.close();
}

// Loads the index, applies `change` to its "notes" object, and writes it back
// if `change` returns true.
bool updateIndex(const std::function<bool(JsonObject)>& change) {
  JsonDocument doc;
  readJson(kIndexPath, doc);
  if (!doc["notes"].is<JsonObject>()) doc["notes"].to<JsonObject>();
  if (!change(doc["notes"].as<JsonObject>())) return true;
  return writeJson(kIndexPath, doc);
}

// Counts the words of a note's text as it comes out of the Rich Text reader.
struct WordCounter {
  uint32_t words = 0;
  bool inWord = false;
};

void countWords(WordCounter& w, const char* data, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    const char ch = data[i];
    if (xcore::rt::isCode(ch)) continue;  // formatting, not text
    const bool space = ch == ' ' || ch == '\n' || ch == '\t' || ch == '\r';
    if (!space && !w.inWord) ++w.words;
    w.inWord = !space;
  }
}

void countSink(void* ctx, const char* data, size_t len) { countWords(*static_cast<WordCounter*>(ctx), data, len); }

uint32_t wordsIn(const xcore::TextBuffer& buf) {
  WordCounter w;
  for (size_t pos = 0;;) {
    const xcore::TextBuffer::Span sp = buf.span(pos);
    if (sp.len == 0) break;
    countWords(w, sp.data, sp.len);
    pos += sp.len;
  }
  return w.words;
}

// Writes the note as Rich Text to a temporary file, reads it back to check it,
// and only then puts it in place of the previous version.
struct RtfFile {
  FsFile* f;
  uint32_t crc = 0;
  size_t size = 0;
  bool ok = true;
};

void rtfFileSink(void* ctx, const char* data, size_t len) {
  auto* w = static_cast<RtfFile*>(ctx);
  if (!w->ok) return;
  w->crc = xcore::crc32Update(w->crc, data, len);
  w->size += len;
  w->ok = writeAll(*w->f, data, len);
}

bool writeNoteVerified(const std::string& path, const xcore::TextBuffer& buf, bool asMarkdown) {
  const std::string tmp = path + ".tmp";
  FsFile f = SdMan.open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  if (!f) return false;
  RtfFile w{&f};
  if (asMarkdown) {
    xcore::writeMarkdown(buf, rtfFileSink, &w);
  } else {
    xcore::rtf::write(buf, rtfFileSink, &w);
  }
  bool ok = w.ok && f.sync();
  ok = f.close() && ok;
  uint32_t got = 0;
  size_t size = 0;
  ok = ok && fileCrc(tmp.c_str(), got, size) && size == w.size && got == w.crc;
  if (!ok) {
    SdMan.remove(tmp.c_str());
    return false;
  }
  return SdMan.replaceFile(tmp.c_str(), path.c_str());
}

bool g_defaultMarkdown = false;

struct LoadCtx {
  xcore::TextBuffer* buf;
  bool full = false;
};

void loadSink(void* ctx, const char* data, size_t len) {
  auto* l = static_cast<LoadCtx*>(ctx);
  if (!l->full && !l->buf->insert(l->buf->size(), data, len)) l->full = true;
}

// Gives files real modification dates on the card whenever the clock is known.
void fatTimestamp(uint16_t* date, uint16_t* time, uint8_t* ms10) {
  if (!clockValid()) return;  // keep SdFat's default date
  const time_t t = ::time(nullptr);
  struct tm tm;
  localtime_r(&t, &tm);
  *date = FS_DATE(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
  *time = FS_TIME(tm.tm_hour, tm.tm_min, tm.tm_sec);
  *ms10 = 0;
}

}  // namespace

namespace {
void clockRestore();  // defined with the rest of the clock code below
}

bool begin() {
  if (!(SdMan.ready() && ensureDir(kRootDir) && ensureDir(kNotesDir))) return false;
  applyTimezone();
  clockRestore();
  FsDateTime::setCallback(fatTimestamp);
  return true;
}

// --- Clock ---------------------------------------------------------------------

// The system clock itself cannot be trusted after a restart: its offset is kept
// where other firmware (Launcher, the USB flasher) can overwrite it, and it was
// seen holding a plausible but wrong date. So the time is anchored here instead:
// at each network sync the time and the reading of the chip's low-power tick
// counter are stored together, and at start-up the time is rebuilt from the
// counter. The counter only restarts when the chip loses power, which shows as
// a reading lower than the last one noted; the clock is then unknown.
namespace {
bool g_clockValid = false;
constexpr const char* kKeyClockEpoch = "ckE";
constexpr const char* kKeyClockTicks = "ckT";
constexpr const char* kKeyClockSeen = "ckS";

#if FREEINK_CAP_RTC
freeink::Rtc g_rtc;
bool g_rtcReady = false;

time_t dateTimeToEpochUtc(const freeink::Rtc::DateTime& dt) {
  int y = static_cast<int>(dt.year);
  const int m = static_cast<int>(dt.month);
  const int d = static_cast<int>(dt.day);
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const int yoe = y - era * 400;
  const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const int64_t days = static_cast<int64_t>(era) * 146097 + doe - 719468;
  return static_cast<time_t>(days * 86400LL + static_cast<int64_t>(dt.hour) * 3600LL +
                             static_cast<int64_t>(dt.minute) * 60LL + static_cast<int64_t>(dt.second));
}
#endif

// Counter ticks to microseconds, with this boot's calibration of the tick length.
uint64_t ticksToUs(uint64_t ticks) {
  // The calibration is microseconds per tick in fixed point; shifting in two
  // steps keeps a year's worth of ticks from overflowing 64 bits.
  return ((ticks >> 10) * esp_clk_slowclk_cal_get()) >> (RTC_CLK_CAL_FRACT - 10);
}

void clockRestore() {
#if FREEINK_CAP_RTC
  if (BoardConfig::hasRtc()) {
    g_rtcReady = g_rtc.begin();
    freeink::Rtc::DateTime dt;
    if (g_rtcReady && g_rtc.now(dt)) {
      const time_t epoch = dateTimeToEpochUtc(dt);
      if (epoch > kPlausibleEpoch) {
        struct timeval tv{epoch, 0};
        settimeofday(&tv, nullptr);
        g_clockValid = true;
        Serial.printf("[rtc] restored %04u-%02u-%02u %02u:%02u:%02u UTC\n", static_cast<unsigned>(dt.year),
                      static_cast<unsigned>(dt.month), static_cast<unsigned>(dt.day), static_cast<unsigned>(dt.hour),
                      static_cast<unsigned>(dt.minute), static_cast<unsigned>(dt.second));
        return;
      }
    }
  }
#endif
  Preferences prefs;
  if (!prefs.begin(kNvsNamespace, false)) return;
  const uint32_t epoch = prefs.getULong(kKeyClockEpoch, 0);
  const uint64_t ticksAtSync = prefs.getULong64(kKeyClockTicks, 0);
  const uint64_t seen = prefs.getULong64(kKeyClockSeen, 0);
  const uint64_t ticksNow = rtc_time_get();
  if (epoch > kPlausibleEpoch && ticksNow >= seen && seen >= ticksAtSync) {
    const uint64_t elapsedUs = ticksToUs(ticksNow - ticksAtSync);
    struct timeval tv;
    tv.tv_sec = static_cast<time_t>(epoch + elapsedUs / 1000000ULL);
    tv.tv_usec = static_cast<suseconds_t>(elapsedUs % 1000000ULL);
    settimeofday(&tv, nullptr);
    prefs.putULong64(kKeyClockSeen, ticksNow);
    g_clockValid = true;
  } else if (epoch != 0) {
    prefs.remove(kKeyClockEpoch);  // power was lost: forget the anchor
  }
  prefs.end();
}
}  // namespace

bool clockValid() { return g_clockValid; }

uint32_t now() { return g_clockValid ? static_cast<uint32_t>(::time(nullptr)) : 0; }

void clockSynced() {
  const time_t t = ::time(nullptr);
  if (t <= kPlausibleEpoch) return;
#if FREEINK_CAP_RTC
  if (BoardConfig::hasRtc() && (g_rtcReady || (g_rtcReady = g_rtc.begin()))) {
    struct tm tm {};
    gmtime_r(&t, &tm);
    freeink::Rtc::DateTime dt;
    dt.year = static_cast<uint16_t>(tm.tm_year + 1900);
    dt.month = static_cast<uint8_t>(tm.tm_mon + 1);
    dt.day = static_cast<uint8_t>(tm.tm_mday);
    dt.hour = static_cast<uint8_t>(tm.tm_hour);
    dt.minute = static_cast<uint8_t>(tm.tm_min);
    dt.second = static_cast<uint8_t>(tm.tm_sec);
    dt.weekday = static_cast<uint8_t>(tm.tm_wday);
    if (g_rtc.set(dt)) Serial.println("[rtc] synced hardware clock");
  }
#endif
  const uint64_t ticks = rtc_time_get();
  Preferences prefs;
  if (!prefs.begin(kNvsNamespace, false)) return;
  prefs.putULong(kKeyClockEpoch, static_cast<uint32_t>(t));
  prefs.putULong64(kKeyClockTicks, ticks);
  prefs.putULong64(kKeyClockSeen, ticks);
  prefs.end();
  g_clockValid = true;
}

void clockCheckpoint() {
  if (!g_clockValid) return;
  Preferences prefs;
  if (!prefs.begin(kNvsNamespace, false)) return;
  prefs.putULong64(kKeyClockSeen, rtc_time_get());
  prefs.end();
}

std::string timezone() {
  JsonDocument doc;
  readJson(kConfigPath, doc);
  const char* tz = doc["timezone"] | "";
  return *tz ? tz : kDefaultTz;
}

void applyTimezone() {
  setenv("TZ", timezone().c_str(), 1);
  tzset();
}

bool setTimezone(const std::string& tz) {
  JsonDocument doc;
  readJson(kConfigPath, doc);
  doc["timezone"] = tz;
  if (!writeJson(kConfigPath, doc, true)) return false;
  applyTimezone();
  return true;
}

std::string formatWhen(uint32_t when, bool compact) {
  if (when == 0) return {};
  const time_t t = static_cast<time_t>(when);
  struct tm tm;
  localtime_r(&t, &tm);
  char buf[40];
  const int hour12 = tm.tm_hour % 12 == 0 ? 12 : tm.tm_hour % 12;
  const char* ampm = tm.tm_hour < 12 ? "AM" : "PM";
  static const char* const kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  if (compact) {
    // "11/28/26 9:02 PM"
    snprintf(buf, sizeof(buf), "%02d/%02d/%02d %d:%02d %s", tm.tm_mon + 1, tm.tm_mday, tm.tm_year % 100, hour12,
             tm.tm_min, ampm);
  } else {
    // Without a configured time zone the time shown is UTC; say so.
    const char* tz = getenv("TZ");
    const bool utc = !tz || strcmp(tz, kDefaultTz) == 0;
    snprintf(buf, sizeof(buf), "%s %d, %d:%02d %s%s", kMonths[tm.tm_mon], tm.tm_mday, hour12, tm.tm_min, ampm,
             utc ? " UTC" : "");
  }
  return buf;
}

std::string formatDate(uint32_t when) {
  if (when == 0) return {};
  const time_t t = static_cast<time_t>(when);
  struct tm tm {};
  localtime_r(&t, &tm);
  static const char* const kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  char buf[32];
  snprintf(buf, sizeof(buf), "%s %02d, %04d", kMonths[tm.tm_mon], tm.tm_mday, tm.tm_year + 1900);
  return buf;
}

std::string formatTime12(uint32_t when) {
  if (when == 0) return {};
  const time_t t = static_cast<time_t>(when);
  struct tm tm {};
  localtime_r(&t, &tm);
  const int hour12 = tm.tm_hour % 12 == 0 ? 12 : tm.tm_hour % 12;
  const char* ampm = tm.tm_hour < 12 ? "AM" : "PM";
  char buf[16];
  snprintf(buf, sizeof(buf), "%02d:%02d %s", hour12, tm.tm_min, ampm);
  return buf;
}

// --- Per-note facts -----------------------------------------------------------------

std::vector<NoteInfo> noteInfos(const std::vector<std::string>& names) {
  std::vector<NoteInfo> out(names.size());
  updateIndex([&](JsonObject notes) {
    bool changed = false;
    for (size_t i = 0; i < names.size(); ++i) {
      JsonObject e = notes[names[i].c_str()].as<JsonObject>();
      if (e.isNull() || e["w"].isNull()) {
        // Not recorded yet (a note copied onto the card, or made by an older build).
        const uint32_t words = countWordsInFile(notePath(names[i]));
        if (e.isNull()) e = notes[names[i].c_str()].to<JsonObject>();
        e["w"] = words;
        changed = true;
      }
      out[i].words = e["w"] | 0u;
      out[i].savedAt = e["s"] | 0u;
      out[i].syncedAt = e["y"] | 0u;
      out[i].syncedWords = e["yw"] | 0u;
    }
    return changed;
  });
  return out;
}

bool recordSaved(const std::string& name, uint32_t words, uint32_t when) {
  return updateIndex([&](JsonObject notes) {
    JsonObject e = notes[name.c_str()].as<JsonObject>();
    if (e.isNull()) e = notes[name.c_str()].to<JsonObject>();
    e["w"] = words;
    if (when != 0 || e["s"].isNull()) e["s"] = when;
    return true;
  });
}

bool recordSynced(const std::vector<SyncRecord>& records) {
  if (records.empty()) return true;
  return updateIndex([&](JsonObject notes) {
    for (const SyncRecord& r : records) {
      JsonObject e = notes[r.name.c_str()].as<JsonObject>();
      if (e.isNull()) e = notes[r.name.c_str()].to<JsonObject>();
      if (e["w"].isNull()) e["w"] = r.words;
      if ((e["s"] | 0u) == 0u && r.when != 0u) e["s"] = r.when;
      e["y"] = r.when;
      e["yw"] = r.words;
    }
    return true;
  });
}

bool renameNote(const std::string& from, const std::string& to) {
  const char* ext = noteIsMarkdown(from) ? kOldExt : kExt;
  const std::string fromPath = std::string(kNotesDir) + "/" + from + ext;
  const std::string toPath = std::string(kNotesDir) + "/" + to + ext;
  if (!SdMan.rename(fromPath.c_str(), toPath.c_str())) return false;
  updateIndex([&](JsonObject notes) {
    JsonObject old = notes[from.c_str()].as<JsonObject>();
    if (old.isNull()) return false;
    notes[to.c_str()].set(old);
    notes.remove(from.c_str());
    return true;
  });
  return true;
}

bool deleteNote(const std::string& name) {
  const std::string path = notePath(name);
  if (SdMan.exists(path.c_str()) && !SdMan.remove(path.c_str())) return false;
  updateIndex([&](JsonObject notes) {
    if (notes[name.c_str()].isNull()) return false;
    notes.remove(name.c_str());
    return true;
  });
  return true;
}

bool setGoogleClient(const std::string& id, const std::string& secret) {
  JsonDocument doc;
  readJson(kConfigPath, doc);
  doc["google_client_id"] = id;
  doc["google_client_secret"] = secret;
  return writeJson(kConfigPath, doc, true);
}

NextcloudConfig nextcloudConfig() {
  NextcloudConfig cfg;
  JsonDocument doc;
  readJson(kConfigPath, doc);
  cfg.url = doc["nextcloud_url"] | "";
  cfg.user = doc["nextcloud_user"] | "";
  cfg.category = doc["nextcloud_category"] | xcore::nc::kDefaultCategory;
  return cfg;
}

bool saveNextcloudConfig(const std::string& url, const std::string& user, const std::string& category) {
  JsonDocument doc;
  readJson(kConfigPath, doc);
  doc["nextcloud_url"] = url;
  doc["nextcloud_user"] = user;
  doc["nextcloud_category"] = category;
  return writeJson(kConfigPath, doc, true);
}

std::string syncService() {
  JsonDocument doc;
  readJson(kConfigPath, doc);
  const char* service = doc["sync_service"] | "google";
  return std::string(service) == "nextcloud" ? "nextcloud" : "google";
}

bool setSyncService(const std::string& service) {
  JsonDocument doc;
  readJson(kConfigPath, doc);
  doc["sync_service"] = service == "nextcloud" ? "nextcloud" : "google";
  return writeJson(kConfigPath, doc, true);
}

SelfTest selfTest(int cycles) {
  SelfTest r;
  const std::string file = std::string(kRootDir) + "/.selftest";
  const std::string dir = std::string(kRootDir) + "/.SelfTest Dir";
  xcore::TextBuffer buf;
  if (!buf.allocate(3 * xcore::TextBuffer::kBlockSize)) return r;
  const uint32_t start = millis();
  uint32_t x = 0x9E3779B9u;
  for (int i = 0; i < cycles; ++i) {
    ++r.cycles;
    // Same path a note save takes, twice per cycle (create, then replace), with
    // contents and length that differ every time.
    for (int pass = 0; pass < 2; ++pass) {
      buf.clear();
      char chunk[256];
      const size_t want = 2000 + (x >> 8) % 9000;
      while (buf.size() < want) {
        for (char& c : chunk) {
          x = x * 1664525u + 1013904223u;
          c = static_cast<char>(x >> 24);
        }
        if (!buf.insert(buf.size() / 2, chunk, sizeof(chunk))) break;
      }
      if (!writeVerified(file, buf)) ++r.writeFailures;
    }
    if (!SdMan.mkdir(dir.c_str())) ++r.dirFailures;
    if (!SdMan.rmdir(dir.c_str())) ++r.dirFailures;
  }
  SdMan.remove(file.c_str());
  r.elapsedMs = millis() - start;
  return r;
}

uint32_t countWordsInFile(const std::string& path) {
  FsFile f = SdMan.open(path.c_str(), O_RDONLY);
  if (!f) return 0;
  WordCounter w;
  const bool isMd = endsWith(path, kOldExt);
  xcore::rtf::Reader reader(countSink, &w);
  char chunk[512];
  for (;;) {
    const int n = f.read(chunk, sizeof(chunk));
    if (n <= 0) break;
    if (isMd) {
      countWords(w, chunk, static_cast<size_t>(n));
    } else {
      reader.feed(chunk, static_cast<size_t>(n));
    }
  }
  if (!isMd) reader.finish();
  f.close();
  return w.words;
}

bool noteIsMarkdown(const std::string& name) {
  const std::string mdPath = std::string(kNotesDir) + "/" + name + kOldExt;
  const std::string rtfPath = std::string(kNotesDir) + "/" + name + kExt;
  const bool hasMd = SdMan.exists(mdPath.c_str());
  const bool hasRtf = SdMan.exists(rtfPath.c_str());
  if (hasMd && !hasRtf) return true;
  if (hasRtf && !hasMd) return false;
  return g_defaultMarkdown;
}

std::string notePath(const std::string& name) {
  return std::string(kNotesDir) + "/" + name + (noteIsMarkdown(name) ? kOldExt : kExt);
}

bool noteExists(const std::string& name) {
  const std::string rtfPath = std::string(kNotesDir) + "/" + name + kExt;
  const std::string mdPath = std::string(kNotesDir) + "/" + name + kOldExt;
  return SdMan.exists(rtfPath.c_str()) || SdMan.exists(mdPath.c_str());
}

std::vector<std::string> listNotes() {
  std::vector<std::string> names;
  FsFile dir = SdMan.open(kNotesDir);
  if (!dir || !dir.isDirectory()) return names;
  FsFile f;
  char name[160];
  while (f.openNext(&dir, O_RDONLY)) {
    const bool isDir = f.isDirectory();
    const size_t len = f.getName(name, sizeof(name));
    f.close();
    if (isDir || len == 0 || name[0] == '.') continue;
    std::string s(name);
    if (endsWith(s, kExt)) {
      s.resize(s.size() - strlen(kExt));
    } else if (endsWith(s, kOldExt)) {
      s.resize(s.size() - strlen(kOldExt));
    } else {
      continue;  // skips .tmp/.bak leftovers and other files
    }
    if (!s.empty()) names.push_back(std::move(s));
  }
  dir.close();
  std::sort(names.begin(), names.end(), xcore::nameLess);
  names.erase(std::unique(names.begin(), names.end()), names.end());
  return names;
}

LoadResult loadNote(const std::string& name, xcore::TextBuffer& buf, bool rawMarkdown) {
  buf.clear();
  const bool isMd = noteIsMarkdown(name);
  const std::string path = std::string(kNotesDir) + "/" + name + (isMd ? kOldExt : kExt);
  // Finish (or undo) a save that was interrupted by a power cut.
  SdMan.recoverWrittenFile(path.c_str());
  FsFile f = SdMan.open(path.c_str(), O_RDONLY);
  if (!f) return LoadResult::NotFound;
  char chunk[512];
  LoadResult result = LoadResult::Ok;
  if (isMd) {
    for (;;) {
      const int n = f.read(chunk, sizeof(chunk));
      if (n < 0) {
        result = LoadResult::ReadError;
        break;
      }
      if (n == 0) break;
      int kept = 0;
      for (int i = 0; i < n; ++i) {
        if (chunk[i] != '\r' && chunk[i] != '\0') chunk[kept++] = chunk[i];
      }
      if (kept > 0 && !buf.insert(buf.size(), chunk, static_cast<size_t>(kept))) {
        result = LoadResult::TooLarge;
        break;
      }
    }
    f.close();
    if (result == LoadResult::Ok && !rawMarkdown) xcore::importMarkdown(buf);
    if (result != LoadResult::Ok) buf.clear();
    return result;
  }
  LoadCtx ctx{&buf};
  xcore::rtf::Reader reader(loadSink, &ctx);
  for (;;) {
    const int n = f.read(chunk, sizeof(chunk));
    if (n < 0) {
      result = LoadResult::ReadError;
      break;
    }
    if (n == 0) break;
    reader.feed(chunk, static_cast<size_t>(n));
    if (ctx.full) break;
  }
  reader.finish();
  f.close();
  if (result == LoadResult::Ok && ctx.full) result = LoadResult::TooLarge;
  if (result == LoadResult::Ok && !reader.sawRtf()) result = LoadResult::ReadError;  // not a Rich Text file
  if (result != LoadResult::Ok) buf.clear();
  return result;
}

bool saveNote(const std::string& name, const xcore::TextBuffer& buf) {
  const bool isMd = noteIsMarkdown(name);
  const std::string path = std::string(kNotesDir) + "/" + name + (isMd ? kOldExt : kExt);
  // One immediate retry: card errors on this shared bus are usually transient.
  for (int attempt = 0; attempt < 2; ++attempt) {
    if (writeNoteVerified(path, buf, isMd)) return true;
    Serial.printf("[sd] saving %s failed (attempt %d)\n", path.c_str(), attempt + 1);
  }
  return false;
}

bool createNote(const std::string& name, bool asMarkdown) {
  const std::string path = std::string(kNotesDir) + "/" + name + (asMarkdown ? kOldExt : kExt);
  xcore::TextBuffer empty;
  if (!empty.allocate(16)) return false;
  for (int attempt = 0; attempt < 2; ++attempt) {
    if (writeNoteVerified(path, empty, asMarkdown)) return true;
    Serial.printf("[sd] creating %s failed (attempt %d)\n", path.c_str(), attempt + 1);
  }
  return false;
}

namespace {
std::vector<std::string> listMarkdownNotes() {
  std::vector<std::string> names;
  FsFile dir = SdMan.open(kNotesDir);
  if (!dir || !dir.isDirectory()) return names;
  FsFile f;
  char name[160];
  while (f.openNext(&dir, O_RDONLY)) {
    const bool isDir = f.isDirectory();
    const size_t len = f.getName(name, sizeof(name));
    f.close();
    if (isDir || len == 0 || name[0] == '.') continue;
    std::string s(name);
    if (!endsWith(s, kOldExt)) continue;
    s.resize(s.size() - strlen(kOldExt));
    if (!s.empty()) names.push_back(std::move(s));
  }
  dir.close();
  return names;
}
}  // namespace

bool hasMarkdownNotes() { return !listMarkdownNotes().empty(); }

int convertMarkdownNotes(xcore::TextBuffer& buf) {
  int converted = 0;
  for (const std::string& name : listMarkdownNotes()) {
    const std::string oldPath = std::string(kNotesDir) + "/" + name + kOldExt;
    const std::string newPath = notePath(name);
    if (SdMan.exists(newPath.c_str())) {
      Serial.printf("[notes] %s: a Rich Text note of that name exists; the .md is left alone\n", name.c_str());
      continue;
    }
    // The Markdown text, as earlier versions loaded it.
    buf.clear();
    FsFile f = SdMan.open(oldPath.c_str(), O_RDONLY);
    if (!f) continue;
    bool ok = true;
    char chunk[512];
    for (;;) {
      const int n = f.read(chunk, sizeof(chunk));
      if (n < 0) ok = false;
      if (n <= 0) break;
      int kept = 0;
      for (int i = 0; i < n; ++i) {
        if (chunk[i] != '\r' && chunk[i] != '\0') chunk[kept++] = chunk[i];
      }
      if (!buf.insert(buf.size(), chunk, static_cast<size_t>(kept))) {
        ok = false;
        break;
      }
    }
    f.close();
    if (!ok) {
      Serial.printf("[notes] %s: could not be read to convert; left as it is\n", name.c_str());
      continue;
    }
    xcore::importMarkdown(buf);
    const uint32_t words = wordsIn(buf);
    // The original goes only once the new file has been written and read back
    // with every word in it.
    if (!saveNote(name, buf) || loadNote(name, buf) != LoadResult::Ok || wordsIn(buf) != words) {
      SdMan.remove(newPath.c_str());
      Serial.printf("[notes] %s: conversion did not check out; the .md is kept\n", name.c_str());
      continue;
    }
    SdMan.remove(oldPath.c_str());
    ++converted;
    Serial.printf("[notes] %s: converted to Rich Text (%u words)\n", name.c_str(), static_cast<unsigned>(words));
  }
  buf.clear();
  return converted;
}

Settings loadSettings() {
  Settings s;
  SdMan.recoverWrittenFile(kSettingsPath);
  FsFile f = SdMan.open(kSettingsPath, O_RDONLY);
  if (!f) return s;
  JsonDocument doc;
  const DeserializationError err = deserializeJson(doc, f);
  f.close();
  if (err) return s;
  const int font = doc["fontSize"] | s.fontSize;
  if (font >= 0 && font < xcore::kNumBodySizes) s.fontSize = font;
  const int family = doc["fontFamily"] | 0;
  if (family >= 0 && family < xcore::fontFamilyCount()) s.fontFamily = family;
  const int orient = doc["orientation"] | static_cast<int>(s.orientation);
  if (orient >= 0 && orient < xcore::kOrientationCount) s.orientation = static_cast<xcore::Orientation>(orient);
  s.lastNote = doc["lastNote"] | "";
  s.cursor = doc["cursor"] | 0u;
  for (JsonVariantConst v : doc["recent"].as<JsonArrayConst>()) {
    const char* name = v | "";
    if (*name && s.recent.size() < kMaxRecent) s.recent.emplace_back(name);
  }
  // An older "quickFrames" key (a refresh-speed choice) may be present; it is ignored.
  s.backlightOn = doc["backlightOn"] | false;
  const int bri = doc["backlightBrightness"] | s.backlightBrightness;
  s.backlightBrightness = bri < 0 ? 0 : (bri > 100 ? 100 : bri);
  const int warm = doc["backlightWarmth"] | s.backlightWarmth;
  s.backlightWarmth = warm < 0 ? 0 : (warm > 100 ? 100 : warm);
  const int typing = doc["typingRefresh"] | -1;
  if (typing == 0 || typing == 1) s.typingRefresh = typing;
  const char* layout = doc["keyboardLayout"] | "us";
  s.keyboardLayout = xcore::keyLayoutIndex(layout) >= 0 ? layout : "us";
  s.markdownFormat = doc["markdownFormat"] | false;
  s.markdownRaw = doc["markdownRaw"] | false;
  const int autoSleep = doc["autoSleepMin"] | s.autoSleepMin;
  if (autoSleep == 0 || autoSleep == 2 || autoSleep == 5 || autoSleep == 10 || autoSleep == 15) {
    s.autoSleepMin = autoSleep;
  }
  const int blTimeout = doc["backlightTimeoutMin"] | s.backlightTimeoutMin;
  if (blTimeout == 0 || blTimeout == 1 || blTimeout == 2 || blTimeout == 3) {
    s.backlightTimeoutMin = blTimeout;
  }
  g_defaultMarkdown = s.markdownFormat;
  return s;
}

bool saveSettings(const Settings& s) {
  g_defaultMarkdown = s.markdownFormat;
  JsonDocument doc;
  doc["fontSize"] = s.fontSize;
  doc["orientation"] = static_cast<int>(s.orientation);
  doc["lastNote"] = s.lastNote;
  doc["cursor"] = s.cursor;
  JsonArray recent = doc["recent"].to<JsonArray>();
  for (const std::string& name : s.recent) recent.add(name);
  doc["fontFamily"] = s.fontFamily;
  doc["backlightOn"] = s.backlightOn;
  doc["backlightBrightness"] = s.backlightBrightness;
  doc["backlightWarmth"] = s.backlightWarmth;
  if (s.typingRefresh >= 0) doc["typingRefresh"] = s.typingRefresh;
  if (s.keyboardLayout != "us") doc["keyboardLayout"] = s.keyboardLayout;
  if (s.markdownFormat) doc["markdownFormat"] = true;
  if (s.markdownRaw) doc["markdownRaw"] = true;
  if (s.autoSleepMin != 5) doc["autoSleepMin"] = s.autoSleepMin;
  if (s.backlightTimeoutMin != 2) doc["backlightTimeoutMin"] = s.backlightTimeoutMin;
  const std::string tmp = std::string(kSettingsPath) + ".tmp";
  FsFile f = SdMan.open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  if (!f) return false;
  bool ok = serializeJson(doc, f) > 0;
  ok = ok && f.sync();
  ok = f.close() && ok;
  if (!ok) {
    SdMan.remove(tmp.c_str());
    return false;
  }
  return SdMan.replaceFile(tmp.c_str(), kSettingsPath);
}

std::vector<WifiCredential> loadWifi() {
  std::vector<WifiCredential> list;
  Preferences prefs;
  if (!prefs.begin(kNvsNamespace, true)) return list;
  for (int i = 0; i < kMaxWifiNetworks; ++i) {
    char key[8];
    snprintf(key, sizeof(key), "w%ds", i);
    const String ssid = prefs.getString(key, "");
    if (ssid.isEmpty()) continue;
    snprintf(key, sizeof(key), "w%dp", i);
    list.push_back({std::string(ssid.c_str()), std::string(prefs.getString(key, "").c_str())});
  }
  prefs.end();
  return list;
}

namespace {
void saveWifiList(const std::vector<WifiCredential>& list);
}

void rememberWifi(const WifiCredential& cred) {
  std::vector<WifiCredential> list = loadWifi();
  list.erase(std::remove_if(list.begin(), list.end(), [&](const WifiCredential& c) { return c.ssid == cred.ssid; }),
             list.end());
  list.insert(list.begin(), cred);
  if (list.size() > static_cast<size_t>(kMaxWifiNetworks)) list.resize(kMaxWifiNetworks);
  saveWifiList(list);
}

void forgetWifi(const std::string& ssid) {
  std::vector<WifiCredential> list = loadWifi();
  list.erase(std::remove_if(list.begin(), list.end(), [&](const WifiCredential& c) { return c.ssid == ssid; }),
             list.end());
  saveWifiList(list);
}

namespace {
void saveWifiList(const std::vector<WifiCredential>& list) {
  Preferences prefs;
  if (!prefs.begin(kNvsNamespace, false)) return;
  for (int i = 0; i < kMaxWifiNetworks; ++i) {
    char ks[8];
    char kp[8];
    snprintf(ks, sizeof(ks), "w%ds", i);
    snprintf(kp, sizeof(kp), "w%dp", i);
    if (static_cast<size_t>(i) < list.size()) {
      prefs.putString(ks, list[static_cast<size_t>(i)].ssid.c_str());
      prefs.putString(kp, list[static_cast<size_t>(i)].password.c_str());
    } else {
      prefs.remove(ks);
      prefs.remove(kp);
    }
  }
  prefs.end();
}
}  // namespace

Hotspot hotspot() {
  Hotspot hs;
  const uint64_t mac = ESP.getEfuseMac();  // the address's last two bytes are its top two
  char name[16];
  snprintf(name, sizeof(name), "XType-%02X%02X", static_cast<unsigned>((mac >> 32) & 0xFF),
           static_cast<unsigned>((mac >> 40) & 0xFF));
  hs.name = name;
  Preferences prefs;
  if (prefs.begin(kNvsNamespace, false)) {
    hs.password = prefs.getString("appw", "").c_str();
    if (hs.password.size() != 8) {
      // Letters and digits that are not mistaken for one another, from the
      // chip's random number generator: about 39 bits.
      static const char kAlphabet[] = "abcdefghjkmnpqrstuvwxyz23456789";
      hs.password.clear();
      for (int i = 0; i < 8; ++i) hs.password += kAlphabet[esp_random() % (sizeof(kAlphabet) - 1)];
      prefs.putString("appw", hs.password.c_str());
    }
    prefs.end();
  }
  if (hs.password.size() != 8) hs.password = "xtype" + hs.name.substr(6, 4);  // no store to keep one in
  return hs;
}

std::string loadRefreshToken() {
  Preferences prefs;
  if (!prefs.begin(kNvsNamespace, true)) return {};
  const String t = prefs.getString("gtok", "");
  prefs.end();
  return std::string(t.c_str());
}

void saveRefreshToken(const std::string& token) {
  Preferences prefs;
  if (!prefs.begin(kNvsNamespace, false)) return;
  if (token.empty()) {
    prefs.remove("gtok");
  } else {
    prefs.putString("gtok", token.c_str());
  }
  prefs.end();
}

std::string loadNextcloudPassword() {
  Preferences prefs;
  if (!prefs.begin(kNvsNamespace, true)) return {};
  const String p = prefs.getString("ncpw", "");
  prefs.end();
  return std::string(p.c_str());
}

void saveNextcloudPassword(const std::string& password) {
  Preferences prefs;
  if (!prefs.begin(kNvsNamespace, false)) return;
  if (password.empty()) {
    prefs.remove("ncpw");
  } else {
    prefs.putString("ncpw", password.c_str());
  }
  prefs.end();
}

}  // namespace storage
