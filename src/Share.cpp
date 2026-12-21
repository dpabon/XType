#include "Share.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <SDCardManager.h>
// SdFat and the core's FS.h each define these two; neither meaning is used here.
#undef FILE_READ
#undef FILE_WRITE
#include <WebServer.h>
#include <WiFi.h>

#include "Drive.h"
#include "Net.h"
#include "Nextcloud.h"
#include "Storage.h"
#include "xcore/FileShare.h"
#include "xcore/Nextcloud.h"
#include "xcore/Rtf.h"
#include "xcore/TextBuffer.h"

namespace share {

namespace {

namespace xs = xcore::share;

constexpr const char* kHostName = "xtype";  // http://xtype.local
constexpr uint8_t kHotspotChannel = 6;
constexpr int kHotspotClients = 2;
constexpr const char* kPlain = "text/plain; charset=utf-8";

WebServer* g_server = nullptr;
DNSServer* g_dns = nullptr;
bool g_mdns = false;
bool g_hotspot = false;
IPAddress g_ip;
Activity g_act;
// Working space, held only while sharing: a block of a file on its way out,
// and a name from the card.
constexpr size_t kBlock = 4096;
constexpr size_t kNameLen = 256;
uint8_t* g_block = nullptr;
char* g_name = nullptr;

// The upload being received (one at a time: the server handles one request at
// a time).
struct Upload {
  FsFile file;
  std::string tmp;      // where it is written
  std::string dest;     // where it goes once complete
  std::string noteBase; // the note's name, for a .rtf sent to the notes
  bool markdown = false;
  int status = 0;       // 0 while all is well, else the HTTP status to answer with
  const char* error = "";
} g_up;

// A note being saved from the page's editor: its text as it arrives.
struct NoteSave {
  xcore::TextBuffer* buf = nullptr;
  xs::NoteTextFilter filter;
  std::string name;  // the note's name
  std::string path;
  int status = 0;
  const char* error = "";
} g_save;
size_t g_noteCap = 48 * 1024;
bool (*g_noteGuard)() = nullptr;

void resetNoteSave() {
  delete g_save.buf;
  g_save.buf = nullptr;
  g_save.filter = xs::NoteTextFilter{};
  g_save.name.clear();
  g_save.path.clear();
  g_save.status = 0;
  g_save.error = "";
}

void resetUpload() {
  if (g_up.file) g_up.file.close();
  g_up.tmp.clear();
  g_up.dest.clear();
  g_up.noteBase.clear();
  g_up.markdown = false;
  g_up.status = 0;
  g_up.error = "";
}

void touch() {
  ++g_act.requests;
  g_act.lastMs = millis();
}

void reply(int code, const char* text) {
  g_server->sendHeader("Cache-Control", "no-store");
  g_server->send(code, kPlain, text);
}

void replyJson(int code, const String& json) {
  g_server->sendHeader("Cache-Control", "no-store");
  g_server->send(code, "application/json", json);
}

// The path a request names, if it is one the browser may use.
bool pathArg(const char* arg, std::string* path, xs::Area* area) {
  if (!g_server->hasArg(arg)) return false;
  std::string clean;
  if (!xs::cleanPath(g_server->arg(arg).c_str(), &clean)) return false;
  const xs::Area a = xs::areaOf(clean);
  if (a == xs::Area::Denied) return false;
  *path = clean;
  *area = a;
  return true;
}

bool equalsNoCase(const std::string& a, const char* b) { return strcasecmp(a.c_str(), b) == 0; }

bool endsWithNoCase(const std::string& s, const char* suffix) {
  const size_t n = strlen(suffix);
  return s.size() >= n && strcasecmp(s.c_str() + s.size() - n, suffix) == 0;
}

void handlePage() {
  touch();
  g_server->sendHeader("Cache-Control", "no-store");
  g_server->send_P(200, "text/html; charset=utf-8", xs::kPage);
}

void handleList() {
  touch();
  std::string dir;
  xs::Area area;
  if (!pathArg("dir", &dir, &area)) return reply(400, "That folder cannot be opened from here.");
  FsFile d = SdMan.open(dir.c_str());
  if (!d || !d.isDirectory()) {
    if (d) d.close();
    return reply(404, "There is no such folder on the card.");
  }
  g_server->sendHeader("Cache-Control", "no-store");
  g_server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  g_server->send(200, "application/json", "");
  std::string chunk = "{\"dir\":" + xs::jsonString(dir) + ",\"entries\":[";
  bool first = true;
  FsFile f;
  char* name = g_name;
  while (f.openNext(&d, O_RDONLY)) {
    const bool isDir = f.isDirectory();
    const uint64_t size = isDir ? 0 : f.fileSize();
    const size_t len = f.getName(name, kNameLen);
    f.close();
    if (len == 0) continue;
    // Only what a later request for it would be allowed: nothing hidden, no
    // name that could not be asked for again, no folders among the notes.
    std::string child;
    if (!xs::cleanPath(xs::join(dir, name), &child) || xs::areaOf(child) == xs::Area::Denied) continue;
    if (area == xs::Area::Notes && isDir) continue;
    if (!first) chunk += ',';
    first = false;
    chunk += xs::jsonEntry(name, isDir, size);
    if (chunk.size() >= 1024) {
      g_server->sendContent(chunk.c_str(), chunk.size());
      chunk.clear();
    }
  }
  d.close();
  chunk += "]}";
  g_server->sendContent(chunk.c_str(), chunk.size());
  g_server->sendContent("");
}

void handleGet() {
  touch();
  std::string path;
  xs::Area area;
  if (!pathArg("path", &path, &area)) return reply(400, "That file cannot be opened from here.");
  FsFile f = SdMan.open(path.c_str(), O_RDONLY);
  if (!f || f.isDirectory()) {
    if (f) f.close();
    return reply(404, "There is no such file on the card.");
  }
  const std::string name = xs::nameOf(path);
  const uint64_t size = f.fileSize();
  g_server->sendHeader("Cache-Control", "no-store");
  g_server->sendHeader("Content-Disposition", xs::contentDisposition(name).c_str());
  g_server->setContentLength(static_cast<size_t>(size));
  g_server->send(200, xs::contentType(name), "");
  auto& client = g_server->client();
  uint64_t left = size;
  while (left > 0) {
    const int n = f.read(g_block, left < kBlock ? static_cast<size_t>(left) : kBlock);
    if (n <= 0) break;
    if (client.write(g_block, static_cast<size_t>(n)) != static_cast<size_t>(n)) break;
    left -= static_cast<uint64_t>(n);
  }
  f.close();
  if (left == 0) ++g_act.sent;
  g_act.lastMs = millis();
}

void handleDelete() {
  touch();
  std::string path;
  xs::Area area;
  if (!pathArg("path", &path, &area) || path == "/" || equalsNoCase(path, xs::kNotesDir)) {
    return reply(400, "That cannot be deleted from here.");
  }
  FsFile f = SdMan.open(path.c_str(), O_RDONLY);
  if (!f) return reply(404, "It is no longer on the card.");
  const bool isDir = f.isDirectory();
  f.close();
  bool ok = false;
  if (isDir) {
    if (area != xs::Area::Card) return reply(400, "That cannot be deleted from here.");
    ok = SdMan.rmdir(path.c_str());
    if (!ok) return reply(409, "The folder is not empty. Delete what is in it first.");
  } else if (area == xs::Area::Notes && (endsWithNoCase(path, ".rtf") || endsWithNoCase(path, ".md"))) {
    // Through the notes' own bookkeeping, as deleting it on the device does:
    // the menus forget it, and so do the sync records.
    const std::string note = xs::noteBaseName(xs::nameOf(path));
    ok = storage::deleteNote(note);
    if (ok) {
      drive::noteDeleted(note);
      nextcloud::noteDeleted(note);
    }
  } else {
    ok = SdMan.remove(path.c_str());
  }
  if (!ok) return reply(500, "The card could not be written.");
  ++g_act.removed;
  reply(200, "ok");
}

// Gives a file or folder a new path. A name that differs only in its capitals
// is, to the card, the name it already has, and is refused as taken: that goes
// by way of a third name (one the listing never shows).
bool renameOnCard(const std::string& from, const std::string& to, bool capitalsOnly) {
  if (!capitalsOnly) return SdMan.rename(from.c_str(), to.c_str());
  const std::string between = to + xs::kPartExt;
  if (SdMan.exists(between.c_str()) || !SdMan.rename(from.c_str(), between.c_str())) return false;
  if (SdMan.rename(between.c_str(), to.c_str())) return true;
  SdMan.rename(between.c_str(), from.c_str());
  return false;
}

// Renames a file or folder, or moves it to another folder: both are a new path
// for it. Notes can only be renamed, and stay notes.
void handleMove() {
  touch();
  std::string from;
  std::string to;
  xs::Area fromArea;
  xs::Area toArea;
  if (!pathArg("from", &from, &fromArea) || !pathArg("to", &to, &toArea) || fromArea != toArea || from == "/" ||
      to == "/" || equalsNoCase(from, xs::kNotesDir) || equalsNoCase(to, xs::kNotesDir)) {
    return reply(400, "That cannot be moved or renamed from here.");
  }
  FsFile f = SdMan.open(from.c_str(), O_RDONLY);
  if (!f) return reply(404, "It is no longer on the card.");
  const bool isDir = f.isDirectory();
  f.close();
  if (fromArea == xs::Area::Notes) {
    if (isDir) return reply(400, "That cannot be moved or renamed from here.");
    const std::string oldName = xs::nameOf(from);
    const std::string newName = xs::noteRenameName(oldName, xs::nameOf(to));
    if (newName.empty()) return reply(400, "A note's name is plain letters, digits and spaces.");
    if (newName == oldName) return reply(200, "ok");
    const std::string dest = xs::join(storage::kNotesDir, newName);
    if (SdMan.exists(dest.c_str()) && strcasecmp(newName.c_str(), oldName.c_str()) != 0) {
      return reply(409, "There is already a note of that name.");
    }
    const bool capitals = strcasecmp(newName.c_str(), oldName.c_str()) == 0;
    bool ok = false;
    if (endsWithNoCase(oldName, ".rtf") || endsWithNoCase(oldName, ".md")) {
      // As renaming it on the device does: the menus and the sync records follow.
      const std::string was = xs::noteBaseName(oldName);
      const std::string now = xs::noteBaseName(newName);
      if (capitals) {
        // The card takes the two for one name, so by way of a third.
        const std::string between = now + " (renaming)";
        ok = !storage::noteExists(between) && storage::renameNote(was, between);
        if (ok && !storage::renameNote(between, now)) {
          storage::renameNote(between, was);
          ok = false;
        }
      } else {
        ok = storage::renameNote(was, now);
      }
      if (ok) {
        drive::noteRenamed(was, now);
        nextcloud::noteRenamed(was, now);
      }
    } else {
      ok = renameOnCard(from, dest, capitals);
    }
    if (!ok) return reply(500, "The card refused the new name.");
    ++g_act.moved;
    return reply(200, "ok");
  }
  // The same name in other capitals is a rename like any other, though the card
  // sees the two as one name.
  const bool capitalsOnly = strcasecmp(from.c_str(), to.c_str()) == 0;
  if (from == to) return reply(200, "ok");
  if (isDir && !capitalsOnly && xs::isOrUnder(to, from)) return reply(400, "A folder cannot be moved into itself.");
  if (!capitalsOnly && SdMan.exists(to.c_str())) return reply(409, "Something of that name is already there.");
  const std::string parent = xs::parentOf(to);
  FsFile d = SdMan.open(parent.c_str());
  const bool parentOk = d && d.isDirectory();
  if (d) d.close();
  if (!parentOk) return reply(404, "That folder is no longer on the card.");
  if (!renameOnCard(from, to, capitalsOnly)) return reply(500, "The card could not be written.");
  ++g_act.moved;
  reply(200, "ok");
}

void handleMkdir() {
  touch();
  std::string path;
  xs::Area area;
  if (!pathArg("path", &path, &area) || area != xs::Area::Card || path == "/") {
    return reply(400, "A folder cannot be made there, or not with that name.");
  }
  if (SdMan.exists(path.c_str())) return reply(409, "Something of that name is already there.");
  if (!SdMan.mkdir(path.c_str(), true)) return reply(500, "The card could not be written.");
  reply(200, "ok");
}

void failUpload(int status, const char* error) {
  if (g_up.status != 0) return;
  g_up.status = status;
  g_up.error = error;
  if (g_up.file) g_up.file.close();
  if (!g_up.tmp.empty()) SdMan.remove(g_up.tmp.c_str());
}

void beginUpload(const String& sentName) {
  resetUpload();
  std::string dir;
  xs::Area area;
  if (!pathArg("dir", &dir, &area)) return failUpload(400, "Files cannot be put there.");
  std::string name = xs::uploadName(sentName.c_str());
  if (name.empty()) return failUpload(400, "The card cannot hold a file of that name.");
  if (area == xs::Area::Notes) {
    if (!equalsNoCase(dir, xs::kNotesDir)) return failUpload(400, "Files cannot be put there.");
    dir = storage::kNotesDir;
    name = xs::noteUploadName(name);
    if (name.empty()) return failUpload(400, "Notes are .rtf, .md or .txt files, with a name in plain letters.");
    const std::string base = xs::noteBaseName(name);
    g_up.noteBase = base;
  }
  FsFile d = SdMan.open(dir.c_str());
  const bool dirOk = d && d.isDirectory();
  if (d) d.close();
  if (!dirOk) return failUpload(404, "That folder is no longer on the card.");
  g_up.dest = xs::join(dir, name);
  std::string check;
  if (!xs::cleanPath(g_up.dest, &check) || xs::areaOf(check) != area) {
    return failUpload(400, "The card cannot hold a file of that name.");
  }
  FsFile existing = SdMan.open(g_up.dest.c_str(), O_RDONLY);
  if (existing) {
    const bool isDir = existing.isDirectory();
    existing.close();
    if (isDir) return failUpload(409, "There is a folder of that name.");
  }
  g_up.tmp = g_up.dest + xs::kPartExt;
  SdMan.remove(g_up.tmp.c_str());
  g_up.file = SdMan.open(g_up.tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  if (!g_up.file) {
    g_up.tmp.clear();
    failUpload(500, "The card could not be written.");
  }
}

void finishUpload() {
  if (g_up.status != 0) return;
  const bool synced = g_up.file.sync();
  const bool closed = g_up.file.close();
  if (!synced || !closed) return failUpload(500, "The card is full or could not be written.");
  // The complete file takes the name only now, so a broken transfer never
  // leaves half a book (or half a note in place of a whole one).
  if (!SdMan.replaceFile(g_up.tmp.c_str(), g_up.dest.c_str())) {
    return failUpload(500, "The card could not be written.");
  }
  g_up.tmp.clear();
  if (!g_up.noteBase.empty()) {
    storage::recordSaved(g_up.noteBase, storage::countWordsInFile(g_up.dest), storage::now());
  }
  if (g_up.markdown) g_act.markdownAdded = true;
  ++g_act.received;
}

// Called by the server as the body of an upload arrives, a piece at a time.
void handleUploadData() {
  HTTPUpload& up = g_server->upload();
  g_act.lastMs = millis();
  switch (up.status) {
    case UPLOAD_FILE_START:
      beginUpload(up.filename);
      break;
    case UPLOAD_FILE_WRITE:
      if (g_up.status == 0 && g_up.file.write(up.buf, up.currentSize) != up.currentSize) {
        failUpload(507, "The card is full or could not be written.");
      }
      break;
    case UPLOAD_FILE_END:
      finishUpload();
      break;
    case UPLOAD_FILE_ABORTED:
      failUpload(400, "The upload was interrupted.");
      break;
  }
}

// --- A note's text, for the editor in the page ---------------------------------
//
// The browser is given the note as the device holds it in memory (text with
// the formatting codes of RichText.h) and sends it back the same way: the
// device reads and writes the Rich Text file itself, both ways, with the code
// that does so for a note opened on it.

// The path of a note's file named by a request, if it is one.
bool notePathArg(std::string* path, std::string* name) {
  xs::Area area;
  if (!pathArg("path", path, &area) || area != xs::Area::Notes ||
      !(endsWithNoCase(*path, ".rtf") || endsWithNoCase(*path, ".md"))) {
    return false;
  }
  if (equalsNoCase(xs::parentOf(*path), xs::kNotesDir) == false) return false;
  *name = xs::noteBaseName(xs::nameOf(*path));
  return !name->empty();
}

struct NoteOut {
  bool started = false;
  size_t len = 0;
};

void noteFlush(NoteOut& o) {
  if (!o.started) {
    g_server->sendHeader("Cache-Control", "no-store");
    g_server->setContentLength(CONTENT_LENGTH_UNKNOWN);
    g_server->send(200, kPlain, "");
    o.started = true;
  }
  if (o.len > 0) g_server->sendContent(reinterpret_cast<const char*>(g_block), o.len);
  o.len = 0;
}

void noteSink(void* ctx, const char* data, size_t len) {
  NoteOut& o = *static_cast<NoteOut*>(ctx);
  while (len > 0) {
    const size_t n = len < kBlock - o.len ? len : kBlock - o.len;
    memcpy(g_block + o.len, data, n);
    o.len += n;
    data += n;
    len -= n;
    if (o.len == kBlock) noteFlush(o);
  }
}

void handleNoteGet() {
  touch();
  std::string path;
  std::string name;
  if (!notePathArg(&path, &name)) return reply(400, "That is not a note.");
  SdMan.recoverWrittenFile(path.c_str());  // finish (or undo) a save a power cut interrupted
  FsFile f = SdMan.open(path.c_str(), O_RDONLY);
  if (!f || f.isDirectory()) {
    if (f) f.close();
    return reply(404, "That note is no longer on the card.");
  }
  NoteOut o;
  if (endsWithNoCase(path, ".md")) {
    f.close();
    xcore::TextBuffer tmp;
    if (!tmp.allocate(96 * 1024) || storage::loadNote(name, tmp, false) != storage::LoadResult::Ok) {
      return reply(500, "Could not read note.");
    }
    for (size_t pos = 0;;) {
      const xcore::TextBuffer::Span sp = tmp.span(pos);
      if (sp.len == 0) break;
      noteSink(&o, sp.data, sp.len);
      pos += sp.len;
    }
    noteFlush(o);
    g_server->sendContent("");
    ++g_act.sent;
    return;
  }
  xcore::rtf::Reader reader(noteSink, &o);
  char chunk[512];
  bool first = true;
  for (;;) {
    const int n = f.read(chunk, sizeof(chunk));
    if (n <= 0) break;
    reader.feed(chunk, static_cast<size_t>(n));
    if (first && !reader.sawRtf() && !o.started) {
      f.close();
      return reply(415, "That file is not a Rich Text note.");
    }
    first = false;
  }
  f.close();
  reader.finish();
  noteFlush(o);
  g_server->sendContent("");
  ++g_act.sent;
}

void failNoteSave(int status, const char* error) {
  if (g_save.status != 0) return;
  g_save.status = status;
  g_save.error = error;
  delete g_save.buf;
  g_save.buf = nullptr;
}

// The text of a note, sent by the page's editor as an upload, a piece at a time.
void handleNoteSaveData() {
  HTTPUpload& up = g_server->upload();
  g_act.lastMs = millis();
  switch (up.status) {
    case UPLOAD_FILE_START: {
      resetNoteSave();
      if (!notePathArg(&g_save.path, &g_save.name)) return failNoteSave(400, "That is not a note.");
      // A note that is there: the editor opens one before it saves one.
      if (!storage::noteExists(g_save.name)) return failNoteSave(404, "That note is no longer on the card.");
      g_save.buf = new xcore::TextBuffer();
      g_save.buf->allocate(g_noteCap);
      g_save.buf->setGrowGuard(g_noteGuard);
      break;
    }
    case UPLOAD_FILE_WRITE: {
      if (g_save.status != 0 || !g_save.buf) break;
      char* data = reinterpret_cast<char*>(up.buf);
      const size_t kept = g_save.filter.feed(data, up.currentSize, data);
      if (!g_save.buf->insert(g_save.buf->size(), data, kept)) {
        failNoteSave(413, "The note is longer than this device can hold. Make it shorter, or split it in two.");
      }
      break;
    }
    case UPLOAD_FILE_END:
      break;
    case UPLOAD_FILE_ABORTED:
      failNoteSave(400, "The save was interrupted.");
      break;
  }
}

// Called once the whole of a note's text has arrived: written to the card as
// the device writes any note (a temporary file, read back, then swapped in).
void handleNoteSaveDone() {
  touch();
  if (g_save.status == 0 && !g_save.buf) failNoteSave(400, "No text arrived.");
  if (g_save.status != 0) {
    const int status = g_save.status;
    const char* error = g_save.error;
    resetNoteSave();
    return reply(status, error);
  }
  const bool ok = storage::saveNote(g_save.name, *g_save.buf);
  const std::string name = g_save.name;
  resetNoteSave();
  if (!ok) return reply(500, "The card could not be written. The note on the device is as it was.");
  storage::recordSaved(name, storage::countWordsInFile(storage::notePath(name)), storage::now());
  ++g_act.received;
  reply(200, "ok");
}

// The page says someone is at work in it, so sharing is not taken for idle.
void handlePing() {
  touch();
  g_server->send(204, kPlain, "");
}

// The Nextcloud connection details for the Share page. The app password is
// never sent back to the browser; `hasPassword` only says one is stored.
String nextcloudStatus() {
  const storage::NextcloudConfig cfg = storage::nextcloudConfig();
  JsonDocument doc;
  doc["url"] = cfg.url;
  doc["user"] = cfg.user;
  doc["category"] = cfg.category;
  doc["hasPassword"] = !storage::loadNextcloudPassword().empty();
  doc["connected"] = nextcloud::configured();
  doc["lastSync"] = nextcloud::lastSyncedAt();
  String out;
  serializeJson(doc, out);
  return out;
}

void handleNextcloudGet() {
  touch();
  replyJson(200, nextcloudStatus());
}

// Saves the form. This only writes the card/NVS: it does not contact
// Nextcloud or upload anything. A sync starts only from the device's Sync now
// or a note's Save / Sync.
void handleNextcloudSave() {
  touch();
  if (!g_server->hasArg("plain")) return reply(400, "No details arrived.");
  JsonDocument doc;
  if (deserializeJson(doc, g_server->arg("plain"))) return reply(400, "The details could not be read.");
  std::string url;
  std::string user;
  std::string category;
  std::string password;
  if (!xcore::nc::normalizeServer(doc["url"] | "", &url)) {
    return reply(400, "Enter the full server address starting with https:// (for example https://cloud.example.com).");
  }
  if (!xcore::nc::cleanUser(doc["user"] | "", &user)) {
    return reply(400, "Enter your Nextcloud user name. It cannot be empty or contain a colon.");
  }
  if (!xcore::nc::cleanCategory(doc["category"] | "", &category)) {
    return reply(400, "The category must be one folder name without a slash, at most 64 characters.");
  }
  const std::string given = doc["password"] | "";
  if (!given.empty()) {
    if (!xcore::nc::cleanPassword(given, &password)) {
      return reply(400, "That app password is not valid. Paste it again from Nextcloud.");
    }
  } else {
    password = storage::loadNextcloudPassword();
    if (!xcore::nc::cleanPassword(password, &password)) return reply(400, "Enter the Nextcloud app password.");
  }
  // A different server, user or category means the recorded Nextcloud note
  // ids belong somewhere else. A new password for the same account keeps them.
  const storage::NextcloudConfig before = storage::nextcloudConfig();
  std::string beforeUrl;
  std::string beforeUser;
  std::string beforeCategory;
  const bool sameAccount = xcore::nc::normalizeServer(before.url, &beforeUrl) &&
                           xcore::nc::cleanUser(before.user, &beforeUser) &&
                           xcore::nc::cleanCategory(before.category, &beforeCategory) && beforeUrl == url &&
                           beforeUser == user && beforeCategory == category;
  if (!storage::saveNextcloudConfig(url, user, category)) {
    return reply(500, "Could not write /XType/config.json on the SD card.");
  }
  storage::saveNextcloudPassword(password);
  if (!sameAccount) nextcloud::signOut();
  if (!storage::setSyncService("nextcloud")) return reply(500, "Could not save the selected sync service on the SD card.");
  replyJson(200, nextcloudStatus());
}

void handleNextcloudForget() {
  touch();
  storage::saveNextcloudPassword("");
  nextcloud::signOut();
  replyJson(200, nextcloudStatus());
}

// Called once the whole upload request has been read.
void handleUploadDone() {
  touch();
  if (g_up.dest.empty() && g_up.status == 0) return reply(400, "No file arrived.");
  if (g_up.status != 0) return reply(g_up.status, g_up.error);
  reply(200, "ok");
}

// Computers and phones ask a few fixed addresses whether a network reaches the
// internet. On the hotspot every name leads here, so they are told yes: said
// no, they put up a sign-in window in which downloads do not work, or leave
// the network.
void handleOther() {
  const String uri = g_server->uri();
  if (uri == "/hotspot-detect.html" || uri == "/library/test/success.html") {
    return g_server->send(200, "text/html", "<HTML><HEAD><TITLE>Success</TITLE></HEAD><BODY>Success</BODY></HTML>");
  }
  if (uri == "/generate_204" || uri == "/gen_204" || uri == "/favicon.ico") return g_server->send(204, kPlain, "");
  if (uri == "/connecttest.txt") return g_server->send(200, "text/plain", "Microsoft Connect Test");
  if (uri == "/ncsi.txt") return g_server->send(200, "text/plain", "Microsoft NCSI");
  // Any other name typed on the hotspot lands on the page.
  const String host = g_server->hostHeader();
  if (g_hotspot && host.length() > 0 && host != g_ip.toString() && !host.startsWith(kHostName)) {
    g_server->sendHeader("Location", String("http://") + g_ip.toString() + "/");
    return g_server->send(302, kPlain, "");
  }
  reply(404, "Nothing here.");
}

bool startServer(Session& out) {
  g_act = Activity{};
  g_act.lastMs = millis();
  resetUpload();
  if (!g_block) g_block = static_cast<uint8_t*>(malloc(kBlock));
  if (!g_name) g_name = static_cast<char*>(malloc(kNameLen));
  if (!g_block || !g_name) {
    Serial.println("[share] no memory to serve files");
    return false;
  }
  g_mdns = MDNS.begin(kHostName);
  if (g_mdns) MDNS.addService("http", "tcp", 80);
  g_server = new WebServer(80);
  g_server->on("/", HTTP_GET, handlePage);
  g_server->on("/api/list", HTTP_GET, handleList);
  g_server->on("/api/get", HTTP_GET, handleGet);
  g_server->on("/api/delete", HTTP_POST, handleDelete);
  g_server->on("/api/mkdir", HTTP_POST, handleMkdir);
  g_server->on("/api/move", HTTP_POST, handleMove);
  g_server->on("/api/note", HTTP_GET, handleNoteGet);
  g_server->on("/api/note", HTTP_POST, handleNoteSaveDone, handleNoteSaveData);
  g_server->on("/api/nextcloud", HTTP_GET, handleNextcloudGet);
  g_server->on("/api/nextcloud", HTTP_POST, handleNextcloudSave);
  g_server->on("/api/nextcloud/forget", HTTP_POST, handleNextcloudForget);
  g_server->on("/api/ping", HTTP_GET, handlePing);
  g_server->on("/api/upload", HTTP_POST, handleUploadDone, handleUploadData);
  g_server->onNotFound(handleOther);
  g_server->begin();
  out.ip = g_ip.toString().c_str();
  out.host = g_mdns ? std::string(kHostName) + ".local" : std::string();
  Serial.printf("[share] serving at http://%s/%s%s (%s)\n", out.ip.c_str(), g_mdns ? " and http://" : "",
                out.host.c_str(), g_hotspot ? "hotspot" : "network");
  return true;
}

}  // namespace

void setNoteLimit(size_t capacity, bool (*growGuard)()) {
  g_noteCap = capacity;
  g_noteGuard = growGuard;
}

bool startHotspot(Session& out) {
  const storage::Hotspot hs = storage::hotspot();
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP);
  if (!WiFi.softAP(hs.name.c_str(), hs.password.c_str(), kHotspotChannel, 0, kHotspotClients)) {
    Serial.println("[share] the hotspot did not start");
    net::off();
    return false;
  }
  delay(100);  // the address is not there the instant softAP() returns
  g_hotspot = true;
  g_ip = WiFi.softAPIP();
  // Every name asked for on this network is this device.
  g_dns = new DNSServer();
  g_dns->setErrorReplyCode(DNSReplyCode::NoError);
  g_dns->start(53, "*", g_ip);
  out = Session{};
  out.hotspot = true;
  out.network = hs.name;
  out.password = hs.password;
  if (startServer(out)) return true;
  stop();
  return false;
}

bool startOnNetwork(const std::string& ssid, Session& out) {
  if (!net::connected()) return false;
  g_hotspot = false;
  g_ip = WiFi.localIP();
  out = Session{};
  out.network = ssid;
  if (startServer(out)) return true;
  stop();
  return false;
}

void poll() {
  if (g_dns) g_dns->processNextRequest();
  if (g_server) g_server->handleClient();
}

Activity activity() { return g_act; }

void stop() {
  if (g_server) {
    g_server->stop();
    delete g_server;
    g_server = nullptr;
  }
  if (g_up.file) g_up.file.close();
  if (!g_up.tmp.empty()) SdMan.remove(g_up.tmp.c_str());
  resetUpload();
  resetNoteSave();
  if (g_dns) {
    g_dns->stop();
    delete g_dns;
    g_dns = nullptr;
  }
  if (g_mdns) MDNS.end();
  g_mdns = false;
  free(g_block);
  free(g_name);
  g_block = nullptr;
  g_name = nullptr;
  if (g_hotspot) WiFi.softAPdisconnect(true);
  g_hotspot = false;
  net::off();
  Serial.printf("[share] stopped: %u requests, %u received, %u sent, %u deleted, %u moved or renamed\n",
                static_cast<unsigned>(g_act.requests), static_cast<unsigned>(g_act.received),
                static_cast<unsigned>(g_act.sent), static_cast<unsigned>(g_act.removed),
                static_cast<unsigned>(g_act.moved));
}

}  // namespace share
