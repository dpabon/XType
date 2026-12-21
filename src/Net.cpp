#include "Net.h"

#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_sntp.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509.h>
#include <time.h>

#include <algorithm>

// Mozilla root store compiled into the ESP-IDF mbedTLS component.
extern const uint8_t x509_crt_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t x509_crt_bundle_end[] asm("_binary_x509_crt_bundle_end");

namespace net {

namespace {

constexpr uint16_t kHttpTimeoutMs = 20000;
constexpr size_t kMinTlsAllocBytes = 24576;
constexpr time_t kPlausibleEpoch = 1700000000;  // Nov 2023: any real clock is later

NetworkClientSecure* g_client = nullptr;
HTTPClient* g_http = nullptr;
String g_lastHost;

String extractHost(const String& url) {
  int start = url.indexOf("://");
  start = start >= 0 ? start + 3 : 0;
  int end = url.length();
  for (int i = start; i < url.length(); ++i) {
    const char ch = url[i];
    if (ch == ':' || ch == '/' || ch == '?') {
      end = i;
      break;
    }
  }
  return url.substring(start, end);
}

bool ensureClient() {
  if (!g_client) {
    g_client = new NetworkClientSecure();
    // Never setInsecure(): OAuth tokens travel over this connection.
    g_client->setCACertBundle(x509_crt_bundle_start, static_cast<size_t>(x509_crt_bundle_end - x509_crt_bundle_start));
  }
  if (!g_http) {
    g_http = new HTTPClient();
    g_http->setReuse(true);
    g_http->setTimeout(kHttpTimeoutMs);
    g_http->setConnectTimeout(kHttpTimeoutMs);
  }
  return g_client && g_http;
}

bool beginRequest(const String& url, const String& authorization, const char* contentType, String& hostOut) {
  hostOut = extractHost(url);
  // Keep-alive sockets belong to one host: drop them when switching endpoints
  // (e.g. oauth2.googleapis.com -> www.googleapis.com).
  if (!g_lastHost.isEmpty() && g_lastHost != hostOut) closeConnections();
  if (!ensureClient()) return false;
  g_lastHost = hostOut;
  if (!g_http->begin(*g_client, url)) return false;
  if (authorization.length()) g_http->addHeader("Authorization", authorization);
  if (contentType && *contentType) g_http->addHeader("Content-Type", contentType);
  return true;
}

ErrorKind classifyTransportError(int status, int tlsErr, const String& host) {
  if (!connected()) return ErrorKind::WifiLost;
  if (status == HTTPC_ERROR_TOO_LESS_RAM || tlsErr == MBEDTLS_ERR_SSL_ALLOC_FAILED ||
      ESP.getMaxAllocHeap() < kMinTlsAllocBytes) {
    return ErrorKind::LowMemory;
  }
  if (status == HTTPC_ERROR_READ_TIMEOUT || tlsErr == MBEDTLS_ERR_SSL_TIMEOUT) return ErrorKind::Timeout;
  if (status == HTTPC_ERROR_SEND_HEADER_FAILED || status == HTTPC_ERROR_SEND_PAYLOAD_FAILED ||
      status == HTTPC_ERROR_NOT_CONNECTED || status == HTTPC_ERROR_CONNECTION_LOST ||
      tlsErr == MBEDTLS_ERR_NET_RECV_FAILED || tlsErr == MBEDTLS_ERR_NET_SEND_FAILED ||
      tlsErr == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
    return ErrorKind::ConnectionLost;
  }
  if (tlsErr == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED || tlsErr == MBEDTLS_ERR_SSL_INVALID_RECORD ||
      tlsErr == MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE) {
    return ErrorKind::TlsCert;
  }
  if (tlsErr < 0 && tlsErr != -1 && tlsErr != MBEDTLS_ERR_NET_CONNECT_FAILED) return ErrorKind::TlsHandshake;
  if (status == HTTPC_ERROR_CONNECTION_REFUSED || tlsErr == MBEDTLS_ERR_NET_CONNECT_FAILED) {
    IPAddress ip;
    if (!host.isEmpty() && !WiFi.hostByName(host.c_str(), ip)) return ErrorKind::DnsFailed;
    return ErrorKind::ConnectFailed;
  }
  return ErrorKind::Unknown;
}

Response finish(int status, const String& host) {
  Response r;
  r.status = status;
  if (status > 0) {
    r.body = g_http->getString();
    g_http->end();
    return r;
  }
  char tlsBuf[80] = {};
  if (g_client) r.tlsError = g_client->lastError(tlsBuf, sizeof(tlsBuf));
  g_http->end();
  r.error = classifyTransportError(status, r.tlsError, host);
  Serial.printf("[net] err=%d kind=%d tls=%d (%s) wifi=%d rssi=%d heap=%u/%u host=%s\n", status,
                static_cast<int>(r.error), r.tlsError, tlsBuf, static_cast<int>(WiFi.status()), WiFi.RSSI(),
                static_cast<unsigned>(ESP.getFreeHeap()), static_cast<unsigned>(ESP.getMaxAllocHeap()),
                host.c_str());
  closeConnections();
  return r;
}

// A Print/Stream endpoint for HTTPClient::writeToStream that appends to an
// open file on the card, one received block at a time.
class FileStream : public Stream {
 public:
  explicit FileStream(FsFile& file) : file_(file) {}
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}
  size_t write(uint8_t b) override { return file_.write(&b, 1) == 1 ? 1 : 0; }
  size_t write(const uint8_t* data, size_t len) override { return file_.write(data, len); }

 private:
  FsFile& file_;
};

// Like finish(), but the body is streamed into `file` (chunked replies
// decoded by HTTPClient) so a note's text never has to fit in RAM. The caller
// interprets the status; the body is in the file.
Response finishToFile(int status, const String& host, FsFile& file) {
  Response r;
  if (status <= 0) {
    r.status = status;
    return finish(status, host);
  }
  r.status = status;
  FileStream sink(file);
  const int n = g_http->writeToStream(&sink);
  if (n < 0) {
    char tlsBuf[80] = {};
    if (g_client) r.tlsError = g_client->lastError(tlsBuf, sizeof(tlsBuf));
    g_http->end();
    r.status = n;
    r.error = classifyTransportError(n, r.tlsError, host);
    Serial.printf("[net] stream err=%d kind=%d tls=%d (%s) wifi=%d rssi=%d heap=%u/%u host=%s\n", n,
                  static_cast<int>(r.error), r.tlsError, tlsBuf, static_cast<int>(WiFi.status()), WiFi.RSSI(),
                  static_cast<unsigned>(ESP.getFreeHeap()), static_cast<unsigned>(ESP.getMaxAllocHeap()),
                  host.c_str());
    closeConnections();
    return r;
  }
  g_http->end();
  return r;
}

Response beginFailureResponse() {
  const ErrorKind kind =
      !connected() ? ErrorKind::WifiLost
                   : (ESP.getMaxAllocHeap() < kMinTlsAllocBytes ? ErrorKind::LowMemory : ErrorKind::ConnectFailed);
  return Response{-1, String(), kind, 0};
}

bool shouldRetryTransport(const Response& r) {
  return r.status < 0 && r.error != ErrorKind::LowMemory && r.error != ErrorKind::WifiLost && connected();
}

}  // namespace

std::vector<Network> scan() {
  std::vector<Network> out;
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  const int n = WiFi.scanNetworks();
  for (int i = 0; i < n; ++i) {
    Network net;
    net.ssid = WiFi.SSID(i).c_str();
    net.rssi = WiFi.RSSI(i);
    net.open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
    if (net.ssid.empty()) continue;  // hidden networks cannot be picked from a list
    auto same = std::find_if(out.begin(), out.end(), [&](const Network& o) { return o.ssid == net.ssid; });
    if (same == out.end()) {
      out.push_back(std::move(net));
    } else if (net.rssi > same->rssi) {
      *same = std::move(net);
    }
  }
  WiFi.scanDelete();
  std::sort(out.begin(), out.end(), [](const Network& a, const Network& b) { return a.rssi > b.rssi; });
  return out;
}

namespace {
// Why the network last let go of the device (or refused it): for the log, to
// tell a password that is wrong from a signal that is weak.
volatile uint8_t g_lastDisconnectReason = 0;
volatile uint16_t g_disconnects = 0;
volatile bool g_accepted = false;  // the network took the password at least once
bool g_reasonHooked = false;
}  // namespace

ConnectResult connect(const std::string& ssid, const std::string& password, uint32_t timeoutMs, CancelFn cancel) {
  if (!g_reasonHooked) {
    g_reasonHooked = true;
    WiFi.onEvent(
        [](arduino_event_id_t, arduino_event_info_t info) {
          g_lastDisconnectReason = info.wifi_sta_disconnected.reason;
          g_disconnects = g_disconnects + 1;
        },
        ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t) { g_accepted = true; }, ARDUINO_EVENT_WIFI_STA_CONNECTED);
  }
  g_lastDisconnectReason = 0;
  g_disconnects = 0;
  g_accepted = false;
  WiFi.persistent(false);  // credentials live in our own NVS namespace
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);  // keep Wi-Fi awake during sync so TLS handshakes do not stall
  WiFi.setAutoReconnect(true);
  // Not yet: on a network of several access points under one name (a mesh, a
  // router and its extenders) the radio joins the first it hears, which can
  // be the far one. Joining the one heard best is two calls,
  //   WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  //   WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  // tried only on a device whose signal was too weak to join either way. They
  // go in once a device has been seen to join with them.
  WiFi.begin(ssid.c_str(), password.empty() ? nullptr : password.c_str());
  const uint32_t start = millis();
  ConnectResult failure = ConnectResult::Timeout;
  while (millis() - start < timeoutMs) {
    const wl_status_t st = WiFi.status();
    if (st == WL_CONNECTED) {
      Serial.printf("[wifi] joined in %u ms, signal %d dBm, after %u disconnects\n",
                    static_cast<unsigned>(millis() - start), static_cast<int>(WiFi.RSSI()),
                    static_cast<unsigned>(g_disconnects));
      return ConnectResult::Connected;
    }
    // Remember the most specific failure seen, but keep waiting: the driver
    // retries, and the first attempt after power-up often fails spuriously.
    if (st == WL_NO_SSID_AVAIL) failure = ConnectResult::NotFound;
    if (st == WL_CONNECT_FAILED) failure = ConnectResult::WrongPassword;
    if (cancel && cancel()) {
      off();
      return ConnectResult::Cancelled;
    }
    delay(100);
  }
  // Status 0 here means the network accepted the device (the password is
  // right) and then gave it no address: its signal and channel say whether the
  // link is too weak to carry that, or the router is not handing one out.
  wifi_ap_record_t ap = {};
  const bool associated = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
  Serial.printf("[wifi] could not join in %u ms: status %d, %u disconnects, last reason %u, associated=%d signal=%d dBm "
                "channel=%d\n",
                static_cast<unsigned>(millis() - start), static_cast<int>(WiFi.status()),
                static_cast<unsigned>(g_disconnects), static_cast<unsigned>(g_lastDisconnectReason), associated ? 1 : 0,
                associated ? static_cast<int>(ap.rssi) : 0, associated ? static_cast<int>(ap.primary) : 0);
  off();
  // A password the network accepted even once is not wrong: what failed after
  // that is the link (a weak signal breaks the sign-in exchange the same way).
  if (failure == ConnectResult::WrongPassword && g_accepted) failure = ConnectResult::Timeout;
  return failure;
}

bool connected() { return WiFi.status() == WL_CONNECTED; }

void off() {
  closeConnections();
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
}

bool syncClock(const char* tz, bool haveTrustedTime, uint32_t timeoutMs, CancelFn cancel, bool* fresh,
               bool* cancelled) {
  if (fresh) *fresh = false;
  if (cancelled) *cancelled = false;
  // Restart SNTP so retries send a fresh query right away instead of waiting on
  // any earlier backoff.
  if (esp_sntp_enabled()) esp_sntp_stop();
  configTzTime(tz, "time.google.com", "pool.ntp.org");
  // With a trusted time already (good enough for certificate checks) the
  // correction is given a moment to arrive but does not hold the sync up.
  const uint32_t limit = haveTrustedTime && timeoutMs > 2500 ? 2500 : timeoutMs;
  const uint32_t start = millis();
  while (millis() - start < limit) {
    if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
      if (fresh) *fresh = true;
      return true;
    }
    if (cancel && cancel()) {
      if (cancelled) *cancelled = true;
      return false;
    }
    delay(100);
  }
  return haveTrustedTime;
}

Response send(const char* method, const String& url, const SendOptions& opt) {
  Response r;
  for (int attempt = 0; attempt < 2; ++attempt) {
    String host;
    if (!beginRequest(url, opt.authorization, opt.contentType, host)) {
      closeConnections();
      r = beginFailureResponse();
    } else {
      for (size_t h = 0; h < opt.headerCount && opt.headers; ++h) {
        if (opt.headers[h].name && opt.headers[h].value) g_http->addHeader(opt.headers[h].name, opt.headers[h].value);
      }
      int status = 0;
      if (opt.body) {
        // HTTPClient takes a mutable pointer but does not modify the payload.
        status = g_http->sendRequest(method, reinterpret_cast<uint8_t*>(const_cast<char*>(opt.body->c_str())),
                                     opt.body->length());
      } else if (opt.upload && opt.uploadSize > 0) {
        status = g_http->sendRequest(method, opt.upload, opt.uploadSize);
      } else {
        status = g_http->sendRequest(method, static_cast<uint8_t*>(nullptr), 0);
      }
      if (opt.saveTo && status > 0) {
        // Stream every HTTP reply (including errors such as 412, whose body
        // repeats the note) so no reply is ever collected whole in RAM.
        r = finishToFile(status, host, *opt.saveTo);
      } else {
        r = finish(status, host);
      }
    }
    // A response written to a file is retried by its caller with a fresh file
    // (and only where retrying cannot create a note twice).
    if (attempt == 0 && opt.retry && !opt.saveTo && shouldRetryTransport(r)) {
      closeConnections();
      delay(350);
      if (connected()) {
        if (opt.upload && opt.uploadSize > 0 && !opt.upload->seekSet(0)) break;
        continue;
      }
    }
    break;
  }
  return r;
}

Response request(const char* method, const String& url, const String& bearer, const char* contentType,
                 const String& body) {
  SendOptions opt;
  if (bearer.length()) opt.authorization = "Bearer " + bearer;
  opt.contentType = contentType;
  opt.body = &body;
  return send(method, url, opt);
}

Response upload(const char* method, const String& url, const String& bearer, const char* contentType, FsFile& file,
                size_t size) {
  SendOptions opt;
  if (bearer.length()) opt.authorization = "Bearer " + bearer;
  opt.contentType = contentType;
  opt.upload = &file;
  opt.uploadSize = size;
  return send(method, url, opt);
}

void closeConnections() {
  if (g_http) g_http->end();
  if (g_client) g_client->stop();
  delete g_http;
  delete g_client;
  g_http = nullptr;
  g_client = nullptr;
  g_lastHost = "";
}

}  // namespace net
