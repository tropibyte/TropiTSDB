#include "core/config.h"

#include <cctype>
#include <fstream>
#include <sstream>

#include "core/strings.h"

namespace ttsdb::core {

bool Config::loadFile(const std::string& path, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open " + path;
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    loadString(ss.str());
    return true;
}

void Config::loadString(std::string_view text) {
    std::string section;
    for (const std::string& rawLine : split(text, '\n')) {
        std::string_view line = trim(rawLine);
        if (line.empty() || line.front() == '#' || line.front() == ';') continue;
        if (line.front() == '[' && line.back() == ']') {
            section = std::string(trim(line.substr(1, line.size() - 2)));
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        std::string key(trim(line.substr(0, eq)));
        std::string value(trim(line.substr(eq + 1)));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
            value = value.substr(1, value.size() - 2);
        values_[section.empty() ? key : section + "." + key] = value;
    }
}

std::vector<std::string> Config::applyArgs(int argc, char** argv) {
    std::vector<std::string> rest;
    for (int i = 1; i < argc; ++i) {
        std::string_view a = argv[i];
        if (startsWith(a, "--") && a.find('=') != std::string_view::npos) {
            size_t eq = a.find('=');
            values_[std::string(a.substr(2, eq - 2))] = std::string(a.substr(eq + 1));
        } else {
            rest.emplace_back(a);
        }
    }
    return rest;
}

std::string Config::getString(const std::string& key, const std::string& def) const {
    auto it = values_.find(key);
    return it == values_.end() ? def : it->second;
}

int64_t Config::getInt(const std::string& key, int64_t def) const {
    auto it = values_.find(key);
    if (it == values_.end()) return def;
    auto v = parseInt(it->second);
    return v ? *v : def;
}

double Config::getDouble(const std::string& key, double def) const {
    auto it = values_.find(key);
    if (it == values_.end()) return def;
    auto v = parseDouble(it->second);
    return v ? *v : def;
}

bool Config::getBool(const std::string& key, bool def) const {
    auto it = values_.find(key);
    if (it == values_.end()) return def;
    std::string v = toLower(it->second);
    if (v == "1" || v == "true" || v == "yes" || v == "on") return true;
    if (v == "0" || v == "false" || v == "no" || v == "off") return false;
    return def;
}

int64_t Config::getDurationMs(const std::string& key, int64_t defMs) const {
    auto it = values_.find(key);
    if (it == values_.end()) return defMs;
    int64_t v = parseDurationMs(it->second);
    return v < 0 ? defMs : v;
}

int64_t parseDurationMs(std::string_view text) {
    text = trim(text);
    if (text.empty()) return -1;
    int64_t total = 0;
    size_t i = 0;
    while (i < text.size()) {
        if (!std::isdigit(static_cast<unsigned char>(text[i]))) return -1;
        int64_t n = 0;
        while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) {
            n = n * 10 + (text[i] - '0');
            ++i;
        }
        size_t u = i;
        while (i < text.size() && std::isalpha(static_cast<unsigned char>(text[i]))) ++i;
        std::string_view unit = text.substr(u, i - u);
        int64_t mult;
        if (unit == "ms") mult = 1;
        else if (unit == "s") mult = 1000;
        else if (unit == "m") mult = 60'000;
        else if (unit == "h") mult = 3'600'000;
        else if (unit == "d") mult = 86'400'000;
        else if (unit == "w") mult = 7 * 86'400'000LL;
        else if (unit == "y") mult = 365 * 86'400'000LL;
        else return -1;
        total += n * mult;
    }
    return total;
}

}  // namespace ttsdb::core
