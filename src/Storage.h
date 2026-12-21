// Notes on the SD card, app settings, and secrets.
//
//   /XType/notes/<name>.rtf  the notes (Rich Text)
//   /XType/settings.json     font size, orientation, last note and cursor
//   /XType/config.json       Google OAuth client id/secret, Nextcloud server/user/category,
//                            and which service Sync now uses (written by the user/page)
//   /XType/sync.json         Drive file ids and checksums of what was uploaded
//   /XType/nextcloud.json    Nextcloud note ids, etags and checksums of what was uploaded
//   /XType/index.json        per-note word counts and save/sync times, for the menus
//
// Wi-Fi passwords, the Google refresh token and the Nextcloud app password are
// kept in the chip's NVS instead, so they do not travel with the removable card.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "xcore/Canvas.h"
#include "xcore/TextBuffer.h"

namespace storage {

inline constexpr const char* kRootDir = "/XType";
inline constexpr const char* kNotesDir = "/XType/notes";
inline constexpr const char* kConfigPath = "/XType/config.json";
inline constexpr const char* kSyncPath = "/XType/sync.json";
inline constexpr const char* kNextcloudSyncPath = "/XType/nextcloud.json";

// Creates the folders if needed. False if the card cannot be written.
bool begin();

// Card self-test: `cycles` rounds of verified file writes and folder
// create/remove under /XType, the same operations saving a note uses.
struct SelfTest {
  int cycles = 0;
  int writeFailures = 0;
  int dirFailures = 0;
  uint32_t elapsedMs = 0;
};
SelfTest selfTest(int cycles);

// --- Notes -------------------------------------------------------------------
std::vector<std::string> listNotes();  // names without ".rtf"/".md", sorted
std::string notePath(const std::string& name);
bool noteExists(const std::string& name);
bool noteIsMarkdown(const std::string& name);

enum class LoadResult { Ok, NotFound, TooLarge, ReadError };
// Replaces the buffer's contents with the note, read from its Rich Text (.rtf)
// or Markdown (.md) file. For Markdown files, rawMarkdown=false imports
// formatting codes for rendered editing; rawMarkdown=true keeps raw Markdown
// text verbatim. On any failure the buffer is left empty.
LoadResult loadNote(const std::string& name, xcore::TextBuffer& buf, bool rawMarkdown = false);
// Writes the note as Rich Text (.rtf) or Markdown (.md) via a temporary file so
// a power cut cannot leave a half-written note in place of the previous version.
bool saveNote(const std::string& name, const xcore::TextBuffer& buf);
// Creates a new empty note explicitly in Markdown (.md) or Rich Text (.rtf),
// independent of the global default setting.
bool createNote(const std::string& name, bool asMarkdown);
// Words in a note file.
uint32_t countWordsInFile(const std::string& path);
// Notes of earlier versions were Markdown (.md) files. Converts each to Rich
// Text and removes the .md once the new file has been written and read back;
// one that cannot be converted is left as it is. `buf` is working space (a
// note's worth). Returns how many were converted.
bool hasMarkdownNotes();
int convertMarkdownNotes(xcore::TextBuffer& buf);

// --- Clock -------------------------------------------------------------------------
// The X4 has no battery-backed clock. The time is taken from the internet
// during a sync. From then on it is carried by the chip's low-power counter,
// which keeps running through sleep and restarts, and is lost only when the
// battery runs flat; the time is then unknown until the next sync. Between
// syncs it can drift by a few minutes a day.
bool clockValid();
uint32_t now();  // seconds since 1970, or 0 while the time is not known
// Call once the system time has just been set from the network.
void clockSynced();
// Call now and then (and before sleeping): notes how far the counter has run,
// which is how a later start tells that power was not lost in between.
void clockCheckpoint();
// Time zone as a POSIX TZ string, from "timezone" in config.json ("UTC0" if unset).
std::string timezone();
void applyTimezone();
bool setTimezone(const std::string& tz);
// "11/28/26 8:14 PM" (compact) or "Nov 28, 8:14 PM" (full). Empty for 0.
std::string formatWhen(uint32_t when, bool compact);
// "Dec 05, 2026" and "09:11 PM" in the configured time zone. Empty for 0.
std::string formatDate(uint32_t when);
std::string formatTime12(uint32_t when);

// --- Per-note facts for the menus ----------------------------------------------------
struct NoteInfo {
  uint32_t words = 0;
  uint32_t savedAt = 0;      // 0: not known (saved while the clock was not set)
  uint32_t syncedAt = 0;     // 0: never synced
  uint32_t syncedWords = 0;  // word count of the copy that was uploaded
};
// One entry per name, in order. A note with no recorded word count has its
// words counted from the file, and the result is remembered.
std::vector<NoteInfo> noteInfos(const std::vector<std::string>& names);
bool recordSaved(const std::string& name, uint32_t words, uint32_t when);
struct SyncRecord {
  std::string name;
  uint32_t words;
  uint32_t when;
};
bool recordSynced(const std::vector<SyncRecord>& records);
// Renames the note's file and its index entry. False if the file could not be renamed.
bool renameNote(const std::string& from, const std::string& to);
// Deletes the note's file and removes its index entry. False if deleting the file failed.
bool deleteNote(const std::string& name);

// --- config.json ---------------------------------------------------------------------
// Sets the Google client values, keeping any other keys in the file.
bool setGoogleClient(const std::string& id, const std::string& secret);

// Nextcloud Notes connection, apart from the app password: the server address,
// user name and category are in config.json; the app password is in NVS.
struct NextcloudConfig {
  std::string url;
  std::string user;
  std::string category;
};
NextcloudConfig nextcloudConfig();
bool saveNextcloudConfig(const std::string& url, const std::string& user, const std::string& category);
// Which sync provider "Sync now" uses: "google" (the default) or "nextcloud".
std::string syncService();
bool setSyncService(const std::string& service);

// --- Settings (SD card) --------------------------------------------------------
// Frames of the quick typing waveform (20 ms each at 50 Hz on X4).
inline constexpr int kTypingFramesX4 = 4;
// The X4 Pro's panel is run at four times its usual frame rate during quick
// updates, so these are 5 ms frames: 12 of them drive the ink for as long as 3
// ordinary ones did, in a little over half the total time.
inline constexpr int kTypingFramesPro = 12;
inline constexpr int kTypingFramesX3Uc8253 = 11;
inline constexpr int kTypingFramesX3Uc8279 = 12;

inline constexpr size_t kMaxRecent = 5;

struct Settings {
  int fontSize = 2;  // 0 = XS .. 5 = XXL
  int fontFamily = 0;  // index into xcore's font families (0 = serif)
  xcore::Orientation orientation = xcore::Orientation::Landscape;
  std::string lastNote;
  uint32_t cursor = 0;
  // Names of recently opened notes, most recent first (at most kMaxRecent).
  std::vector<std::string> recent;
  // Backlight (frontlight) state on hardware that supports it (X4 Pro).
  bool backlightOn = false;
  int backlightBrightness = 50;  // 0..100
  int backlightWarmth = 50;      // 0..100 (0 = cool, 100 = warm)
  // X4 Pro: how typing is put on the screen. 1 = in two steps (short scans: it
  // shows sooner, lighter, then darkens), 0 = in one step (a single refresh),
  // -1 = not chosen, the device's default (see hw::setScanMode).
  int typingRefresh = -1;
  // The layout of the Bluetooth keyboard: the id of an xcore::KeyLayout ("us",
  // "fr", "de", ...). An id this version does not know is read as "us".
  std::string keyboardLayout = "us";
  // Default format for new notes: false = Rich Text (.rtf), true = Markdown (.md).
  bool markdownFormat = false;
  // When editing a Markdown (.md) note: false = Rendered view, true = Plain text
  // view showing raw Markdown syntax.
  bool markdownRaw = false;
  // Auto deep-sleep after inactivity, in minutes (2, 5, 10, 15, or 0 = Never).
  int autoSleepMin = 5;
  // X4 Pro: turn off the frontlight after inactivity, in minutes (1, 2, 3, or 0 = Never).
  int backlightTimeoutMin = 2;
};
Settings loadSettings();
bool saveSettings(const Settings& s);

// --- Secrets (NVS) -------------------------------------------------------------
struct WifiCredential {
  std::string ssid;
  std::string password;
};
inline constexpr int kMaxWifiNetworks = 4;
std::vector<WifiCredential> loadWifi();
// Adds or updates a network and moves it to the front; the oldest is dropped
// when the list is full.
void rememberWifi(const WifiCredential& cred);
// Removes a saved network and its password.
void forgetWifi(const std::string& ssid);

std::string loadRefreshToken();
void saveRefreshToken(const std::string& token);  // "" erases it
std::string loadNextcloudPassword();
void saveNextcloudPassword(const std::string& password);  // "" erases it

// The device's own Wi-Fi network, for sharing files with a computer that joins
// it: a name that tells one device from another ("XType-3F2A"), and a password
// made up the first time it is asked for and kept from then on, so that a
// computer that has joined once joins again by itself.
struct Hotspot {
  std::string name;
  std::string password;
};
Hotspot hotspot();

}  // namespace storage
