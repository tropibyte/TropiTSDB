// Small string utilities shared across the code base.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ttsdb::core {

std::string_view trim(std::string_view s);
std::string toLower(std::string_view s);
std::string toUpper(std::string_view s);
bool startsWith(std::string_view s, std::string_view prefix);
bool endsWith(std::string_view s, std::string_view suffix);
bool iequals(std::string_view a, std::string_view b);

// Split on a single character. Empty fields are kept unless skipEmpty is set.
std::vector<std::string> split(std::string_view s, char sep, bool skipEmpty = false);
std::string join(const std::vector<std::string>& parts, std::string_view sep);
std::string replaceAll(std::string s, std::string_view from, std::string_view to);

std::optional<int64_t> parseInt(std::string_view s);
std::optional<double> parseDouble(std::string_view s);

// Percent-decoding for URLs. When plusIsSpace is set, '+' decodes to ' '
// (application/x-www-form-urlencoded).
std::string urlDecode(std::string_view s, bool plusIsSpace = true);
std::string urlEncode(std::string_view s);

std::string format(const char* fmt, ...)
#if defined(__MINGW32__)
    __attribute__((format(gnu_printf, 1, 2)))
#elif defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

// Stable 64-bit FNV-1a hash.
uint64_t fnv1a64(std::string_view s, uint64_t seed = 1469598103934665603ULL);

// Random hex identifier of the given length (not for secrets).
std::string randomId(size_t hexChars = 16);

}  // namespace ttsdb::core
