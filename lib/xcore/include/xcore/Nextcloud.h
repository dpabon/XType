// Small pieces of the Nextcloud Notes connection that do not depend on the
// network stack: cleaning what the setup page sends, building the API address
// and Basic-auth header, and escaping note text into a JSON string.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace xcore::nc {

inline constexpr const char* kDefaultCategory = "XType";

// Cleans the server address typed on the setup page. Only https:// addresses
// are accepted; a trailing slash is dropped, a path (for a Nextcloud installed
// in a subfolder) is kept. Returns false for anything else.
bool normalizeServer(const std::string& raw, std::string* out);

// A Nextcloud user name: trimmed, 1..128 bytes, no colon or control characters.
bool cleanUser(const std::string& raw, std::string* out);

// A single Notes category: trimmed, 1..64 bytes, no slash or control
// characters. Empty means the default category ("XType").
bool cleanCategory(const std::string& raw, std::string* out);

// An app password: trimmed, 1..256 bytes, no control characters.
bool cleanPassword(const std::string& raw, std::string* out);

// The base of the Nextcloud Notes API v1 for a normalized server address.
std::string apiBase(const std::string& server);

// "Basic " followed by base64(user:password), the Authorization header value.
std::string basicAuth(const std::string& user, const std::string& password);

// Appends `len` bytes as the inside of a JSON string: quotes, backslashes and
// control characters escaped, UTF-8 left as it is.
void appendJsonEscaped(std::string& out, const char* data, size_t len);
// A complete JSON string, quotes included.
std::string jsonQuote(const std::string& value);

}  // namespace xcore::nc
