// INI-style configuration: "key = value" lines, "[section]" headers and
// '#' or ';' comments. Keys inside a section are stored as "section.key".
// Command-line overrides use the same "section.key=value" form.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace ttsdb::core {

class Config {
public:
    bool loadFile(const std::string& path, std::string* error = nullptr);
    void loadString(std::string_view text);
    // Applies "--section.key=value" style arguments; returns the arguments it
    // did not recognise.
    std::vector<std::string> applyArgs(int argc, char** argv);

    void set(const std::string& key, std::string value) { values_[key] = std::move(value); }
    bool has(const std::string& key) const { return values_.count(key) != 0; }
    std::string getString(const std::string& key, const std::string& def = {}) const;
    int64_t getInt(const std::string& key, int64_t def = 0) const;
    double getDouble(const std::string& key, double def = 0) const;
    bool getBool(const std::string& key, bool def = false) const;
    // Durations like "500ms", "30s", "5m", "2h", "7d"; returns milliseconds.
    int64_t getDurationMs(const std::string& key, int64_t defMs) const;

    const std::map<std::string, std::string>& values() const { return values_; }

private:
    std::map<std::string, std::string> values_;
};

// Parses "1h30m", "250ms", "7d", "2w"; returns -1 when invalid.
int64_t parseDurationMs(std::string_view text);

}  // namespace ttsdb::core
