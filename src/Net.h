// Wi-Fi and HTTPS helpers.
#pragma once
#include <Arduino.h>
#include <SdFat.h>

#include <string>
#include <vector>

namespace net {

struct Network {
  std::string ssid;
  int rssi = 0;
  bool open = false;
};

// Scans for networks (blocks for a few seconds). Strongest first, one entry per name.
std::vector<Network> scan();

// Called between waits so the caller can abort; return true to cancel.
using CancelFn = bool (*)();

enum class ConnectResult { Connected, WrongPassword, NotFound, Timeout, Cancelled };
ConnectResult connect(const std::string& ssid, const std::string& password, uint32_t timeoutMs, CancelFn cancel);
bool connected();
// Turns the radio off.
void off();

// Sets the clock from NTP (tz is a POSIX time-zone string); TLS certificate
// checks need the real date. Returns false if no time arrived and none was
// trusted before; *fresh reports whether a network time actually arrived, and
// *cancelled (if given) whether the caller's cancel check stopped it.
bool syncClock(const char* tz, bool haveTrustedTime, uint32_t timeoutMs, CancelFn cancel, bool* fresh = nullptr,
               bool* cancelled = nullptr);

enum class ErrorKind {
  None,
  WifiLost,        // Wi-Fi dropped mid-request
  DnsFailed,       // Could not resolve hostname (no internet / DNS / captive portal)
  TlsCert,         // Certificate/clock mismatch or captive portal intercepting HTTPS
  TlsHandshake,    // TLS handshake error
  ConnectFailed,   // TCP connect failed (no internet, blocked, or unreachable)
  ConnectionLost,  // Connection dropped mid-transfer (weak signal / dropped socket)
  Timeout,         // Read/server timeout
  LowMemory,       // Insufficient heap for TLS/HTTP
  Unknown,         // Other transport error
};

struct Response {
  int status = 0;  // HTTP status, or a negative HTTPClient error code
  String body;
  ErrorKind error = ErrorKind::None;
  int tlsError = 0;  // mbedTLS error code when available (negative)
  bool ok() const { return status >= 200 && status < 300; }
};

// HTTPS request with server certificates verified against the built-in root
// store. `bearer` (may be empty) is sent as an Authorization header.
Response request(const char* method, const String& url, const String& bearer, const char* contentType,
                 const String& body);
// Same, with the body streamed from an open file (`size` bytes from its current position).
Response upload(const char* method, const String& url, const String& bearer, const char* contentType, FsFile& file,
                size_t size);

// A call with an Authorization header of the caller's choosing (for example
// Basic auth), an optional body held in RAM or streamed from a file, and the
// response streamed into an open file instead of collected in RAM. Used for
// Nextcloud, whose create/update/conflict replies repeat the whole note.
struct Header {
  const char* name;
  const char* value;
};
struct SendOptions {
  String authorization;        // full header value; empty sends no Authorization header
  const char* contentType = nullptr;
  const Header* headers = nullptr;  // extra request headers (for example If-Match)
  size_t headerCount = 0;
  const String* body = nullptr;  // RAM body; when null, `upload` or no body is used
  FsFile* upload = nullptr;      // body streamed from a file
  size_t uploadSize = 0;
  FsFile* saveTo = nullptr;      // any HTTP response body is written here (from the current position)
  bool retry = true;             // one retry on a transport error (not with saveTo)
};
Response send(const char* method, const String& url, const SendOptions& opt);
// Drops the kept-alive connection.
void closeConnections();

}  // namespace net
