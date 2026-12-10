// JSON value, parser and serializer.
#pragma once

#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ttsdb::core {

class JsonError : public std::runtime_error {
public:
    JsonError(const std::string& msg, size_t offset)
        : std::runtime_error(msg + " at offset " + std::to_string(offset)), offset_(offset) {}
    size_t offset() const { return offset_; }

private:
    size_t offset_;
};

class Value {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };
    using Array = std::vector<Value>;
    using Member = std::pair<std::string, Value>;
    using Object = std::vector<Member>;  // insertion ordered

    Value() = default;
    Value(std::nullptr_t) {}
    Value(bool b) : type_(Type::Bool), bool_(b) {}
    Value(int v) : type_(Type::Number), isInt_(true), int_(v), num_(v) {}
    Value(long v) : type_(Type::Number), isInt_(true), int_(v), num_(static_cast<double>(v)) {}
    Value(long long v) : type_(Type::Number), isInt_(true), int_(v), num_(static_cast<double>(v)) {}
    Value(unsigned v) : type_(Type::Number), isInt_(true), int_(v), num_(v) {}
    Value(unsigned long v) : Value(static_cast<long long>(v)) {}
    Value(unsigned long long v) : Value(static_cast<long long>(v)) {}
    Value(double d) : type_(Type::Number), num_(d) {}
    Value(const char* s) : type_(Type::String), str_(s) {}
    Value(std::string s) : type_(Type::String), str_(std::move(s)) {}
    Value(std::string_view s) : type_(Type::String), str_(s) {}
    Value(Array a) : type_(Type::Array), arr_(std::move(a)) {}
    Value(Object o) : type_(Type::Object), obj_(std::move(o)) {}

    static Value array() { return Value(Array{}); }
    static Value object() { return Value(Object{}); }
    static Value object(std::initializer_list<Member> members) { return Value(Object(members)); }

    static Value parse(std::string_view text, int maxDepth = 128);

    // Serialize. indent < 0 gives compact output.
    std::string dump(int indent = -1) const;

    Type type() const { return type_; }
    bool isNull() const { return type_ == Type::Null; }
    bool isBool() const { return type_ == Type::Bool; }
    bool isNumber() const { return type_ == Type::Number; }
    bool isInteger() const { return type_ == Type::Number && isInt_; }
    bool isString() const { return type_ == Type::String; }
    bool isArray() const { return type_ == Type::Array; }
    bool isObject() const { return type_ == Type::Object; }

    bool asBool() const;
    double asNumber() const;
    int64_t asInt() const;
    const std::string& asString() const;
    const Array& asArray() const;
    Array& asArray();
    const Object& asObject() const;
    Object& asObject();

    // Object helpers.
    bool has(std::string_view key) const { return find(key) != nullptr; }
    const Value* find(std::string_view key) const;
    Value* find(std::string_view key);
    Value& operator[](std::string_view key);  // inserts null when missing (object only)
    const Value& at(std::string_view key) const;  // throws JsonError when missing
    Value& set(std::string_view key, Value v);
    bool erase(std::string_view key);
    std::string getString(std::string_view key, std::string def = {}) const;
    double getNumber(std::string_view key, double def = 0) const;
    int64_t getInt(std::string_view key, int64_t def = 0) const;
    bool getBool(std::string_view key, bool def = false) const;

    // Array helpers.
    Value& push(Value v);
    const Value& operator[](size_t i) const { return asArray().at(i); }
    size_t size() const;

    bool operator==(const Value& other) const;
    bool operator!=(const Value& other) const { return !(*this == other); }

private:
    void dumpTo(std::string& out, int indent, int level) const;

    Type type_ = Type::Null;
    bool bool_ = false;
    bool isInt_ = false;
    int64_t int_ = 0;
    double num_ = 0;
    std::string str_;
    Array arr_;
    Object obj_;
};

// Escape a string for inclusion between JSON quotes.
std::string jsonEscape(std::string_view s);

}  // namespace ttsdb::core
