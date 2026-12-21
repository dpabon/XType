#include "xcore/Nextcloud.h"

#include <cctype>

namespace xcore::nc {

namespace {

std::string trim(const std::string& raw) {
  size_t first = 0;
  size_t last = raw.size();
  while (first < last && (raw[first] == ' ' || raw[first] == '\t' || raw[first] == '\r' || raw[first] == '\n')) {
    ++first;
  }
  while (last > first &&
         (raw[last - 1] == ' ' || raw[last - 1] == '\t' || raw[last - 1] == '\r' || raw[last - 1] == '\n')) {
    --last;
  }
  return raw.substr(first, last - first);
}

bool startsWithHttps(const std::string& s) {
  if (s.size() < 8) return false;
  static const char kPrefix[] = "https://";
  for (size_t i = 0; i < 8; ++i) {
    if (std::tolower(static_cast<unsigned char>(s[i])) != kPrefix[i]) return false;
  }
  return true;
}

bool control(unsigned char c) { return c < 0x20 || c == 0x7f; }

}  // namespace

bool normalizeServer(const std::string& raw, std::string* out) {
  std::string s = trim(raw);
  if (!startsWithHttps(s)) return false;
  std::string rest = s.substr(8);
  while (!rest.empty() && rest.back() == '/') rest.pop_back();
  if (rest.empty() || rest.size() + 8 > 200) return false;
  if (rest.front() == '/') return false;
  bool inPath = false;
  for (const unsigned char ch : rest) {
    if (ch <= 0x20 || ch >= 0x7f) return false;
    if (ch == '?' || ch == '#' || ch == '\\') return false;
    if (ch == '/') {
      inPath = true;
    } else if (ch == '@' && !inPath) {
      return false;  // do not take credentials in the address
    }
  }
  *out = "https://" + rest;
  return true;
}

bool cleanUser(const std::string& raw, std::string* out) {
  const std::string s = trim(raw);
  if (s.empty() || s.size() > 128) return false;
  for (const unsigned char ch : s) {
    if (ch == ':' || control(ch)) return false;
  }
  *out = s;
  return true;
}

bool cleanCategory(const std::string& raw, std::string* out) {
  std::string s = trim(raw);
  if (s.empty()) s = kDefaultCategory;
  if (s.size() > 64 || s == "." || s == "..") return false;
  for (const unsigned char ch : s) {
    if (ch == '/' || ch == '\\' || control(ch)) return false;
  }
  *out = s;
  return true;
}

bool cleanPassword(const std::string& raw, std::string* out) {
  const std::string s = trim(raw);
  if (s.empty() || s.size() > 256) return false;
  for (const unsigned char ch : s) {
    if (control(ch)) return false;
  }
  *out = s;
  return true;
}

std::string apiBase(const std::string& server) { return server + "/index.php/apps/notes/api/v1"; }

std::string basicAuth(const std::string& user, const std::string& password) {
  static const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const std::string in = user + ":" + password;
  std::string out = "Basic ";
  out.reserve(out.size() + ((in.size() + 2) / 3) * 4);
  size_t i = 0;
  while (i < in.size()) {
    const uint32_t a = static_cast<unsigned char>(in[i++]);
    const bool haveB = i < in.size();
    const uint32_t b = haveB ? static_cast<unsigned char>(in[i++]) : 0;
    const bool haveC = i < in.size();
    const uint32_t c = haveC ? static_cast<unsigned char>(in[i++]) : 0;
    const uint32_t v = (a << 16) | (b << 8) | c;
    out += kAlphabet[(v >> 18) & 0x3f];
    out += kAlphabet[(v >> 12) & 0x3f];
    out += haveB ? kAlphabet[(v >> 6) & 0x3f] : '=';
    out += haveC ? kAlphabet[v & 0x3f] : '=';
  }
  return out;
}

void appendJsonEscaped(std::string& out, const char* data, size_t len) {
  static const char kHex[] = "0123456789abcdef";
  for (size_t i = 0; i < len; ++i) {
    const unsigned char ch = static_cast<unsigned char>(data[i]);
    switch (ch) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (ch < 0x20) {
          out += "\\u00";
          out += kHex[(ch >> 4) & 0xf];
          out += kHex[ch & 0xf];
        } else {
          out += static_cast<char>(ch);
        }
        break;
    }
  }
}

std::string jsonQuote(const std::string& value) {
  std::string out = "\"";
  appendJsonEscaped(out, value.data(), value.size());
  out += '"';
  return out;
}

}  // namespace xcore::nc
