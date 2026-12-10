#include "core/json.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace ttsdb::core {

namespace {

class Parser {
public:
    Parser(std::string_view text, int maxDepth) : s_(text), maxDepth_(maxDepth) {}

    Value parseDocument() {
        skipWs();
        Value v = parseValue(0);
        skipWs();
        if (pos_ != s_.size()) fail("trailing characters");
        return v;
    }

private:
    [[noreturn]] void fail(const std::string& msg) const { throw JsonError(msg, pos_); }

    void skipWs() {
        while (pos_ < s_.size()) {
            char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ++pos_;
            else break;
        }
    }

    bool consume(char c) {
        if (pos_ < s_.size() && s_[pos_] == c) { ++pos_; return true; }
        return false;
    }

    void expectWord(std::string_view w) {
        if (s_.substr(pos_, w.size()) != w) fail("invalid literal");
        pos_ += w.size();
    }

    Value parseValue(int depth) {
        if (depth > maxDepth_) fail("nesting too deep");
        if (pos_ >= s_.size()) fail("unexpected end of input");
        char c = s_[pos_];
        switch (c) {
            case '{': return parseObject(depth + 1);
            case '[': return parseArray(depth + 1);
            case '"': return Value(parseString());
            case 't': expectWord("true"); return Value(true);
            case 'f': expectWord("false"); return Value(false);
            case 'n': expectWord("null"); return Value();
            default:
                if (c == '-' || (c >= '0' && c <= '9')) return parseNumber();
                fail(std::string("unexpected character '") + c + "'");
        }
    }

    Value parseObject(int depth) {
        ++pos_;  // {
        Value obj = Value::object();
        skipWs();
        if (consume('}')) return obj;
        for (;;) {
            skipWs();
            if (pos_ >= s_.size() || s_[pos_] != '"') fail("expected string key");
            std::string key = parseString();
            skipWs();
            if (!consume(':')) fail("expected ':'");
            skipWs();
            Value v = parseValue(depth);
            obj.set(key, std::move(v));
            skipWs();
            if (consume(',')) continue;
            if (consume('}')) return obj;
            fail("expected ',' or '}'");
        }
    }

    Value parseArray(int depth) {
        ++pos_;  // [
        Value arr = Value::array();
        skipWs();
        if (consume(']')) return arr;
        for (;;) {
            skipWs();
            arr.push(parseValue(depth));
            skipWs();
            if (consume(',')) continue;
            if (consume(']')) return arr;
            fail("expected ',' or ']'");
        }
    }

    static void appendUtf8(std::string& out, uint32_t cp) {
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    uint32_t parseHex4() {
        if (pos_ + 4 > s_.size()) fail("truncated \\u escape");
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s_[pos_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
            else fail("invalid hex digit");
        }
        return v;
    }

    std::string parseString() {
        ++pos_;  // opening quote
        std::string out;
        while (pos_ < s_.size()) {
            char c = s_[pos_++];
            if (c == '"') return out;
            if (static_cast<unsigned char>(c) < 0x20) fail("control character in string");
            if (c != '\\') { out.push_back(c); continue; }
            if (pos_ >= s_.size()) break;
            char e = s_[pos_++];
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = parseHex4();
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (pos_ + 2 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            uint32_t lo = parseHex4();
                            if (lo < 0xDC00 || lo > 0xDFFF) fail("invalid surrogate pair");
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        } else {
                            fail("lone high surrogate");
                        }
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        fail("lone low surrogate");
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default: fail("invalid escape");
            }
        }
        fail("unterminated string");
    }

    Value parseNumber() {
        size_t start = pos_;
        bool isInt = true;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size()) fail("invalid number");
        if (s_[pos_] == '0') {
            ++pos_;
        } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        } else {
            fail("invalid number");
        }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            isInt = false;
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') fail("invalid fraction");
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            isInt = false;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') fail("invalid exponent");
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        std::string_view tok = s_.substr(start, pos_ - start);
        if (isInt) {
            long long v = 0;
            auto res = std::from_chars(tok.data(), tok.data() + tok.size(), v);
            if (res.ec == std::errc()) return Value(v);
        }
        std::string tmp(tok);
        return Value(std::strtod(tmp.c_str(), nullptr));
    }

    std::string_view s_;
    size_t pos_ = 0;
    int maxDepth_;
};

void appendNumber(std::string& out, double d) {
    if (!std::isfinite(d)) { out += "null"; return; }
    if (d == std::floor(d) && std::fabs(d) < 1e15) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%.0f", d);
        out += buf;
        return;
    }
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.17g", d);
    // Prefer the shortest representation that round-trips.
    for (int prec = 6; prec <= 17; ++prec) {
        char shortBuf[40];
        std::snprintf(shortBuf, sizeof shortBuf, "%.*g", prec, d);
        if (std::strtod(shortBuf, nullptr) == d) { out += shortBuf; return; }
    }
    out += buf;
}

void newline(std::string& out, int indent, int level) {
    if (indent < 0) return;
    out.push_back('\n');
    out.append(static_cast<size_t>(indent * level), ' ');
}

}  // namespace

std::string jsonEscape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
                    out += buf;
                } else {
                    out.push_back(c);
                }
        }
    }
    return out;
}

Value Value::parse(std::string_view text, int maxDepth) { return Parser(text, maxDepth).parseDocument(); }

std::string Value::dump(int indent) const {
    std::string out;
    dumpTo(out, indent, 0);
    return out;
}

void Value::dumpTo(std::string& out, int indent, int level) const {
    switch (type_) {
        case Type::Null: out += "null"; break;
        case Type::Bool: out += bool_ ? "true" : "false"; break;
        case Type::Number:
            if (isInt_) out += std::to_string(int_);
            else appendNumber(out, num_);
            break;
        case Type::String:
            out.push_back('"');
            out += jsonEscape(str_);
            out.push_back('"');
            break;
        case Type::Array: {
            out.push_back('[');
            for (size_t i = 0; i < arr_.size(); ++i) {
                if (i) out.push_back(',');
                newline(out, indent, level + 1);
                arr_[i].dumpTo(out, indent, level + 1);
            }
            if (!arr_.empty()) newline(out, indent, level);
            out.push_back(']');
            break;
        }
        case Type::Object: {
            out.push_back('{');
            for (size_t i = 0; i < obj_.size(); ++i) {
                if (i) out.push_back(',');
                newline(out, indent, level + 1);
                out.push_back('"');
                out += jsonEscape(obj_[i].first);
                out += indent >= 0 ? "\": " : "\":";
                obj_[i].second.dumpTo(out, indent, level + 1);
            }
            if (!obj_.empty()) newline(out, indent, level);
            out.push_back('}');
            break;
        }
    }
}

bool Value::asBool() const {
    if (type_ != Type::Bool) throw JsonError("value is not a boolean", 0);
    return bool_;
}

double Value::asNumber() const {
    if (type_ != Type::Number) throw JsonError("value is not a number", 0);
    return isInt_ ? static_cast<double>(int_) : num_;
}

int64_t Value::asInt() const {
    if (type_ != Type::Number) throw JsonError("value is not a number", 0);
    if (isInt_) return int_;
    if (num_ != std::floor(num_) || std::fabs(num_) > 9.007199254740992e15)
        throw JsonError("value is not an integer", 0);
    return static_cast<int64_t>(num_);
}

const std::string& Value::asString() const {
    if (type_ != Type::String) throw JsonError("value is not a string", 0);
    return str_;
}

const Value::Array& Value::asArray() const {
    if (type_ != Type::Array) throw JsonError("value is not an array", 0);
    return arr_;
}

Value::Array& Value::asArray() {
    if (type_ != Type::Array) throw JsonError("value is not an array", 0);
    return arr_;
}

const Value::Object& Value::asObject() const {
    if (type_ != Type::Object) throw JsonError("value is not an object", 0);
    return obj_;
}

Value::Object& Value::asObject() {
    if (type_ != Type::Object) throw JsonError("value is not an object", 0);
    return obj_;
}

const Value* Value::find(std::string_view key) const {
    if (type_ != Type::Object) return nullptr;
    for (const auto& m : obj_)
        if (m.first == key) return &m.second;
    return nullptr;
}

Value* Value::find(std::string_view key) {
    if (type_ != Type::Object) return nullptr;
    for (auto& m : obj_)
        if (m.first == key) return &m.second;
    return nullptr;
}

Value& Value::operator[](std::string_view key) {
    if (type_ == Type::Null) type_ = Type::Object;
    if (Value* v = find(key)) return *v;
    return set(key, Value());
}

const Value& Value::at(std::string_view key) const {
    const Value* v = find(key);
    if (!v) throw JsonError("missing key '" + std::string(key) + "'", 0);
    return *v;
}

Value& Value::set(std::string_view key, Value v) {
    if (type_ == Type::Null) type_ = Type::Object;
    if (type_ != Type::Object) throw JsonError("value is not an object", 0);
    for (auto& m : obj_) {
        if (m.first == key) {
            m.second = std::move(v);
            return m.second;
        }
    }
    obj_.emplace_back(std::string(key), std::move(v));
    return obj_.back().second;
}

bool Value::erase(std::string_view key) {
    if (type_ != Type::Object) return false;
    for (auto it = obj_.begin(); it != obj_.end(); ++it) {
        if (it->first == key) {
            obj_.erase(it);
            return true;
        }
    }
    return false;
}

std::string Value::getString(std::string_view key, std::string def) const {
    const Value* v = find(key);
    return v && v->isString() ? v->str_ : def;
}

double Value::getNumber(std::string_view key, double def) const {
    const Value* v = find(key);
    return v && v->isNumber() ? v->asNumber() : def;
}

int64_t Value::getInt(std::string_view key, int64_t def) const {
    const Value* v = find(key);
    return v && v->isNumber() ? v->asInt() : def;
}

bool Value::getBool(std::string_view key, bool def) const {
    const Value* v = find(key);
    return v && v->isBool() ? v->bool_ : def;
}

Value& Value::push(Value v) {
    if (type_ == Type::Null) type_ = Type::Array;
    if (type_ != Type::Array) throw JsonError("value is not an array", 0);
    arr_.push_back(std::move(v));
    return arr_.back();
}

size_t Value::size() const {
    if (type_ == Type::Array) return arr_.size();
    if (type_ == Type::Object) return obj_.size();
    return 0;
}

bool Value::operator==(const Value& o) const {
    if (type_ != o.type_) return false;
    switch (type_) {
        case Type::Null: return true;
        case Type::Bool: return bool_ == o.bool_;
        case Type::Number: return asNumber() == o.asNumber();
        case Type::String: return str_ == o.str_;
        case Type::Array: return arr_ == o.arr_;
        case Type::Object: return obj_ == o.obj_;
    }
    return false;
}

}  // namespace ttsdb::core
