#include "model/labels.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>

#include "core/strings.h"

namespace ttsdb {

Labels::Labels(std::initializer_list<std::pair<std::string, std::string>> pairs) : pairs_(pairs) { normalize(); }

Labels::Labels(std::vector<std::pair<std::string, std::string>> pairs) : pairs_(std::move(pairs)) { normalize(); }

void Labels::normalize() {
    pairs_.erase(std::remove_if(pairs_.begin(), pairs_.end(), [](const auto& p) { return p.second.empty(); }),
                 pairs_.end());
    std::stable_sort(pairs_.begin(), pairs_.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    // Last duplicate wins.
    std::vector<std::pair<std::string, std::string>> out;
    for (auto& p : pairs_) {
        if (!out.empty() && out.back().first == p.first) out.back().second = std::move(p.second);
        else out.push_back(std::move(p));
    }
    pairs_.swap(out);
}

const std::string& Labels::get(const std::string& name) const {
    static const std::string empty;
    auto it = std::lower_bound(pairs_.begin(), pairs_.end(), name,
                               [](const auto& p, const std::string& n) { return p.first < n; });
    return it != pairs_.end() && it->first == name ? it->second : empty;
}

bool Labels::has(const std::string& name) const { return !get(name).empty(); }

Labels Labels::with(const std::string& name, const std::string& value) const {
    auto copy = pairs_;
    copy.emplace_back(name, value);
    if (value.empty()) copy.erase(std::remove_if(copy.begin(), copy.end(), [&](const auto& p) { return p.first == name; }), copy.end());
    return Labels(std::move(copy));
}

Labels Labels::without(const std::vector<std::string>& names) const {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& p : pairs_)
        if (std::find(names.begin(), names.end(), p.first) == names.end()) out.push_back(p);
    Labels l;
    l.pairs_ = std::move(out);
    return l;
}

Labels Labels::only(const std::vector<std::string>& names) const {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& p : pairs_)
        if (std::find(names.begin(), names.end(), p.first) != names.end()) out.push_back(p);
    Labels l;
    l.pairs_ = std::move(out);
    return l;
}

uint64_t Labels::hash() const {
    uint64_t h = 1469598103934665603ULL;
    for (const auto& [n, v] : pairs_) {
        h = core::fnv1a64(n, h);
        h = core::fnv1a64(std::string_view("\xff", 1), h);
        h = core::fnv1a64(v, h);
        h = core::fnv1a64(std::string_view("\xfe", 1), h);
    }
    return h;
}

std::string escapeLabelValue(const std::string& v) {
    std::string out;
    for (char c : v) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else out.push_back(c);
    }
    return out;
}

std::string Labels::toString() const {
    std::string name = metricName();
    std::string out = name + "{";
    bool first = true;
    for (const auto& [n, v] : pairs_) {
        if (n == kMetricName) continue;
        if (!first) out += ", ";
        first = false;
        out += n + "=\"" + escapeLabelValue(v) + "\"";
    }
    out += "}";
    if (!name.empty() && first) return name;
    return out;
}

core::Value Labels::toJson() const {
    core::Value v = core::Value::object();
    for (const auto& [n, val] : pairs_) v.set(n, val);
    return v;
}

Labels Labels::fromJson(const core::Value& v) {
    std::vector<std::pair<std::string, std::string>> pairs;
    for (const auto& [n, val] : v.asObject()) pairs.emplace_back(n, val.asString());
    return Labels(std::move(pairs));
}

bool validLabelName(const std::string& name) {
    if (name.empty() || std::isdigit(static_cast<unsigned char>(name[0]))) return false;
    for (char c : name)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) return false;
    return true;
}

bool validMetricName(const std::string& name) {
    if (name.empty() || std::isdigit(static_cast<unsigned char>(name[0]))) return false;
    for (char c : name)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == ':')) return false;
    return true;
}

const char* matchTypeString(MatchType t) {
    switch (t) {
        case MatchType::Equal: return "=";
        case MatchType::NotEqual: return "!=";
        case MatchType::Regex: return "=~";
        case MatchType::NotRegex: return "!~";
    }
    return "=";
}

Matcher::Matcher(std::string name, std::string value, MatchType type)
    : name_(std::move(name)), value_(std::move(value)), type_(type) {
    if (type_ == MatchType::Regex || type_ == MatchType::NotRegex) {
        try {
            re_ = std::regex(value_, std::regex::ECMAScript | std::regex::optimize);
        } catch (const std::regex_error& e) {
            throw std::invalid_argument("invalid regular expression '" + value_ + "': " + e.what());
        }
    }
}

bool Matcher::matches(const std::string& v) const {
    switch (type_) {
        case MatchType::Equal: return v == value_;
        case MatchType::NotEqual: return v != value_;
        case MatchType::Regex: return std::regex_search(v, re_);
        case MatchType::NotRegex: return !std::regex_search(v, re_);
    }
    return false;
}

std::string Matcher::toString() const { return name_ + matchTypeString(type_) + "\"" + escapeLabelValue(value_) + "\""; }

}  // namespace ttsdb
