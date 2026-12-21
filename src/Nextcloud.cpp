#include "Nextcloud.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <SDCardManager.h>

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
// Same largest note the app opens: 48 KB.
constexpr size_t kNoteCap = 48 * 1024;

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

struct Pending {
  std::string name;
  uint32_t crc = 0;
  uint32_t size = 0;
  uint32_t words = 0;
};

struct RemoteNote {
  uint32_t id = 0;
  std::string title;
};

struct UploadOutcome {
  uint32_t id = 0;
  std::string etag;
  std::string title;
};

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

std::string enc(const std::string& value) {
  return xcore::urlEncode(value);
}

ErrorInfo unexpectedReply() {
  return {syncapi::FailureKind::Network, "Unexpected reply from Nextcloud",
          "Nextcloud did not send the reply XType expected.\n\nCheck that the server address on the Share page is "
          "the base address of your Nextcloud (for example https://cloud.example.com) and that the Notes app is "
          "installed."};
}

ErrorInfo storageError(const std::string& what) {
  return {syncapi::FailureKind::Storage, "Could not read note",
          "Could not " + what + " on the SD card.\n\nCheck that the card is seated properly and has free space."};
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
                "The connection to Nextcloud cut out mid-transfer.\n\nTry syncing again: notes already uploaded were "
                "saved. If it keeps dropping, move closer to your router or switch networks."};
      case net::ErrorKind::Timeout:
        return {syncapi::FailureKind::Network, "Nextcloud timed out",
                connectedOn(s) + ", but Nextcloud took too long to respond.\n\nTry again in a moment, move closer to "
                                 "your router, or switch to a faster network under Wi-Fi."};
      case net::ErrorKind::LowMemory:
        return {syncapi::FailureKind::Storage, "Low memory during sync",
                "XType ran low on memory while opening a secure connection.\n\nTry sleeping and waking XType (hold "
                "Power, then wake) and syncing again from the Home screen."};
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
            "The server answered, but the Notes app was not found.\n\nInstall and enable the Notes app in Nextcloud, "
            "and check that the server address on the Share page is the base address of your Nextcloud (for example "
            "https://cloud.example.com)."};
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

void loadManifest(JsonDocument& manifest) {
  SdMan.recoverWrittenFile(storage::kNextcloudSyncPath);
  FsFile f = SdMan.open(storage::kNextcloudSyncPath, O_RDONLY);
  if (f) {
    if (deserializeJson(manifest, f)) manifest.clear();
    f.close();
  }
  if (!manifest["files"].is<JsonObject>()) manifest["files"].to<JsonObject>();
}

void clearManifestFiles(JsonDocument& manifest) {
  manifest["files"].to<JsonObject>();
  manifest.remove("deleted");  // titles whose card copy was deleted are no longer guarded
  manifest["lastSyncAt"] = 0;
}

void cleanupTemp() {
  SdMan.remove(kUploadTmp);
  SdMan.remove(kReplyTmp);
}

// Checksum, length and word count of a note file, in one pass.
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

// --- HTTP -------------------------------------------------------------------------

net::Response apiCall(Session& s, const char* method, const String& url, FsFile* upload, size_t uploadSize,
                      FsFile* saveTo) {
  net::SendOptions opt;
  opt.authorization = s.cfg.authorization.c_str();
  if (upload && uploadSize > 0) opt.contentType = kJson;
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

// --- Upload payload ---------------------------------------------------------------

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

// Writes the JSON body for creating or updating a note to kUploadTmp: the
// title, category and the note as Markdown. Rich Text notes are converted
// while writing; the result is streamed from the card, never held whole in RAM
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

// --- Notes API --------------------------------------------------------------------

bool fetchRemote(Session& s, std::vector<RemoteNote>& out, ErrorInfo& err) {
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
    const char* title = item["title"] | "";
    // The category query needs Notes API 1.1; check each note too, so an older
    // server that ignores it can never make us adopt a note from elsewhere.
    if (id != 0 && strcmp(category, s.cfg.category.c_str()) == 0) out.push_back({id, title});
  }
  return true;
}

bool isClaimed(JsonObject files, uint32_t id) {
  for (JsonPair kv : files) {
    if ((kv.value()["id"] | 0u) == id) return true;
  }
  return false;
}

// Creates (id == 0) or updates (id != 0) one note. On a 404 for an update,
// `gone` is set so the caller can create it fresh, as Google's sync does.
bool sendNote(Session& s, bool create, uint32_t id, UploadOutcome& outcome, bool& gone, ErrorInfo& err) {
  gone = false;
  FsFile payload = SdMan.open(kUploadTmp, O_RDONLY);
  if (!payload) {
    err = storageError("read the temporary upload file");
    return false;
  }
  const size_t payloadSize = static_cast<size_t>(payload.fileSize());
  SdMan.remove(kReplyTmp);
  FsFile reply = SdMan.open(kReplyTmp, O_WRONLY | O_CREAT | O_TRUNC);
  if (!reply) {
    payload.close();
    err = storageError("create a temporary reply file");
    return false;
  }
  String url = String(s.base.c_str()) + "/notes";
  if (!create) {
    url += "/";
    url += id;
  }
  const net::Response r = apiCall(s, create ? "POST" : "PUT", url, &payload, payloadSize, &reply);
  payload.close();
  reply.close();
  if (!r.ok()) {
    SdMan.remove(kReplyTmp);
    if (!create && r.status == 404) {
      gone = true;
      return false;
    }
    err = describe(s, r);
    return false;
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
    return false;
  }
  outcome.id = doc["id"] | 0u;
  outcome.etag = doc["etag"] | "";
  outcome.title = doc["title"] | "";
  if (outcome.id == 0) {
    err = unexpectedReply();
    return false;
  }
  return true;
}

bool uploadNote(Session& s, JsonDocument& manifest, const Pending& p, const std::vector<RemoteNote>& remote,
                ErrorInfo& err) {
  JsonObject files = manifest["files"].as<JsonObject>();
  uint32_t id = files[p.name.c_str()]["id"] | 0u;
  const bool wasDeleted = manifest["deleted"][p.name.c_str()] | false;
  if (id == 0 && !wasDeleted) {
    // No record (first sync, or the card's record was lost): adopt a note of
    // the same title already in the category rather than making a duplicate.
    // A note deleted on the card is not adopted again: its Nextcloud copy stays
    // untouched, and a new note of that name becomes a new Nextcloud note.
    for (const RemoteNote& r : remote) {
      if (strcasecmp(r.title.c_str(), p.name.c_str()) == 0 && !isClaimed(files, r.id)) {
        id = r.id;
        break;
      }
    }
  }

  UploadOutcome outcome;
  bool gone = false;
  const bool created = id == 0;
  bool ok = sendNote(s, created, id, outcome, gone, err);
  if (!ok && !created && gone) {
    net::closeConnections();
    ok = sendNote(s, true, 0, outcome, gone, err);
  }
  if (!ok) return false;

  JsonObject entry = files[p.name.c_str()].to<JsonObject>();  // also clears a pending rename
  entry["id"] = outcome.id;
  entry["etag"] = outcome.etag.c_str();
  entry["title"] = outcome.title.c_str();
  entry["crc"] = p.crc;
  entry["size"] = p.size;
  entry["at"] = storage::now();
  if (wasDeleted) manifest["deleted"].as<JsonObject>().remove(p.name.c_str());
  return true;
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
  JsonObject old = files[from.c_str()].as<JsonObject>();
  if (old.isNull()) return;  // never uploaded: nothing in Nextcloud to rename
  files[to.c_str()].set(old);
  files[to.c_str()]["rename"] = true;
  files.remove(from.c_str());
  saveManifest(manifest);
}

void noteDeleted(const std::string& name) {
  JsonDocument manifest;
  loadManifest(manifest);
  JsonObject files = manifest["files"].as<JsonObject>();
  if (files[name.c_str()].isNull()) return;  // never uploaded: nothing to leave alone
  files.remove(name.c_str());
  // Remember the title: a later note of the same name must not adopt and
  // overwrite the copy that was left in Nextcloud.
  JsonObject deleted = manifest["deleted"].is<JsonObject>() ? manifest["deleted"].as<JsonObject>()
                                                            : manifest["deleted"].to<JsonObject>();
  deleted[name.c_str()] = true;
  saveManifest(manifest);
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
    // A different account, server or category: the recorded note ids belong
    // somewhere else. Every note goes to the new place.
    clearManifestFiles(manifest);
    manifest["server"] = s.cfg.server.c_str();
    manifest["user"] = s.cfg.user.c_str();
    manifest["category"] = s.cfg.category.c_str();
    saveManifest(manifest);  // the old ids are gone even if this sync stops early
  }

  const std::vector<std::string> notes = storage::listNotes();
  JsonObject files = manifest["files"].as<JsonObject>();
  // Drop records of notes that no longer exist on the card.
  {
    std::vector<std::string> stale;
    for (JsonPair kv : files) {
      const std::string key = kv.key().c_str();
      bool present = false;
      for (const auto& n : notes) present = present || n == key;
      if (!present) stale.push_back(key);
    }
    for (const auto& key : stale) files.remove(key.c_str());
  }

  std::vector<Pending> pending;
  std::vector<storage::SyncRecord> synced;
  for (const auto& name : notes) {
    uint32_t crc = 0;
    uint32_t size = 0;
    uint32_t words = 0;
    if (!fileChecksum(storage::notePath(name), crc, size, words)) {
      ++res.failed;
      ErrorInfo err = storageError("read \"" + name + "\"");
      res.failureKind = err.kind;
      res.title = err.title;
      res.message = err.body;
      cleanupTemp();
      return res;
    }
    JsonObject entry = files[name.c_str()].as<JsonObject>();
    const bool same = !entry.isNull() && (entry["id"] | 0u) != 0u && (entry["crc"] | 0u) == crc &&
                      (entry["size"] | 0u) == size && !(entry["rename"] | false);
    if (same) {
      ++res.unchanged;
      if (entry["at"].isNull()) entry["at"] = storage::now();
      synced.push_back({name, words, entry["at"] | 0u});
    } else {
      pending.push_back({name, crc, size, words});
    }
  }

  // A note without a recorded server id may already exist in the category
  // (first sync after setup, or the sync record was lost). One metadata-only
  // listing lets it be adopted by title instead of uploaded twice.
  std::vector<RemoteNote> remote;
  bool needRemote = false;
  for (const Pending& p : pending) {
    if ((files[p.name.c_str()]["id"] | 0u) == 0u) needRemote = true;
  }
  if (needRemote && !pending.empty()) {
    ui.status("Looking for notes already in Nextcloud...");
    ErrorInfo err;
    if (!fetchRemote(s, remote, err)) {
      cleanupTemp();
      res.failureKind = err.kind;
      res.title = err.title;
      res.message = err.body;
      return res;
    }
  }

  bool cancelled = false;
  ErrorInfo err;
  for (size_t i = 0; i < pending.size(); ++i) {
    if (ui.cancelled()) {
      cancelled = true;
      break;
    }
    char line[160];
    snprintf(line, sizeof(line), "Uploading %u of %u: %s", static_cast<unsigned>(i + 1),
             static_cast<unsigned>(pending.size()), pending[i].name.c_str());
    ui.status(line);

    // Finish with the secure connection before converting the next note: a
    // Rich Text note is read into its buffer here, and the TLS session's memory
    // must not be sitting beside it.
    net::closeConnections();
    if (!buildPayload(pending[i].name, s.cfg, err)) {
      ++res.failed;
      break;
    }
    if (uploadNote(s, manifest, pending[i], remote, err)) {
      const uint32_t at = storage::now();
      manifest["files"][pending[i].name.c_str()]["at"] = at;
      synced.push_back({pending[i].name, pending[i].words, at});
      ++res.uploaded;
      saveManifest(manifest);  // resume from here if the sync is interrupted
      SdMan.remove(kUploadTmp);
    } else {
      ++res.failed;
      break;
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

  if (cancelled) {
    res.failureKind = syncapi::FailureKind::Cancelled;
    res.title = "Sync cancelled";
    res.message = "Sync cancelled. " + std::to_string(res.uploaded) +
                  (res.uploaded == 1 ? " note uploaded before stopping." : " notes uploaded before stopping.");
  } else if (res.failed > 0) {
    res.failureKind = err.kind == syncapi::FailureKind::None ? syncapi::FailureKind::Network : err.kind;
    res.title = err.title.empty() ? "Nextcloud" : err.title;
    if (res.uploaded > 0) {
      res.message = "Uploaded " + std::to_string(res.uploaded) + (res.uploaded == 1 ? " note" : " notes") +
                    " before stopping.\n\n" + err.body;
    } else {
      res.message = err.body;
    }
  } else if (res.uploaded == 0) {
    res.message = "Everything is already backed up (" + std::to_string(res.unchanged) +
                  (res.unchanged == 1 ? " note)." : " notes).");
  } else {
    res.message = "Uploaded " + std::to_string(res.uploaded) + (res.uploaded == 1 ? " note" : " notes") +
                  " to Nextcloud Notes";
    if (res.unchanged > 0) {
      res.message += "; " + std::to_string(res.unchanged) + (res.unchanged == 1 ? " was" : " were") +
                     " already up to date";
    }
    res.message += ".";
  }
  res.ok = ok;
  return res;
}

}  // namespace nextcloud
