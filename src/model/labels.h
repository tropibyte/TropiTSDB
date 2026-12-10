// Labels, series identity and label matchers.
#pragma once

#include <cstdint>
#include <regex>
#include <string>
#include <utility>
#include <vector>

#include "core/json.h"

namespace ttsdb {

constexpr const char* kMetricName = "__name__";

// A sorted, duplicate-free set of label pairs. The metric name is the
// "__name__" label.
class Labels {
public:
    Labels() = default;
    Labels(std::initializer_list<std::pair<std::string, std::string>> pairs);
    explicit Labels(std::vector<std::pair<std::string, std::string>> pairs);

    const std::vector<std::pair<std::string, std::string>>& pairs() const { return pairs_; }
    bool empty() const { return pairs_.empty(); }
    size_t size() const { return pairs_.size(); }

    // Empty string when absent.
    const std::string& get(const std::string& name) const;
    bool has(const std::string& name) const;
    std::string metricName() const { return get(kMetricName); }

    Labels with(const std::string& name, const std::string& value) const;   // empty value removes
    Labels without(const std::vector<std::string>& names) const;
    Labels only(const std::vector<std::string>& names) const;
    Labels withoutName() const { return without({kMetricName}); }

    uint64_t hash() const;
    // Prometheus text form: name{a="1", b="2"}.
    std::string toString() const;
    core::Value toJson() const;
    static Labels fromJson(const core::Value& v);

    bool operator==(const Labels& o) const { return pairs_ == o.pairs_; }
    bool operator!=(const Labels& o) const { return pairs_ != o.pairs_; }
    bool operator<(const Labels& o) const { return pairs_ < o.pairs_; }

private:
    void normalize();
    std::vector<std::pair<std::string, std::string>> pairs_;
};

bool validLabelName(const std::string& name);
bool validMetricName(const std::string& name);

enum class MatchType { Equal, NotEqual, Regex, NotRegex };
const char* matchTypeString(MatchType t);

class Matcher {
public:
    Matcher(std::string name, std::string value, MatchType type);

    const std::string& name() const { return name_; }
    const std::string& value() const { return value_; }
    MatchType type() const { return type_; }
    // Matches a label value; a missing label has the value "".
    bool matches(const std::string& v) const;
    std::string toString() const;

private:
    std::string name_, value_;
    MatchType type_;
    std::regex re_;
};

// Prometheus string escapes for label values.
std::string escapeLabelValue(const std::string& v);

}  // namespace ttsdb
