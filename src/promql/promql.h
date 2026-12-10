// A PromQL subset: lexer, parser, AST and evaluator.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/json.h"
#include "model/labels.h"
#include "storage/storage.h"

namespace ttsdb::promql {

class PromQLError : public std::invalid_argument {
public:
    using std::invalid_argument::invalid_argument;
};

enum class NodeType { Number, String, VectorSelector, MatrixSelector, Call, Aggregate, Binary, Unary };

struct Node;
using NodePtr = std::shared_ptr<Node>;

struct Node {
    NodeType type = NodeType::Number;
    double number = 0;
    std::string str;
    // selectors
    std::string metric;
    std::vector<Matcher> matchers;
    int64_t offsetMs = 0;
    int64_t rangeMs = 0;
    // calls, aggregations, binary and unary operators
    std::string op;
    std::vector<NodePtr> args;  // aggregate: [param?, expr]; binary: [lhs, rhs]; unary: [expr]
    std::vector<std::string> grouping;
    bool without = false;
    bool returnBool = false;
    bool on = false, ignoring = false;
    std::vector<std::string> matchLabels;

    std::string toString() const;
};

// Parses an expression; throws PromQLError with the position on bad input.
NodePtr parse(const std::string& query);
// "5m", "1h30m", "250ms", "2d" -> milliseconds; throws PromQLError.
int64_t parseDuration(const std::string& s);

enum class ValueType { Scalar, Vector, Matrix, String };
const char* valueTypeName(ValueType t);

struct VecSample {
    Labels labels;
    double v = 0;
};

struct Series {
    Labels labels;
    std::vector<Sample> points;
};

struct Value {
    ValueType type = ValueType::Vector;
    double scalar = 0;
    std::string str;
    std::vector<VecSample> vector;
    std::vector<Series> matrix;
};

struct EngineOptions {
    int64_t lookbackMs = 5 * 60 * 1000;
    size_t maxSamples = 50'000'000;  // samples loaded per query
    size_t maxSteps = 11000;         // points per series in a range query
};

class Engine {
public:
    explicit Engine(const Storage& storage, EngineOptions opts = {}) : storage_(storage), opts_(opts) {}

    Value instant(const std::string& query, int64_t timeMs) const;
    // Returns a Matrix with one point per step for each series.
    Value range(const std::string& query, int64_t startMs, int64_t endMs, int64_t stepMs) const;

    // Prometheus HTTP API "data" object for a result.
    static core::Value toJson(const Value& v, int64_t timeMs);
    static std::string formatValue(double v);

private:
    const Storage& storage_;
    EngineOptions opts_;
};

}  // namespace ttsdb::promql
