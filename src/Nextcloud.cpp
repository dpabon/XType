#include "Nextcloud.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <SDCardManager.h>

#include <algorithm>
#include <cstring>
#include <strings.h>
#include <vector>

#include "Net.h"
#include "Storage.h"
#include "xcore/Nextcloud.h"
#include "xcore/Rtf.h"
#include "xcore/TextBuffer.h"
#include "xcore/Util.h"

namespace nextcloud {

namespace {

constexpr const char* kJson = "application/json; charset=UTF-8";
constexpr const char* kUploadTmp = "/XType/.nc-upload.tmp";
constexpr const char* kReplyTmp = "/XType/.nc-reply.tmp";
constexpr const char* kDownloadTmp = "/XType/.nc-download.tmp";
// Same largest note the app opens: 48 KB.
constexpr size_t kNoteCap = 48 * 1024;
constexpr int kManifestVersion = 2;

constexpr const char* kReasonBothChanged = "both_changed";
constexpr const char* kReasonLocalDeleted = "local_deleted_remote_changed";
constexpr const char* kReasonLocalChanged = "local_changed_remote_deleted";
constexpr const char* kReasonTitleCollision = "title_collision";

struct Config {
  std::string server;
  std::string user;
  std::string category;
  std::string password;
  std::string authorization;  // full Basic auth header value
};

struct Session {
  Config cfg;
  std::string base;
  std::string wifiSsid;
};

struct ErrorInfo {
  syncapi::FailureKind kind = syncapi::FailureKind::None;
  std::string title;
  std::string body;
};

struct RemoteNote {
  uint32_t id = 0;
  std::string title;
  std::string etag;
  std::string category;
};

struct RemoteFull {
  uint32_t id = 0;
  std::string title;
  std::string etag;
  std::string category;
  // The Markdown content is staged in kDownloadTmp, not kept in RAM.
};

struct UploadOutcome {
  uint32_t id = 0;
  std::string etag;
  std::string title;
};

struct FileRecord {
  bool present = false;
  uint32_t id = 0;
  std::string etag;
  std::string title;
  uint32_t crc = 0;
  uint32_t size = 0;
  uint32_t at = 0;
  bool renamed = false;  // renamed locally since the last sync
  bool paused = false;   // moved out of the synced category; left alone
};

struct DeleteRecord {
  uint32_t id = 0;
  std::string etag;
  std::string title;
};

enum class UploadResult { Ok, NotFound, PreconditionFailed, Error };

std::string connectedOn(const Session& s) {
  return s.wifiSsid.empty() ? std::string("Wi-Fi is connected") : "Connected to \"" + s.wifiSsid + "\"";
}

bool loadConfig(Config& cfg) {
  const storage::NextcloudConfig raw = storage::nextcloudConfig();
  if (!xcore::nc::normalizeServer(raw.url, &cfg.server) || !xcore::nc::cleanUser(raw.user, &cfg.user) ||
      !xcore::nc::cleanCategory(raw.category, &cfg.category) ||
      !xcore::nc::cleanPassword(storage::loadNextcloudPassword(), &cfg.password)) {
    return false;
  }
  cfg.authorization = xcore::nc::basicAuth(cfg.user, cfg.password);
  return true;
}

std::string enc(const std::string& value) { return xcore::urlEncode(value); }

bool sameName(const std::string& a, const std::string& b) { return strcasecmp(a.c_str(), b.c_str()) == 0; }

ErrorInfo unexpectedReply() {
  return {syncapi::FailureKind::Network, "Unexpected reply from Nextcloud",
          "Nextcloud did not send the reply XType expected.\n\nCheck that the server address on the Share page is "
          "the base address of your Nextcloud (for example https://cloud.example.com) and that the Notes app is "
          "installed."};
}

ErrorInfo storageError(const std::string& what) {
  return {syncapi::FailureKind::Storage, "Could not use the SD card",
          "Could not " + what + " on the SD card.\n\nCheck that the card is seated properly and has free space."};
}

ErrorInfo tooLargeError(const std::string& name) {
  return {syncapi::FailureKind::Storage, "Note too large for XType",
          "\"" + name + "\" is larger than the 48 KB a note can hold on XType. It was left as it was; make it "
          "smaller in Nextcloud and sync again."};
}

ErrorInfo describe(const Session& s, const net::Response& r) {
  if (r.status < 0) {
    switch (r.error) {
      case net::ErrorKind::WifiLost:
        return {syncapi::FailureKind::Wifi, "Wi-Fi disconnected",
                "Lost the Wi-Fi connection during sync.\n\nMove closer to your router or hotspot, or switch to "
                "another network under Wi-Fi, then try again."};
      case net::ErrorKind::DnsFailed:
        return {syncapi::FailureKind::Network, "Can't reach Nextcloud",
                connectedOn(s) + ", but its server name could not be looked up.\n\nCheck the server address on the "
                                 "Share page and that this Wi-Fi network has internet access, or switch to a phone "
                                 "hotspot under Wi-Fi."};
      case net::ErrorKind::TlsCert:
        return {syncapi::FailureKind::Network, "Secure connection blocked",
                connectedOn(s) + ", but the secure connection to Nextcloud was rejected.\n\nThe server certificate "
                                 "must be trusted by the device and the clock must be right. Hotel or cafe Wi-Fi login "
                                 "pages can also cause this; try a phone hotspot or another network."};
      case net::ErrorKind::TlsHandshake:
        return {syncapi::FailureKind::Network, "Couldn't connect securely",
                connectedOn(s) + ", but the secure handshake with Nextcloud failed.\n\nTry again in a moment. If it "
                                 "keeps happening, check that the server uses a current TLS certificate and try another "
                                 "network under Wi-Fi."};
      case net::ErrorKind::ConnectFailed:
        return {syncapi::FailureKind::Network, "Can't reach Nextcloud",
                connectedOn(s) + ", but the Nextcloud server did not answer.\n\nCheck the server address on the Share "
                                 "page and that this Wi-Fi network can reach it. If it is a home server, make sure it "
                                 "is reachable from this network or use a phone hotspot."};
      case net::ErrorKind::ConnectionLost:
        return {syncapi::FailureKind::Network, "Connection dropped",
                "The connection to Nextcloud cut out mid-transfer.\n\nTry syncing again: notes already transferred "
                "were saved. If it keeps dropping, move closer to your router or switch networks."};
      case net::ErrorKind::Timeout:
        return {syncapi::FailureKind::Network, "Nextcloud timed out",
                connectedOn(s) + ", but Nextcloud took too long to respond.\n\nTry again in a moment, move closer to "
                                 "your router, or switch to a faster network under Wi-Fi."};
      case net::ErrorKind::LowMemory:
        return {syncapi::FailureKind::Storage, "Low memory during sync",
                "XType ran low on memory while opening a secure connection or reading a note.\n\nTry sleeping and "
                "waking XType (hold Power, then wake) and syncing again from the Home screen."};
      case net::ErrorKind::None:
      case net::ErrorKind::Unknown:
        break;
    }
    return {syncapi::FailureKind::Network, "Network error",
            connectedOn(s) + ", but couldn't talk to Nextcloud.\n\nTry again in a moment, or switch to another network "
                             "under Wi-Fi."};
  }

  if (r.status == 401) {
    return {syncapi::FailureKind::Auth, "Nextcloud refused the app password",
            "Nextcloud did not accept the saved user name or app password.\n\nOn your phone or computer, create a new "
            "app password in Nextcloud under Settings > Security > Devices & sessions, then enter it on XType's "
            "Share page."};
  }
  if (r.status == 404) {
    return {syncapi::FailureKind::Config, "Nextcloud Notes not found",
            "The server answered, but the Notes app or note was not found.\n\nInstall and enable the Notes app in "
            "Nextcloud, and check that the server address on the Share page is the base address of your Nextcloud "
            "(for example https://cloud.example.com)."};
  }
  if (r.status == 400) {
    return {syncapi::FailureKind::Config, "Nextcloud refused the request",
            "Nextcloud could not accept the note's title or the category.\n\nCheck the category on the Share page: "
            "use a single folder name without a slash."};
  }
  if (r.status == 403) {
    return {syncapi::FailureKind::Server, "Nextcloud refused access",
            "Nextcloud did not allow this note to be changed.\n\nThe category or note may be read-only, or the app "
            "password may have been restricted. Check the Notes folder's permissions in Nextcloud."};
  }
  if (r.status == 412) {
    return {syncapi::FailureKind::Server, "Note changed in Nextcloud",
            "Nextcloud changed this note while XType was updating it. Nothing was overwritten. Sync again to see "
            "both versions and keep the one you want."};
  }
  if (r.status == 423) {
    return {syncapi::FailureKind::Server, "Nextcloud note is locked",
            "The note is open or locked in Nextcloud.\n\nClose it in the Notes app or on another device, then sync "
            "again."};
  }
  if (r.status == 507) {
    return {syncapi::FailureKind::Server, "Nextcloud storage is full",
            "Your Nextcloud storage is full, so the note could not be saved.\n\nFree up space in Nextcloud, then sync "
            "again."};
  }
  if (r.status == 429 || (r.status >= 500 && r.status <= 599)) {
    return {syncapi::FailureKind::Server, "Nextcloud is busy",
            "Nextcloud had a temporary server error.\n\nWait a minute and try syncing again."};
  }

  std::string detail;
  JsonDocument doc;
  if (!deserializeJson(doc, r.body)) {
    const char* msg = doc["message"] | static_cast<const char*>(nullptr);
    if (!msg) msg = doc["error"] | static_cast<const char*>(nullptr);
    if (msg && *msg) {
      detail = msg;
      if (detail.size() > 140) detail.resize(140);
    }
  }
  char buf[64];
  if (detail.empty()) {
    snprintf(buf, sizeof(buf), "HTTP %d", r.status);
    detail = buf;
  }
  return {syncapi::FailureKind::Server, "Nextcloud error",
          "Nextcloud couldn't complete the request: " + detail +
              ".\n\nTry syncing again. If it keeps happening, check the server and the Notes app in Nextcloud."};
}

// --- Manifest ---------------------------------------------------------------------

bool saveManifest(JsonDocument& manifest) {
  const std::string tmp = std::string(storage::kNextcloudSyncPath) + ".tmp";
  FsFile f = SdMan.open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  if (!f) return false;
  bool ok = serializeJson(manifest, f) > 0;
  ok = ok && f.sync();
  ok = f.close() && ok;
  if (!ok) {
    SdMan.remove(tmp.c_str());
    return false;
  }
  return SdMan.replaceFile(tmp.c_str(), storage::kNextcloudSyncPath);
}

JsonObject ensureObject(JsonDocument& manifest, const char* key) {
  if (!manifest[key].is<JsonObject>()) manifest[key].to<JsonObject>();
  return manifest[key].as<JsonObject>();
}

void normalizeManifest(JsonDocument& manifest) {
  ensureObject(manifest, "files");
  ensureObject(manifest, "pendingDeletes");
  ensureObject(manifest, "conflicts");
}

void loadManifest(JsonDocument& manifest) {
  SdMan.recoverWrittenFile(storage::kNextcloudSyncPath);
  FsFile f = SdMan.open(storage::kNextcloudSyncPath, O_RDONLY);
  if (f) {
    if (deserializeJson(manifest, f)) manifest.clear();
    f.close();
  }
  normalizeManifest(manifest);
}

void clearManifestFiles(JsonDocument& manifest) {
  manifest["files"].to<JsonObject>();
  manifest["pendingDeletes"].to<JsonObject>();
  manifest["conflicts"].to<JsonObject>();
  manifest.remove("deleted");  // titles whose card copy was deleted are no longer guarded
  manifest["lastSyncAt"] = 0;
}

void cleanupTemp() {
  SdMan.remove(kUploadTmp);
  SdMan.remove(kReplyTmp);
  SdMan.remove(kDownloadTmp);
}

FileRecord readFileRecord(JsonDocument& manifest, const std::string& name) {
  FileRecord r;
  JsonVariantConst v = manifest["files"][name.c_str()];
  if (!v.is<JsonObjectConst>()) return r;
  r.present = true;
  r.id = v["id"] | 0u;
  r.etag = v["etag"] | "";
  r.title = v["title"] | "";
  r.crc = v["crc"] | 0u;
  r.size = v["size"] | 0u;
  r.at = v["at"] | 0u;
  r.renamed = v["rename"] | false;
  r.paused = v["paused"] | false;
  return r;
}

void writeFileRecord(JsonDocument& manifest, const std::string& name, uint32_t id, const std::string& etag,
                     const std::string& title, uint32_t crc, uint32_t size, uint32_t at) {
  JsonObject entry = manifest["files"][name.c_str()].to<JsonObject>();
  entry["id"] = id;
  entry["etag"] = etag.c_str();
  entry["title"] = title.c_str();
  entry["crc"] = crc;
  entry["size"] = size;
  entry["at"] = at;
}

DeleteRecord readDeleteRecord(JsonDocument& manifest, const std::string& name) {
  DeleteRecord r;
  JsonVariantConst v = manifest["pendingDeletes"][name.c_str()];
  r.id = v["id"] | 0u;
  r.etag = v["etag"] | "";
  r.title = v["title"] | "";
  return r;
}

// Records a conflict. True if this is a new conflict (not one already known).
bool addConflict(JsonDocument& manifest, const std::string& name, uint32_t id, const std::string& etag,
                 const std::string& title, const char* reason) {
  JsonObject conflicts = manifest["conflicts"].as<JsonObject>();
  const bool fresh = conflicts[name.c_str()].isNull();
  JsonObject c = conflicts[name.c_str()].to<JsonObject>();
  c["id"] = id;
  c["etag"] = etag.c_str();
  c["title"] = title.c_str();
  c["reason"] = reason;
  return fresh;
}

bool hasConflict(JsonDocument& manifest, const std::string& name) {
  return !manifest["conflicts"][name.c_str()].isNull();
}

bool manifestReserves(JsonDocument& manifest, const std::string& candidate, const std::string& except) {
  for (const char* key : {"files", "pendingDeletes", "conflicts"}) {
    for (JsonPair kv : manifest[key].as<JsonObject>()) {
      const std::string other = kv.key().c_str();
      if (!sameName(other, except) && sameName(other, candidate)) return true;
    }
  }
  return false;
}

std::string sanitizedTitle(const std::string& remoteTitle) {
  std::string name = xcore::sanitizeNoteName(remoteTitle);
  if (name.empty()) name = "Nextcloud note";
  return name;
}

std::string uniqueLocalName(JsonDocument& manifest, const std::string& title, const std::string& suffix,
                            const std::string& except) {
  std::string base = xcore::sanitizeNoteName(title + suffix);
  if (base.empty()) base = xcore::sanitizeNoteName(std::string("Nextcloud note") + suffix);
  auto freeName = [&](const std::string& candidate) {
    return !storage::noteExists(candidate) && !manifestReserves(manifest, candidate, except);
  };
  if (freeName(base)) return base;
  for (int n = 2; n < 1000; ++n) {
    char tail[16];
    snprintf(tail, sizeof(tail), " (%d)", n);
    const size_t tailLen = strlen(tail);
    std::string prefix = base;
    if (prefix.size() + tailLen > xcore::kMaxNoteNameLen) {
      prefix.resize(xcore::kMaxNoteNameLen - tailLen);
      while (!prefix.empty() && prefix.back() == ' ') prefix.pop_back();
    }
    const std::string candidate = xcore::sanitizeNoteName(prefix + tail);
    if (freeName(candidate)) return candidate;
  }
  return base;
}

// --- File helpers -----------------------------------------------------------------

bool fileChecksum(const std::string& path, uint32_t& crc, uint32_t& size, uint32_t& words) {
  FsFile f = SdMan.open(path.c_str(), O_RDONLY);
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
    size += static_cast<uint32_t>(n);
  }
  f.close();
  words = storage::countWordsInFile(path);
  return true;
}

struct WriteCtx {
  FsFile* file = nullptr;
  bool ok = true;
};

void writeChunk(WriteCtx& ctx, const char* data, size_t len) {
  if (!ctx.ok || len == 0) return;
  if (ctx.file->write(data, len) != len) ctx.ok = false;
}

void writeEscaped(WriteCtx& ctx, const char* data, size_t len) {
  if (!ctx.ok || len == 0) return;
  std::string out;
  out.reserve(len + 16 + len / 8);
  xcore::nc::appendJsonEscaped(out, data, len);
  writeChunk(ctx, out.data(), out.size());
}

void markdownSink(void* p, const char* data, size_t len) { writeEscaped(*static_cast<WriteCtx*>(p), data, len); }

// Writes the JSON body for creating or updating a note to kUploadTmp: title,
// category and the note as Markdown. Rich Text notes are converted while
// writing, and the result is streamed from the card, never held whole in RAM
// beside a TLS connection.
bool buildPayload(const std::string& name, const Config& cfg, ErrorInfo& err) {
  SdMan.remove(kUploadTmp);
  FsFile out = SdMan.open(kUploadTmp, O_WRONLY | O_CREAT | O_TRUNC);
  if (!out) {
    err = storageError("create a temporary upload file");
    return false;
  }
  WriteCtx ctx{&out, true};
  const std::string head = "{\"title\":" + xcore::nc::jsonQuote(name) +
                           ",\"category\":" + xcore::nc::jsonQuote(cfg.category) + ",\"content\":\"";
  writeChunk(ctx, head.data(), head.size());

  if (storage::noteIsMarkdown(name)) {
    FsFile in = SdMan.open(storage::notePath(name).c_str(), O_RDONLY);
    if (!in) {
      out.close();
      SdMan.remove(kUploadTmp);
      err = storageError("read \"" + name + "\"");
      return false;
    }
    char chunk[512];
    for (;;) {
      const int n = in.read(chunk, sizeof(chunk));
      if (n < 0) {
        ctx.ok = false;
        break;
      }
      if (n == 0) break;
      writeEscaped(ctx, chunk, static_cast<size_t>(n));
      if (!ctx.ok) break;
    }
    in.close();
  } else {
    xcore::TextBuffer buf;
    buf.allocate(kNoteCap);
    const storage::LoadResult r = storage::loadNote(name, buf, false);
    if (r != storage::LoadResult::Ok) {
      buf.release();
      out.close();
      SdMan.remove(kUploadTmp);
      err = storageError("read \"" + name + "\"");
      return false;
    }
    xcore::writeMarkdown(buf, markdownSink, &ctx);
    buf.release();
  }

  const char tail[] = "\"}";
  writeChunk(ctx, tail, sizeof(tail) - 1);
  const bool synced = out.sync();
  const bool closed = out.close();
  if (!ctx.ok || !synced || !closed) {
    SdMan.remove(kUploadTmp);
    err = storageError("write a temporary upload file");
    return false;
  }
  return true;
}

// Saves Markdown staged in kDownloadTmp. An existing note keeps its type (Rich
// Text notes get the Markdown imported; Markdown notes keep it raw); a new note
// is created as Markdown. Reading from the card keeps the staged JSON string
// and the note buffer from being in RAM at the same time.
bool applyRemoteDownload(const std::string& name, bool exists, bool asMarkdown, uint32_t& crc, uint32_t& size,
                         uint32_t& words, ErrorInfo& err) {
  FsFile in = SdMan.open(kDownloadTmp, O_RDONLY);
  if (!in) {
    err = storageError("read the downloaded note");
    return false;
  }
  const size_t len = static_cast<size_t>(in.fileSize());
  if (len > kNoteCap) {
    in.close();
    SdMan.remove(kDownloadTmp);
    err = tooLargeError(name);
    return false;
  }
  xcore::TextBuffer buf;
  buf.allocate(xcore::TextBuffer::kMaxCapacity);
  bool readOk = true;
  char chunk[512];
  for (;;) {
    const int n = in.read(chunk, sizeof(chunk));
    if (n < 0) {
      readOk = false;
      break;
    }
    if (n == 0) break;
    if (!buf.insert(buf.size(), chunk, static_cast<size_t>(n))) {
      readOk = false;
      break;
    }
  }
  in.close();
  SdMan.remove(kDownloadTmp);
  if (!readOk) {
    err = tooLargeError(name);
    return false;
  }
  if (!asMarkdown) xcore::importMarkdown(buf);
  if (!exists) {
    if (!storage::createNote(name, true)) {
      err = storageError("create \"" + name + "\"");
      return false;
    }
  }
  if (!storage::saveNote(name, buf)) {
    if (!exists) storage::deleteNote(name);
    err = storageError("save \"" + name + "\"");
    return false;
  }
  if (!fileChecksum(storage::notePath(name), crc, size, words)) {
    err = storageError("read \"" + name + "\"");
    return false;
  }
  storage::recordSaved(name, words, storage::now());
  return true;
}

// --- HTTP -------------------------------------------------------------------------

net::Response apiCall(Session& s, const char* method, const String& url, FsFile* upload, size_t uploadSize,
                      FsFile* saveTo, const net::Header* headers = nullptr, size_t headerCount = 0) {
  net::SendOptions opt;
  opt.authorization = s.cfg.authorization.c_str();
  if (upload && uploadSize > 0) opt.contentType = kJson;
  opt.headers = headers;
  opt.headerCount = headerCount;
  opt.upload = upload;
  opt.uploadSize = uploadSize;
  opt.saveTo = saveTo;
  opt.retry = false;  // an interrupted create must not make a second note
  return net::send(method, url, opt);
}

bool readJsonFile(const char* path, JsonDocument& doc, JsonDocument* filter) {
  FsFile f = SdMan.open(path, O_RDONLY);
  if (!f) return false;
  const DeserializationError err =
      filter ? deserializeJson(doc, f, DeserializationOption::Filter(*filter)) : deserializeJson(doc, f);
  f.close();
  return !err;
}

// --- Notes API --------------------------------------------------------------------

RemoteNote* findRemote(std::vector<RemoteNote>& remote, uint32_t id) {
  for (RemoteNote& r : remote) {
    if (r.id == id) return &r;
  }
  return nullptr;
}

void eraseRemote(std::vector<RemoteNote>& remote, uint32_t id) {
  remote.erase(std::remove_if(remote.begin(), remote.end(), [&](const RemoteNote& r) { return r.id == id; }),
               remote.end());
}

bool claimed(const std::vector<uint32_t>& ids, uint32_t id) {
  return std::find(ids.begin(), ids.end(), id) != ids.end();
}

bool fetchRemoteList(Session& s, std::vector<RemoteNote>& out, ErrorInfo& err) {
  SdMan.remove(kReplyTmp);
  FsFile reply = SdMan.open(kReplyTmp, O_WRONLY | O_CREAT | O_TRUNC);
  if (!reply) {
    err = storageError("create a temporary reply file");
    return false;
  }
  const String url = String(s.base.c_str()) + "/notes?category=" + enc(s.cfg.category).c_str() + "&exclude=content";
  const net::Response r = apiCall(s, "GET", url, nullptr, 0, &reply);
  reply.close();
  if (!r.ok()) {
    SdMan.remove(kReplyTmp);
    err = describe(s, r);
    return false;
  }
  JsonDocument filter;
  filter[0]["id"] = true;
  filter[0]["title"] = true;
  filter[0]["etag"] = true;
  filter[0]["category"] = true;
  JsonDocument doc;
  const bool parsed = readJsonFile(kReplyTmp, doc, &filter);
  SdMan.remove(kReplyTmp);
  if (!parsed || !doc.is<JsonArray>()) {
    err = unexpectedReply();
    return false;
  }
  out.clear();
  for (JsonObject item : doc.as<JsonArray>()) {
    const uint32_t id = item["id"] | 0u;
    const char* category = item["category"] | "";
    // The category query needs Notes API 1.1; check each note too, so an older
    // server that ignores it can never make us touch a note from elsewhere.
    if (id != 0 && strcmp(category, s.cfg.category.c_str()) == 0) {
      out.push_back({id, item["title"] | "", item["etag"] | "", category});
    }
  }
  return true;
}

// Metadata of one note without its content. False on a network/API error;
// `exists` is false for a 404.
bool fetchNoteMeta(Session& s, uint32_t id, RemoteNote& out, bool& exists, ErrorInfo& err) {
  exists = false;
  SdMan.remove(kReplyTmp);
  FsFile reply = SdMan.open(kReplyTmp, O_WRONLY | O_CREAT | O_TRUNC);
  if (!reply) {
    err = storageError("create a temporary reply file");
    return false;
  }
  String url = String(s.base.c_str()) + "/notes/";
  url += id;
  url += "?exclude=content";
  const net::Response r = apiCall(s, "GET", url, nullptr, 0, &reply);
  reply.close();
  if (r.status == 404) {
    SdMan.remove(kReplyTmp);
    return true;
  }
  if (!r.ok()) {
    SdMan.remove(kReplyTmp);
    err = describe(s, r);
    return false;
  }
  JsonDocument filter;
  filter["id"] = true;
  filter["title"] = true;
  filter["etag"] = true;
  filter["category"] = true;
  JsonDocument doc;
  const bool parsed = readJsonFile(kReplyTmp, doc, &filter);
  SdMan.remove(kReplyTmp);
  if (!parsed || !doc.is<JsonObject>()) {
    err = unexpectedReply();
    return false;
  }
  out.id = doc["id"] | 0u;
  out.title = doc["title"] | "";
  out.etag = doc["etag"] | "";
  out.category = doc["category"] | "";
  if (out.id == 0) {
    err = unexpectedReply();
    return false;
  }
  exists = true;
  return true;
}

// Full note including content. Closes the secure connection before parsing so
// the TLS stack and the decoded note text are not in RAM together.
bool fetchNoteFull(Session& s, uint32_t id, RemoteFull& out, bool& exists, ErrorInfo& err) {
  exists = false;
  SdMan.remove(kReplyTmp);
  FsFile reply = SdMan.open(kReplyTmp, O_WRONLY | O_CREAT | O_TRUNC);
  if (!reply) {
    err = storageError("create a temporary reply file");
    return false;
  }
  String url = String(s.base.c_str()) + "/notes/";
  url += id;
  const net::Response r = apiCall(s, "GET", url, nullptr, 0, &reply);
  reply.close();
  if (r.status == 404) {
    SdMan.remove(kReplyTmp);
    return true;
  }
  if (!r.ok()) {
    SdMan.remove(kReplyTmp);
    err = describe(s, r);
    return false;
  }
  net::closeConnections();
  JsonDocument filter;
  filter["id"] = true;
  filter["title"] = true;
  filter["etag"] = true;
  filter["category"] = true;
  filter["content"] = true;
  filter["error"] = true;
  JsonDocument doc;
  const bool parsed = readJsonFile(kReplyTmp, doc, &filter);
  SdMan.remove(kReplyTmp);
  if (!parsed || !doc.is<JsonObject>()) {
    err = unexpectedReply();
    return false;
  }
  if (doc["error"] | false) {
    err = {syncapi::FailureKind::Server, "Nextcloud couldn't read the note",
           "Nextcloud reported that it could not read this note's content. Check the note in Nextcloud and try "
           "again."};
    return false;
  }
  out.id = doc["id"] | 0u;
  out.title = doc["title"] | "";
  out.etag = doc["etag"] | "";
  out.category = doc["category"] | "";
  if (out.id == 0) {
    err = unexpectedReply();
    return false;
  }
  const char* content = doc["content"] | "";
  const size_t contentLen = strlen(content);
  if (contentLen > kNoteCap) {
    err = tooLargeError(out.title);
    return false;
  }
  SdMan.remove(kDownloadTmp);
  FsFile staged = SdMan.open(kDownloadTmp, O_WRONLY | O_CREAT | O_TRUNC);
  if (!staged) {
    err = storageError("create a temporary download file");
    return false;
  }
  bool writeOk = contentLen == 0 || staged.write(content, contentLen) == contentLen;
  writeOk = staged.sync() && writeOk;
  writeOk = staged.close() && writeOk;
  if (!writeOk) {
    SdMan.remove(kDownloadTmp);
    err = storageError("write a temporary download file");
    return false;
  }
  exists = true;
  return true;
}

// Creates (id == 0) or updates (id != 0) one note from kUploadTmp. An update
// sends If-Match with the ETag the update was based on.
UploadResult sendNote(Session& s, bool create, uint32_t id, const std::string& ifMatch, UploadOutcome& outcome,
                      ErrorInfo& err) {
  FsFile payload = SdMan.open(kUploadTmp, O_RDONLY);
  if (!payload) {
    err = storageError("read the temporary upload file");
    return UploadResult::Error;
  }
  const size_t payloadSize = static_cast<size_t>(payload.fileSize());
  SdMan.remove(kReplyTmp);
  FsFile reply = SdMan.open(kReplyTmp, O_WRONLY | O_CREAT | O_TRUNC);
  if (!reply) {
    payload.close();
    err = storageError("create a temporary reply file");
    return UploadResult::Error;
  }
  String url = String(s.base.c_str()) + "/notes";
  if (!create) {
    url += "/";
    url += id;
  }
  net::Header header{"If-Match", nullptr};
  const net::Header* headers = nullptr;
  size_t headerCount = 0;
  // Nextcloud Notes compares If-Match against the ETag wrapped in double
  // quotes (an HTTP entity-tag), although its API returns the bare hash.
  std::string quotedIfMatch;
  if (!create && !ifMatch.empty()) {
    quotedIfMatch = ifMatch.front() == '"' && ifMatch.back() == '"' ? ifMatch : "\"" + ifMatch + "\"";
    header.value = quotedIfMatch.c_str();
    headers = &header;
    headerCount = 1;
  }
  const net::Response r = apiCall(s, create ? "POST" : "PUT", url, &payload, payloadSize, &reply, headers, headerCount);
  payload.close();
  reply.close();
  if (!r.ok()) {
    SdMan.remove(kReplyTmp);
    if (!create && r.status == 404) return UploadResult::NotFound;
    if (!create && r.status == 412) return UploadResult::PreconditionFailed;
    err = describe(s, r);
    return UploadResult::Error;
  }

  JsonDocument filter;
  filter["id"] = true;
  filter["etag"] = true;
  filter["title"] = true;
  JsonDocument doc;
  const bool parsed = readJsonFile(kReplyTmp, doc, &filter);
  SdMan.remove(kReplyTmp);
  if (!parsed || !doc.is<JsonObject>()) {
    err = unexpectedReply();
    return UploadResult::Error;
  }
  outcome.id = doc["id"] | 0u;
  outcome.etag = doc["etag"] | "";
  outcome.title = doc["title"] | "";
  if (outcome.id == 0) {
    err = unexpectedReply();
    return UploadResult::Error;
  }
  return UploadResult::Ok;
}

bool deleteRemote(Session& s, uint32_t id, ErrorInfo& err) {
  String url = String(s.base.c_str()) + "/notes/";
  url += id;
  const net::Response r = apiCall(s, "DELETE", url, nullptr, 0, nullptr);
  if (r.ok() || r.status == 404) return true;
  err = describe(s, r);
  return false;
}

// Builds and sends the note under `name` to an existing or new remote note.
UploadResult putLocalNote(Session& s, const std::string& name, bool remoteExists, uint32_t id,
                          const std::string& ifMatch, UploadOutcome& out, ErrorInfo& err) {
  net::closeConnections();
  if (!buildPayload(name, s.cfg, err)) return UploadResult::Error;
  if (!remoteExists) return sendNote(s, true, 0, "", out, err);
  UploadResult r = sendNote(s, false, id, ifMatch, out, err);
  if (r == UploadResult::NotFound) {
    net::closeConnections();
    r = sendNote(s, true, 0, "", out, err);
  }
  return r;
}

std::string conflictSentence(JsonDocument& manifest) {
  std::vector<std::string> names;
  for (JsonPair kv : manifest["conflicts"].as<JsonObject>()) names.push_back(kv.key().c_str());
  if (names.empty()) return {};
  const std::string count = std::to_string(names.size());
  std::string s = count + (names.size() == 1 ? " note needs attention: \"" : " notes need attention: \"");
  if (names.size() == 1) {
    s += names[0] + "\"";
  } else if (names.size() == 2) {
    s += names[0] + "\" and \"" + names[1] + "\"";
  } else {
    s += names[0] + "\", \"" + names[1] + "\" and " + std::to_string(names.size() - 2) + " more";
  }
  s += ". Open Sync settings > Conflicts.";
  return s;
}

std::string summaryText(const syncapi::Result& res) {
  std::vector<std::string> parts;
  auto add = [&](int n, const char* singular, const char* plural) {
    if (n > 0) parts.push_back(std::to_string(n) + " " + (n == 1 ? singular : plural));
  };
  add(res.uploaded, "uploaded", "uploaded");
  add(res.downloaded, "downloaded", "downloaded");
  add(res.deleted, "deleted", "deleted");
  if (parts.empty()) {
    return "Everything is already up to date (" + std::to_string(res.unchanged) +
           (res.unchanged == 1 ? " note)." : " notes).");
  }
  std::string out = "Sync complete: ";
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i) out += ", ";
    out += parts[i];
  }
  out += ".";
  return out;
}

void applyResultEffects(JsonDocument& manifest, const std::string& name) {
  manifest["conflicts"].as<JsonObject>().remove(name.c_str());
  manifest["pendingDeletes"].as<JsonObject>().remove(name.c_str());
  if (manifest["deleted"].is<JsonObject>()) manifest["deleted"].as<JsonObject>().remove(name.c_str());
}

}  // namespace

// --- Public interface -------------------------------------------------------------

bool configured() {
  Config cfg;
  return loadConfig(cfg);
}

void noteRenamed(const std::string& from, const std::string& to) {
  JsonDocument manifest;
  loadManifest(manifest);
  JsonObject files = manifest["files"].as<JsonObject>();
  bool changed = false;
  JsonObject old = files[from.c_str()].as<JsonObject>();
  if (!old.isNull()) {
    files[to.c_str()].set(old);
    files[to.c_str()]["rename"] = true;
    files.remove(from.c_str());
    changed = true;
  }
  JsonObject conflicts = manifest["conflicts"].as<JsonObject>();
  JsonObject oldConflict = conflicts[from.c_str()].as<JsonObject>();
  if (!oldConflict.isNull()) {
    conflicts[to.c_str()].set(oldConflict);
    conflicts.remove(from.c_str());
    changed = true;
  }
  if (changed) saveManifest(manifest);
}

void noteDeleted(const std::string& name) {
  JsonDocument manifest;
  loadManifest(manifest);
  bool changed = false;
  if (hasConflict(manifest, name)) {
    // Keep the conflict: the Nextcloud copy may have changed, and the user can
    // still choose to restore it or delete it from the Conflicts screen.
    JsonObject files = manifest["files"].as<JsonObject>();
    if (!files[name.c_str()].isNull()) {
      files.remove(name.c_str());
      changed = true;
    }
  } else {
    JsonObject files = manifest["files"].as<JsonObject>();
    JsonObject old = files[name.c_str()].as<JsonObject>();
    if (!old.isNull()) {
      manifest["pendingDeletes"][name.c_str()].set(old);
      files.remove(name.c_str());
      changed = true;
    }
  }
  if (changed) saveManifest(manifest);
}

void signOut() {
  JsonDocument manifest;
  loadManifest(manifest);
  manifest["server"] = "";
  manifest["user"] = "";
  manifest["category"] = "";
  clearManifestFiles(manifest);
  saveManifest(manifest);
}

uint32_t lastSyncedAt() {
  JsonDocument manifest;
  loadManifest(manifest);
  uint32_t at = manifest["lastSyncAt"] | 0u;
  if (at != 0) return at;
  for (JsonPair kv : manifest["files"].as<JsonObject>()) {
    const uint32_t fileAt = kv.value()["at"] | 0u;
    if (fileAt > at) at = fileAt;
  }
  return at;
}

const char* conflictReasonLabel(const std::string& reason) {
  if (reason == kReasonLocalDeleted) return "Deleted here, changed in Nextcloud";
  if (reason == kReasonLocalChanged) return "Changed here, deleted in Nextcloud";
  if (reason == kReasonTitleCollision) return "Title clashes with another note";
  return "Changed here and in Nextcloud";
}

std::vector<ConflictInfo> conflicts() {
  JsonDocument manifest;
  loadManifest(manifest);
  std::vector<ConflictInfo> out;
  for (JsonPair kv : manifest["conflicts"].as<JsonObject>()) {
    ConflictInfo c;
    c.name = kv.key().c_str();
    c.reason = kv.value()["reason"] | kReasonBothChanged;
    c.localExists = storage::noteExists(c.name);
    out.push_back(std::move(c));
  }
  std::sort(out.begin(), out.end(), [](const ConflictInfo& a, const ConflictInfo& b) {
    return xcore::nameLess(a.name, b.name);
  });
  return out;
}

syncapi::Result sync(syncapi::Ui& ui, const char* wifiSsid) {
  syncapi::Result res;
  Session s;
  if (wifiSsid) s.wifiSsid = wifiSsid;
  if (!loadConfig(s.cfg)) {
    res.failureKind = syncapi::FailureKind::Config;
    res.title = "Nextcloud is not set up";
    res.message = "Enter the Nextcloud server address, user name and app password on XType's Share page, then sync "
                  "again. Google Drive can be chosen instead under Sync settings.";
    return res;
  }
  s.base = xcore::nc::apiBase(s.cfg.server);
  cleanupTemp();

  if (ui.cancelled()) {
    res.failureKind = syncapi::FailureKind::Cancelled;
    res.title = "Sync cancelled";
    res.message = "Sync cancelled.";
    return res;
  }

  ui.status("Checking the Nextcloud category...");
  JsonDocument manifest;
  loadManifest(manifest);
  if (String(manifest["server"] | "") != s.cfg.server.c_str() || String(manifest["user"] | "") != s.cfg.user.c_str() ||
      String(manifest["category"] | "") != s.cfg.category.c_str()) {
    clearManifestFiles(manifest);
    manifest["server"] = s.cfg.server.c_str();
    manifest["user"] = s.cfg.user.c_str();
    manifest["category"] = s.cfg.category.c_str();
    saveManifest(manifest);
  }
  manifest["version"] = kManifestVersion;
  normalizeManifest(manifest);

  ErrorInfo err;
  std::vector<RemoteNote> remote;
  if (!fetchRemoteList(s, remote, err)) {
    cleanupTemp();
    res.failureKind = err.kind;
    res.title = err.title;
    res.message = err.body;
    return res;
  }

  // Conflicts already known stay blocked and count in the result.
  res.conflicts = static_cast<int>(manifest["conflicts"].as<JsonObject>().size());

  std::vector<std::string> notes = storage::listNotes();
  auto localPresent = [&](const std::string& name) {
    return std::find(notes.begin(), notes.end(), name) != notes.end();
  };

  // A note file that disappeared without noteDeleted (for example removed from
  // the card in a computer) is treated as a local deletion.
  {
    std::vector<std::string> vanished;
    for (JsonPair kv : manifest["files"].as<JsonObject>()) {
      const std::string name = kv.key().c_str();
      if (!localPresent(name) && !hasConflict(manifest, name)) vanished.push_back(name);
    }
    for (const std::string& name : vanished) {
      JsonObject files = manifest["files"].as<JsonObject>();
      manifest["pendingDeletes"][name.c_str()].set(files[name.c_str()]);
      files.remove(name.c_str());
      saveManifest(manifest);
    }
  }

  // --- Deletions made on XType: delete the Nextcloud note unless it changed there.
  bool cancelled = false;
  {
    std::vector<std::string> names;
    for (JsonPair kv : manifest["pendingDeletes"].as<JsonObject>()) names.push_back(kv.key().c_str());
    for (const std::string& name : names) {
      if (ui.cancelled()) {
        cancelled = true;
        break;
      }
      if (manifest["pendingDeletes"][name.c_str()].isNull()) continue;
      if (hasConflict(manifest, name)) {
        manifest["pendingDeletes"].as<JsonObject>().remove(name.c_str());
        saveManifest(manifest);
        continue;
      }
      const DeleteRecord d = readDeleteRecord(manifest, name);
      RemoteNote* rem = findRemote(remote, d.id);
      if (!rem) {
        // Already gone from the category (deleted or moved elsewhere).
        manifest["pendingDeletes"].as<JsonObject>().remove(name.c_str());
        saveManifest(manifest);
        continue;
      }
      const bool remoteChanged = rem->etag != d.etag;
      const bool localBack = localPresent(name);
      if (remoteChanged) {
        const char* reason = localBack ? kReasonBothChanged : kReasonLocalDeleted;
        if (addConflict(manifest, name, d.id, rem->etag, rem->title, reason)) ++res.conflicts;
        manifest["pendingDeletes"].as<JsonObject>().remove(name.c_str());
        saveManifest(manifest);
        continue;
      }
      char line[160];
      snprintf(line, sizeof(line), "Deleting in Nextcloud: %s", name.c_str());
      ui.status(line);
      if (!deleteRemote(s, d.id, err)) {
        res.failureKind = err.kind;
        res.title = err.title;
        res.message = err.body;
        cleanupTemp();
        return res;
      }
      eraseRemote(remote, d.id);
      manifest["pendingDeletes"].as<JsonObject>().remove(name.c_str());
      if (!localBack) ++res.deleted;
      saveManifest(manifest);
    }
  }

  // Note ids already spoken for, so a new remote note is never downloaded over
  // a managed, conflicted or paused one.
  std::vector<uint32_t> claimedIds;
  for (JsonPair kv : manifest["files"].as<JsonObject>()) {
    const uint32_t id = kv.value()["id"] | 0u;
    if (id != 0) claimedIds.push_back(id);
  }
  for (JsonPair kv : manifest["conflicts"].as<JsonObject>()) {
    const uint32_t id = kv.value()["id"] | 0u;
    if (id != 0) claimedIds.push_back(id);
  }

  std::vector<storage::SyncRecord> synced;

  // --- Notes on the card.
  for (const std::string& name : notes) {
    if (cancelled) break;
    if (ui.cancelled()) {
      cancelled = true;
      break;
    }
    if (hasConflict(manifest, name)) continue;

    FileRecord rec = readFileRecord(manifest, name);
    if (rec.present && rec.paused) {
      if (rec.id == 0 || !findRemote(remote, rec.id)) continue;  // still outside the category
      manifest["files"][name.c_str()].as<JsonObject>().remove("paused");
      rec.paused = false;
    }

    uint32_t crc = 0;
    uint32_t size = 0;
    uint32_t words = 0;
    if (!fileChecksum(storage::notePath(name), crc, size, words)) {
      err = storageError("read \"" + name + "\"");
      ++res.failed;
      break;
    }
    const uint32_t now = storage::now();

    if (rec.id == 0) {
      // A new local note. If a note of that title is already in the category
      // (first sync, or a lost sync record), do not overwrite either silently.
      bool adoptedConflict = false;
      if (!(manifest["deleted"][name.c_str()] | false)) {
        for (const RemoteNote& r : remote) {
          if (sameName(r.title, name) && !claimed(claimedIds, r.id)) {
            if (addConflict(manifest, name, r.id, r.etag, r.title, kReasonBothChanged)) ++res.conflicts;
            claimedIds.push_back(r.id);
            saveManifest(manifest);
            adoptedConflict = true;
            break;
          }
        }
      }
      if (adoptedConflict) continue;
      char line[160];
      snprintf(line, sizeof(line), "Uploading: %s", name.c_str());
      ui.status(line);
      UploadOutcome out;
      const UploadResult r = putLocalNote(s, name, false, 0, "", out, err);
      if (r != UploadResult::Ok) {
        ++res.failed;
        break;
      }
      writeFileRecord(manifest, name, out.id, out.etag, out.title, crc, size, now);
      if (manifest["deleted"].is<JsonObject>()) manifest["deleted"].as<JsonObject>().remove(name.c_str());
      claimedIds.push_back(out.id);
      synced.push_back({name, words, now});
      ++res.uploaded;
      saveManifest(manifest);
      continue;
    }

    RemoteNote* rem = findRemote(remote, rec.id);
    if (!rec.paused && !rem) {
      // Not in the category now: either deleted in Nextcloud, or moved to
      // another category. Check which before touching the local copy.
      RemoteNote meta;
      bool exists = false;
      if (!fetchNoteMeta(s, rec.id, meta, exists, err)) {
        ++res.failed;
        break;
      }
      if (exists) {
        manifest["files"][name.c_str()]["paused"] = true;
        saveManifest(manifest);
        continue;
      }
      const bool localChanged = rec.renamed || rec.crc != crc || rec.size != size;
      if (localChanged) {
        if (addConflict(manifest, name, rec.id, rec.etag, rec.title, kReasonLocalChanged)) ++res.conflicts;
        saveManifest(manifest);
        continue;
      }
      char line[160];
      snprintf(line, sizeof(line), "Deleting from XType: %s", name.c_str());
      ui.status(line);
      if (!storage::deleteNote(name)) {
        err = storageError("delete \"" + name + "\"");
        ++res.failed;
        break;
      }
      manifest["files"].as<JsonObject>().remove(name.c_str());
      res.removed.push_back(name);
      ++res.deleted;
      saveManifest(manifest);
      continue;
    }

    const bool localChanged = rec.renamed || rec.crc != crc || rec.size != size;
    const bool remoteChanged = rec.etag != rem->etag;

    if (!localChanged && !remoteChanged) {
      ++res.unchanged;
      if (manifest["files"][name.c_str()]["at"].isNull()) manifest["files"][name.c_str()]["at"] = now;
      synced.push_back({name, words, manifest["files"][name.c_str()]["at"] | 0u});
      continue;
    }

    if (localChanged && !remoteChanged) {
      char line[160];
      snprintf(line, sizeof(line), "Uploading: %s", name.c_str());
      ui.status(line);
      UploadOutcome out;
      const UploadResult r = putLocalNote(s, name, true, rec.id, rec.etag, out, err);
      if (r == UploadResult::PreconditionFailed) {
        if (addConflict(manifest, name, rec.id, rem->etag, rem->title, kReasonBothChanged)) ++res.conflicts;
        saveManifest(manifest);
        continue;
      }
      if (r == UploadResult::NotFound) {
        if (addConflict(manifest, name, rec.id, rec.etag, rec.title, kReasonLocalChanged)) ++res.conflicts;
        saveManifest(manifest);
        continue;
      }
      if (r != UploadResult::Ok && rec.id != 0) {
        ++res.failed;
        break;
      }
      writeFileRecord(manifest, name, out.id, out.etag, out.title, crc, size, now);
      claimedIds.push_back(out.id);
      synced.push_back({name, words, now});
      ++res.uploaded;
      saveManifest(manifest);
      continue;
    }

    if (!localChanged && remoteChanged) {
      const std::string desired = sanitizedTitle(rem->title);
      const bool renameNeeded = !sameName(desired, name);
      if (renameNeeded && (storage::noteExists(desired) || manifestReserves(manifest, desired, name))) {
        if (addConflict(manifest, name, rec.id, rem->etag, rem->title, kReasonTitleCollision)) ++res.conflicts;
        saveManifest(manifest);
        continue;
      }
      char line[160];
      snprintf(line, sizeof(line), "Downloading: %s", name.c_str());
      ui.status(line);
      RemoteFull full;
      bool exists = false;
      if (!fetchNoteFull(s, rec.id, full, exists, err)) {
        ++res.failed;
        break;
      }
      if (!exists) {
        if (addConflict(manifest, name, rec.id, rec.etag, rec.title, kReasonLocalChanged)) ++res.conflicts;
        saveManifest(manifest);
        continue;
      }
      if (!sameName(full.category, s.cfg.category)) {
        manifest["files"][name.c_str()]["paused"] = true;
        saveManifest(manifest);
        continue;
      }
      const bool asMarkdown = storage::noteIsMarkdown(name);
      uint32_t ncrc = 0;
      uint32_t nsize = 0;
      uint32_t nwords = 0;
      if (!applyRemoteDownload(name, true, asMarkdown, ncrc, nsize, nwords, err)) {
        ++res.failed;
        break;
      }
      std::string target = name;
      if (renameNeeded) {
        if (!storage::renameNote(name, desired)) {
          err = storageError("rename \"" + name + "\"");
          ++res.failed;
          break;
        }
        target = desired;
        manifest["files"].as<JsonObject>().remove(name.c_str());
        res.renamed.push_back({name, target});
      }
      writeFileRecord(manifest, target, rec.id, full.etag, full.title, ncrc, nsize, now);
      ++res.downloaded;
      saveManifest(manifest);
      continue;
    }

    if (localChanged && remoteChanged) {
      if (addConflict(manifest, name, rec.id, rem->etag, rem->title, kReasonBothChanged)) ++res.conflicts;
      saveManifest(manifest);
    }
  }

  // --- Notes that exist only in Nextcloud.
  if (!cancelled) {
    std::vector<RemoteNote> newOnServer;
    for (const RemoteNote& r : remote) {
      if (!claimed(claimedIds, r.id)) newOnServer.push_back(r);
    }
    for (const RemoteNote& r : newOnServer) {
      if (ui.cancelled()) {
        cancelled = true;
        break;
      }
      const std::string name = uniqueLocalName(manifest, r.title, "", "");
      char line[160];
      snprintf(line, sizeof(line), "Downloading: %s", name.c_str());
      ui.status(line);
      RemoteFull full;
      bool exists = false;
      if (!fetchNoteFull(s, r.id, full, exists, err)) {
        ++res.failed;
        break;
      }
      if (!exists) continue;
      if (!sameName(full.category, s.cfg.category)) {
        claimedIds.push_back(r.id);
        continue;
      }
      uint32_t crc = 0;
      uint32_t size = 0;
      uint32_t words = 0;
      if (!applyRemoteDownload(name, false, true, crc, size, words, err)) {
        ++res.failed;
        break;
      }
      writeFileRecord(manifest, name, r.id, full.etag, full.title, crc, size, storage::now());
      claimedIds.push_back(r.id);
      ++res.downloaded;
      saveManifest(manifest);
    }
  }

  cleanupTemp();
  const bool ok = !cancelled && res.failed == 0;
  if (ok) {
    const uint32_t syncedNow = storage::now();
    if (syncedNow != 0) manifest["lastSyncAt"] = syncedNow;
  }
  saveManifest(manifest);
  storage::recordSynced(synced);

  res.conflicts = static_cast<int>(manifest["conflicts"].as<JsonObject>().size());
  const std::string conflictMsg = conflictSentence(manifest);
  res.ok = ok;
  if (cancelled) {
    res.failureKind = syncapi::FailureKind::Cancelled;
    res.title = "Sync cancelled";
    res.message = "Sync cancelled. " + std::to_string(res.uploaded) + " uploaded, " + std::to_string(res.downloaded) +
                  " downloaded, " + std::to_string(res.deleted) + " deleted before stopping.";
  } else if (res.failed > 0) {
    res.failureKind = err.kind == syncapi::FailureKind::None ? syncapi::FailureKind::Network : err.kind;
    res.title = err.title.empty() ? "Nextcloud" : err.title;
    res.message = err.body;
    if (res.uploaded + res.downloaded + res.deleted > 0) {
      res.message = summaryText(res) + "\n\n" + err.body;
    }
  } else {
    res.message = summaryText(res);
    if (!conflictMsg.empty()) {
      res.message += "\n\n" + conflictMsg;
      res.title = "Some notes need attention";
    } else {
      res.title = "Sync complete";
    }
  }
  return res;
}

syncapi::Result resolveConflict(syncapi::Ui& ui, const std::string& name, ConflictAction action,
                                const char* wifiSsid) {
  syncapi::Result res;
  Session s;
  if (wifiSsid) s.wifiSsid = wifiSsid;
  if (!loadConfig(s.cfg)) {
    res.failureKind = syncapi::FailureKind::Config;
    res.title = "Nextcloud is not set up";
    res.message = "Enter the Nextcloud server address, user name and app password on the Share page.";
    return res;
  }
  s.base = xcore::nc::apiBase(s.cfg.server);
  cleanupTemp();
  JsonDocument manifest;
  loadManifest(manifest);
  normalizeManifest(manifest);
  JsonVariantConst conflict = manifest["conflicts"][name.c_str()];
  if (!conflict.is<JsonObjectConst>()) {
    res.failureKind = syncapi::FailureKind::Config;
    res.title = "Nothing to resolve";
    res.message = "That note no longer needs attention.";
    return res;
  }
  const uint32_t id = conflict["id"] | 0u;
  ErrorInfo err;
  auto fail = [&](const ErrorInfo& e) {
    cleanupTemp();
    res.ok = false;
    res.failureKind = e.kind;
    res.title = e.title;
    res.message = e.body;
    return res;
  };
  if (id == 0) return fail(storageError("read the conflict record"));

  ui.status("Checking the note in Nextcloud...");
  RemoteNote meta;
  bool remoteExists = false;
  if (!fetchNoteMeta(s, id, meta, remoteExists, err)) return fail(err);
  const bool localExists = storage::noteExists(name);

  if (action == ConflictAction::UseXType) {
    if (!localExists) {
      if (remoteExists) {
        ui.status("Deleting from Nextcloud...");
        if (!deleteRemote(s, id, err)) return fail(err);
        ++res.deleted;
      }
      applyResultEffects(manifest, name);
      manifest["files"].as<JsonObject>().remove(name.c_str());
      saveManifest(manifest);
      res.ok = true;
      res.title = "Conflict resolved";
      res.message = remoteExists ? "Deleted \"" + name + "\" in Nextcloud; the local copy is already gone."
                                 : "The conflict for \"" + name + "\" was cleared.";
      return res;
    }

    uint32_t crc = 0;
    uint32_t size = 0;
    uint32_t words = 0;
    if (!fileChecksum(storage::notePath(name), crc, size, words)) {
      return fail(storageError("read \"" + name + "\""));
    }
    ui.status("Uploading the XType version...");
    UploadOutcome out;
    UploadResult r = putLocalNote(s, name, remoteExists, id, meta.etag, out, err);
    if (r == UploadResult::PreconditionFailed) {
      // The Nextcloud copy changed again since it was checked. Read its latest
      // ETag and overwrite once, as the user asked to keep the XType version.
      RemoteNote fresh;
      bool freshExists = false;
      if (!fetchNoteMeta(s, id, fresh, freshExists, err)) return fail(err);
      r = putLocalNote(s, name, freshExists, id, fresh.etag, out, err);
    }
    if (r != UploadResult::Ok) {
      if (r == UploadResult::PreconditionFailed) {
        return fail({syncapi::FailureKind::Server, "Note changed again",
                     "Nextcloud changed this note again while resolving it. Try once more."});
      }
      return fail(err);
    }
    const uint32_t now = storage::now();
    writeFileRecord(manifest, name, out.id, out.etag, out.title, crc, size, now);
    applyResultEffects(manifest, name);
    saveManifest(manifest);
    storage::recordSynced({{name, words, now}});
    res.ok = true;
    res.title = "Conflict resolved";
    res.message = "Kept the XType version of \"" + name + "\" in Nextcloud.";
    res.uploaded = 1;
    return res;
  }

  if (action == ConflictAction::UseNextcloud) {
    if (!remoteExists) {
      if (localExists) {
        if (!storage::deleteNote(name)) return fail(storageError("delete \"" + name + "\""));
        res.removed.push_back(name);
        ++res.deleted;
      }
      manifest["files"].as<JsonObject>().remove(name.c_str());
      applyResultEffects(manifest, name);
      saveManifest(manifest);
      res.ok = true;
      res.title = "Conflict resolved";
      res.message = localExists ? "Deleted \"" + name + "\" from XType; Nextcloud no longer has it."
                                : "Both copies were gone; the conflict was cleared.";
      return res;
    }

    ui.status("Downloading the Nextcloud version...");
    RemoteFull full;
    bool exists = false;
    if (!fetchNoteFull(s, id, full, exists, err)) return fail(err);
    if (!exists) {
      if (localExists) {
        if (!storage::deleteNote(name)) return fail(storageError("delete \"" + name + "\""));
        res.removed.push_back(name);
        ++res.deleted;
      }
      manifest["files"].as<JsonObject>().remove(name.c_str());
      applyResultEffects(manifest, name);
      saveManifest(manifest);
      res.ok = true;
      res.title = "Conflict resolved";
      res.message = localExists ? "Deleted \"" + name + "\" from XType; Nextcloud no longer has it."
                                : "Both copies were gone; the conflict was cleared.";
      return res;
    }
    const std::string desired = sanitizedTitle(full.title);
    std::string target = desired;
    if (localExists) {
      if (sameName(desired, name)) {
        target = name;  // same name in other capitals: keep the card's spelling
      } else if (storage::noteExists(desired) || manifestReserves(manifest, desired, name)) {
        target = uniqueLocalName(manifest, full.title, "", name);
      }
    } else {
      target = uniqueLocalName(manifest, full.title, "", "");
    }
    const bool asMarkdown = localExists ? storage::noteIsMarkdown(name) : true;
    uint32_t crc = 0;
    uint32_t size = 0;
    uint32_t words = 0;
    if (!applyRemoteDownload(localExists ? name : target, localExists, asMarkdown, crc, size, words, err)) {
      return fail(err);
    }
    if (localExists && target != name) {
      if (!storage::renameNote(name, target)) return fail(storageError("rename \"" + name + "\""));
      manifest["files"].as<JsonObject>().remove(name.c_str());
      res.renamed.push_back({name, target});
    }
    writeFileRecord(manifest, target, full.id, full.etag, full.title, crc, size, storage::now());
    applyResultEffects(manifest, name);
    manifest["pendingDeletes"].as<JsonObject>().remove(target.c_str());
    if (manifest["deleted"].is<JsonObject>()) manifest["deleted"].as<JsonObject>().remove(target.c_str());
    saveManifest(manifest);
    res.ok = true;
    res.title = "Conflict resolved";
    res.downloaded = 1;
    res.message = localExists ? "Kept the Nextcloud version of \"" + name + "\"."
                              : "Restored \"" + target + "\" from Nextcloud.";
    return res;
  }

  // KeepBoth
  if (!localExists) {
    return fail({syncapi::FailureKind::Config, "Keep both isn't available",
                 "The local note is gone. Choose Use Nextcloud version to restore it, or Use XType version to delete "
                 "the Nextcloud copy."});
  }
  if (!remoteExists) {
    return fail({syncapi::FailureKind::Config, "Keep both isn't available",
                 "The Nextcloud copy is gone. Choose Use XType version to upload the local note, or Use Nextcloud "
                 "version to delete it locally."});
  }
  ui.status("Downloading the Nextcloud version...");
  RemoteFull full;
  bool exists = false;
  if (!fetchNoteFull(s, id, full, exists, err)) return fail(err);
  if (!exists) {
    return fail({syncapi::FailureKind::Config, "Keep both isn't available",
                 "The Nextcloud copy is gone. Sync again to see the note's current state."});
  }
  const std::string copyName = uniqueLocalName(manifest, full.title, " (Nextcloud)", name);
  uint32_t ccrc = 0;
  uint32_t csize = 0;
  uint32_t cwords = 0;
  if (!applyRemoteDownload(copyName, false, true, ccrc, csize, cwords, err)) return fail(err);

  uint32_t crc = 0;
  uint32_t size = 0;
  uint32_t words = 0;
  if (!fileChecksum(storage::notePath(name), crc, size, words)) {
    storage::deleteNote(copyName);
    return fail(storageError("read \"" + name + "\""));
  }
  ui.status("Uploading the XType version...");
  UploadOutcome out;
  UploadResult r = putLocalNote(s, name, true, id, full.etag, out, err);
  if (r != UploadResult::Ok) {
    storage::deleteNote(copyName);
    if (r == UploadResult::PreconditionFailed) {
      return fail({syncapi::FailureKind::Server, "Note changed again",
                   "Nextcloud changed this note while resolving it. Try once more."});
    }
    return fail(err);
  }
  const uint32_t now = storage::now();
  writeFileRecord(manifest, name, out.id, out.etag, out.title, crc, size, now);
  applyResultEffects(manifest, name);
  saveManifest(manifest);
  storage::recordSynced({{name, words, now}});
  res.ok = true;
  res.title = "Conflict resolved";
  res.message = "Kept both versions of \"" + name + "\". The Nextcloud copy is now \"" + copyName + "\" on XType.";
  res.uploaded = 1;
  return res;
}

}  // namespace nextcloud
