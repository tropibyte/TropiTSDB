// Write formats: InfluxDB line protocol and the Prometheus text exposition
// format.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chunk/chunk.h"
#include "model/labels.h"

namespace ttsdb {

class ParseError : public std::invalid_argument {
public:
    ParseError(const std::string& msg, size_t line) : std::invalid_argument("line " + std::to_string(line) + ": " + msg), line_(line) {}
    size_t line() const { return line_; }

private:
    size_t line_;
};

enum class Precision { Nanoseconds, Microseconds, Milliseconds, Seconds };
Precision parsePrecision(const std::string& s);  // "ns", "us", "ms", "s"

struct ParsedBatch {
    std::vector<std::pair<Labels, Sample>> samples;
    std::vector<std::string> errors;  // per-line problems that were skipped
};

// measurement[,tag=value...] field=value[,field=value...] [timestamp]
// Each numeric field becomes the metric "<measurement>_<field>" ("value"
// fields keep just the measurement). Integers end in 'i', unsigned in 'u',
// booleans are 1/0, strings are skipped. Lines without a timestamp use `now`.
ParsedBatch parseLineProtocol(std::string_view text, Precision precision, int64_t nowMs, bool strict = false);

// name{label="value",...} value [timestamp_ms]; # comments ignored.
ParsedBatch parsePrometheusText(std::string_view text, int64_t defaultMs, bool strict = false);

// Sanitizes an arbitrary string into a valid metric / label name.
std::string sanitizeName(const std::string& s, bool metric);

}  // namespace ttsdb
