#include "ingest/ingest.h"

#include <cctype>
#include <cmath>
#include <limits>

#include "core/strings.h"

namespace ttsdb {

Precision parsePrecision(const std::string& s) {
    if (s.empty() || s == "ns" || s == "n") return Precision::Nanoseconds;
    if (s == "us" || s == "u") return Precision::Microseconds;
    if (s == "ms") return Precision::Milliseconds;
    if (s == "s") return Precision::Seconds;
    throw std::invalid_argument("unknown precision '" + s + "' (use ns, us, ms or s)");
}

std::string sanitizeName(const std::string& s, bool metric) {
    std::string out;
    for (char c : s) {
        bool ok = std::isalnum(static_cast<unsigned char>(c)) || c == '_' || (metric && c == ':');
        out.push_back(ok ? c : '_');
    }
    if (out.empty() || std::isdigit(static_cast<unsigned char>(out[0]))) out.insert(out.begin(), '_');
    return out;
}

namespace {

// Splits on `sep` outside of escapes (and outside quotes when quoted is set).
std::vector<std::string> splitEscaped(std::string_view s, char sep, bool quoted) {
    std::vector<std::string> out;
    std::string cur;
    bool inQuotes = false;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '\\' && i + 1 < s.size()) {
            cur.push_back(c);
            cur.push_back(s[++i]);
            continue;
        }
        if (quoted && c == '"') inQuotes = !inQuotes;
        if (c == sep && !inQuotes) {
            out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    out.push_back(cur);
    return out;
}

std::string unescape(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            char n = s[i + 1];
            if (n == ',' || n == ' ' || n == '=' || n == '\\' || n == '"') {
                out.push_back(n);
                ++i;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

// Splits a line into measurement+tags, fields and timestamp on unescaped,
// unquoted spaces.
std::vector<std::string> splitLine(std::string_view line) {
    std::vector<std::string> parts;
    std::string cur;
    bool inQuotes = false;
    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (c == '\\' && i + 1 < line.size()) {
            cur.push_back(c);
            cur.push_back(line[++i]);
            continue;
        }
        if (c == '"' && !parts.empty()) inQuotes = !inQuotes;
        if (c == ' ' && !inQuotes) {
            if (!cur.empty()) parts.push_back(cur);
            cur.clear();
            continue;
        }
        cur.push_back(c);
    }
    if (!cur.empty()) parts.push_back(cur);
    return parts;
}

int64_t toMillis(int64_t ts, Precision p) {
    switch (p) {
        case Precision::Nanoseconds: return ts / 1'000'000;
        case Precision::Microseconds: return ts / 1'000;
        case Precision::Milliseconds: return ts;
        case Precision::Seconds: return ts * 1000;
    }
    return ts;
}

bool parseFieldValue(const std::string& raw, double& out) {
    if (raw.empty()) return false;
    if (raw.front() == '"') return false;  // strings are not samples
    char last = raw.back();
    if (last == 'i' || last == 'u') {
        auto v = core::parseInt(raw.substr(0, raw.size() - 1));
        if (!v) throw std::invalid_argument("invalid integer '" + raw + "'");
        out = static_cast<double>(*v);
        return true;
    }
    if (raw == "t" || raw == "T" || raw == "true" || raw == "True" || raw == "TRUE") {
        out = 1;
        return true;
    }
    if (raw == "f" || raw == "F" || raw == "false" || raw == "False" || raw == "FALSE") {
        out = 0;
        return true;
    }
    auto v = core::parseDouble(raw);
    if (!v) throw std::invalid_argument("invalid number '" + raw + "'");
    out = *v;
    return true;
}

}  // namespace

ParsedBatch parseLineProtocol(std::string_view text, Precision precision, int64_t nowMs, bool strict) {
    ParsedBatch batch;
    size_t lineNo = 0;
    for (const std::string& rawLine : core::split(text, '\n')) {
        ++lineNo;
        std::string_view line = core::trim(rawLine);
        if (line.empty() || line.front() == '#') continue;
        try {
            std::vector<std::string> parts = splitLine(line);
            if (parts.size() < 2 || parts.size() > 3) throw std::invalid_argument("expected 'measurement[,tags] fields [timestamp]'");
            std::vector<std::string> head = splitEscaped(parts[0], ',', false);
            std::string measurement = unescape(head[0]);
            if (measurement.empty()) throw std::invalid_argument("missing measurement");
            std::vector<std::pair<std::string, std::string>> tags;
            for (size_t i = 1; i < head.size(); ++i) {
                std::vector<std::string> kv = splitEscaped(head[i], '=', false);
                if (kv.size() != 2 || kv[0].empty()) throw std::invalid_argument("invalid tag '" + head[i] + "'");
                tags.emplace_back(sanitizeName(unescape(kv[0]), false), unescape(kv[1]));
            }
            int64_t ts = nowMs;
            if (parts.size() == 3) {
                auto v = core::parseInt(parts[2]);
                if (!v) throw std::invalid_argument("invalid timestamp '" + parts[2] + "'");
                ts = toMillis(*v, precision);
            }
            for (const std::string& field : splitEscaped(parts[1], ',', true)) {
                size_t eq = std::string::npos;
                for (size_t i = 0; i < field.size(); ++i) {
                    if (field[i] == '\\') {
                        ++i;
                        continue;
                    }
                    if (field[i] == '=') {
                        eq = i;
                        break;
                    }
                }
                if (eq == std::string::npos || eq == 0) throw std::invalid_argument("invalid field '" + field + "'");
                std::string key = unescape(field.substr(0, eq));
                double value;
                if (!parseFieldValue(field.substr(eq + 1), value)) continue;
                std::string name = sanitizeName(key == "value" ? measurement : measurement + "_" + key, true);
                auto labels = tags;
                labels.emplace_back(kMetricName, name);
                batch.samples.emplace_back(Labels(std::move(labels)), Sample{ts, value});
            }
        } catch (const std::invalid_argument& e) {
            if (strict) throw ParseError(e.what(), lineNo);
            batch.errors.push_back("line " + std::to_string(lineNo) + ": " + e.what());
        }
    }
    return batch;
}

namespace {

double parsePromValue(const std::string& s) {
    if (s == "NaN") return std::numeric_limits<double>::quiet_NaN();
    if (s == "+Inf" || s == "Inf") return std::numeric_limits<double>::infinity();
    if (s == "-Inf") return -std::numeric_limits<double>::infinity();
    auto v = core::parseDouble(s);
    if (!v) throw std::invalid_argument("invalid value '" + s + "'");
    return *v;
}

}  // namespace

ParsedBatch parsePrometheusText(std::string_view text, int64_t defaultMs, bool strict) {
    ParsedBatch batch;
    size_t lineNo = 0;
    for (const std::string& rawLine : core::split(text, '\n')) {
        ++lineNo;
        std::string_view line = core::trim(rawLine);
        if (line.empty() || line.front() == '#') continue;
        try {
            size_t i = 0;
            while (i < line.size() && line[i] != '{' && line[i] != ' ' && line[i] != '\t') ++i;
            std::string name(line.substr(0, i));
            if (!validMetricName(name)) throw std::invalid_argument("invalid metric name '" + name + "'");
            std::vector<std::pair<std::string, std::string>> labels{{kMetricName, name}};
            if (i < line.size() && line[i] == '{') {
                ++i;
                for (;;) {
                    while (i < line.size() && (line[i] == ' ' || line[i] == ',')) ++i;
                    if (i < line.size() && line[i] == '}') {
                        ++i;
                        break;
                    }
                    size_t ns = i;
                    while (i < line.size() && line[i] != '=' && line[i] != ' ') ++i;
                    std::string lname(line.substr(ns, i - ns));
                    while (i < line.size() && line[i] == ' ') ++i;
                    if (i >= line.size() || line[i] != '=' || !validLabelName(lname))
                        throw std::invalid_argument("invalid label near '" + lname + "'");
                    ++i;
                    while (i < line.size() && line[i] == ' ') ++i;
                    if (i >= line.size() || line[i] != '"') throw std::invalid_argument("label value must be quoted");
                    ++i;
                    std::string value;
                    bool closed = false;
                    while (i < line.size()) {
                        char c = line[i++];
                        if (c == '\\' && i < line.size()) {
                            char e = line[i++];
                            value.push_back(e == 'n' ? '\n' : e);
                        } else if (c == '"') {
                            closed = true;
                            break;
                        } else {
                            value.push_back(c);
                        }
                    }
                    if (!closed) throw std::invalid_argument("unterminated label value");
                    labels.emplace_back(lname, value);
                }
            }
            std::vector<std::string> rest = core::split(core::trim(line.substr(i)), ' ', true);
            if (rest.empty() || rest.size() > 2) throw std::invalid_argument("expected a value and an optional timestamp");
            double v = parsePromValue(rest[0]);
            int64_t ts = defaultMs;
            if (rest.size() == 2) {
                auto t = core::parseInt(rest[1]);
                if (!t) throw std::invalid_argument("invalid timestamp '" + rest[1] + "'");
                ts = *t;
            }
            batch.samples.emplace_back(Labels(std::move(labels)), Sample{ts, v});
        } catch (const std::invalid_argument& e) {
            if (strict) throw ParseError(e.what(), lineNo);
            batch.errors.push_back("line " + std::to_string(lineNo) + ": " + e.what());
        }
    }
    return batch;
}

}  // namespace ttsdb
