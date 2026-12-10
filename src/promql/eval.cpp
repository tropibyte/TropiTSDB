#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <set>
#include <limits>
#include <map>
#include <unordered_map>

#include "core/strings.h"
#include "promql/promql.h"

namespace ttsdb::promql {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

const char* const kTypeNames[] = {"scalar", "vector", "matrix", "string"};

// Per-query state: series fetched once for the whole evaluation window.
struct Context {
    const Storage& storage;
    const EngineOptions& opts;
    int64_t mint, maxt;  // query window (eval times)
    std::map<const Node*, std::vector<SeriesData>> cache;
    size_t loaded = 0;

    const std::vector<SeriesData>& fetch(const Node& sel) {
        auto it = cache.find(&sel);
        if (it != cache.end()) return it->second;
        int64_t back = sel.type == NodeType::MatrixSelector ? sel.rangeMs : opts.lookbackMs;
        std::vector<SeriesData> data = storage.select(sel.matchers, mint - sel.offsetMs - back, maxt - sel.offsetMs);
        for (const auto& s : data) loaded += s.second.size();
        if (loaded > opts.maxSamples) throw PromQLError("query loads too many samples");
        return cache[&sel] = std::move(data);
    }
};

Value scalarValue(double v) {
    Value out;
    out.type = ValueType::Scalar;
    out.scalar = v;
    return out;
}

Value vectorValue(std::vector<VecSample> v) {
    Value out;
    out.type = ValueType::Vector;
    out.vector = std::move(v);
    return out;
}

Value eval(const Node& n, int64_t t, Context& ctx);

Value evalExpect(const Node& n, int64_t t, Context& ctx, ValueType want, const char* where) {
    Value v = eval(n, t, ctx);
    if (v.type != want)
        throw PromQLError(core::format("%s expected %s, got %s", where, kTypeNames[static_cast<int>(want)],
                                       kTypeNames[static_cast<int>(v.type)]));
    return v;
}

double scalarArg(const Node& n, int64_t t, Context& ctx, const char* where) {
    return evalExpect(n, t, ctx, ValueType::Scalar, where).scalar;
}

// Matrix selector: samples per series in the window ending at t - offset.
std::vector<Series> evalMatrix(const Node& sel, int64_t t, Context& ctx) {
    std::vector<Series> out;
    int64_t end = t - sel.offsetMs;
    int64_t start = end - sel.rangeMs;
    for (const auto& [labels, samples] : ctx.fetch(sel)) {
        Series s;
        s.labels = labels;
        auto lo = std::lower_bound(samples.begin(), samples.end(), start, [](const Sample& a, int64_t ts) { return a.t < ts; });
        for (auto it = lo; it != samples.end() && it->t <= end; ++it) s.points.push_back(*it);
        if (!s.points.empty()) out.push_back(std::move(s));
    }
    return out;
}

std::vector<VecSample> evalVectorSelector(const Node& sel, int64_t t, Context& ctx) {
    std::vector<VecSample> out;
    int64_t end = t - sel.offsetMs;
    int64_t start = end - ctx.opts.lookbackMs;
    for (const auto& [labels, samples] : ctx.fetch(sel)) {
        auto hi = std::upper_bound(samples.begin(), samples.end(), end, [](int64_t ts, const Sample& a) { return ts < a.t; });
        if (hi == samples.begin()) continue;
        const Sample& last = *std::prev(hi);
        if (last.t <= start) continue;
        out.push_back({labels, last.v});
    }
    return out;
}

// increase over the window with counter-reset correction; nullopt with < 2 points.
std::optional<double> counterIncrease(const std::vector<Sample>& p) {
    if (p.size() < 2) return std::nullopt;
    double correction = 0;
    for (size_t i = 1; i < p.size(); ++i)
        if (p[i].v < p[i - 1].v) correction += p[i].v;
    return p.back().v - p.front().v + correction;
}

Value rangeFunction(const std::string& f, const Node& arg, int64_t t, Context& ctx) {
    if (arg.type != NodeType::MatrixSelector) throw PromQLError(f + "() expects a range vector, e.g. " + f + "(metric[5m])");
    std::vector<VecSample> out;
    for (Series& s : evalMatrix(arg, t, ctx)) {
        const auto& p = s.points;
        std::optional<double> v;
        if (f == "rate" || f == "increase") {
            auto inc = counterIncrease(p);
            if (inc) {
                double secs = static_cast<double>(p.back().t - p.front().t) / 1000.0;
                v = f == "increase" ? *inc : (secs > 0 ? *inc / secs : kNaN);
            }
        } else if (f == "irate" || f == "idelta") {
            if (p.size() >= 2) {
                const Sample& a = p[p.size() - 2];
                const Sample& b = p.back();
                double d = b.v - a.v;
                if (f == "irate") {
                    if (b.v < a.v) d = b.v;  // counter reset
                    v = d / (static_cast<double>(b.t - a.t) / 1000.0);
                } else {
                    v = d;
                }
            }
        } else if (f == "delta") {
            if (p.size() >= 2) v = p.back().v - p.front().v;
        } else if (f == "avg_over_time" || f == "sum_over_time") {
            double sum = 0;
            for (const Sample& x : p) sum += x.v;
            v = f == "sum_over_time" ? sum : sum / static_cast<double>(p.size());
        } else if (f == "min_over_time") {
            double m = p[0].v;
            for (const Sample& x : p) m = std::min(m, x.v);
            v = m;
        } else if (f == "max_over_time") {
            double m = p[0].v;
            for (const Sample& x : p) m = std::max(m, x.v);
            v = m;
        } else if (f == "count_over_time") {
            v = static_cast<double>(p.size());
        } else if (f == "last_over_time") {
            v = p.back().v;
        } else if (f == "stddev_over_time") {
            double mean = 0;
            for (const Sample& x : p) mean += x.v;
            mean /= static_cast<double>(p.size());
            double var = 0;
            for (const Sample& x : p) var += (x.v - mean) * (x.v - mean);
            v = std::sqrt(var / static_cast<double>(p.size()));
        } else if (f == "changes" || f == "resets") {
            double c = 0;
            for (size_t i = 1; i < p.size(); ++i)
                if (f == "changes" ? p[i].v != p[i - 1].v : p[i].v < p[i - 1].v) c += 1;
            v = c;
        }
        if (v) out.push_back({s.labels.withoutName(), *v});
    }
    return vectorValue(std::move(out));
}

Value call(const Node& n, int64_t t, Context& ctx) {
    const std::string& f = n.op;
    auto argc = [&](size_t lo, size_t hi) {
        if (n.args.size() < lo || n.args.size() > hi)
            throw PromQLError(core::format("%s() takes %zu to %zu arguments, got %zu", f.c_str(), lo, hi, n.args.size()));
    };
    static const std::set<std::string> rangeFns = {"rate", "irate", "increase", "delta", "idelta", "avg_over_time",
                                                   "min_over_time", "max_over_time", "sum_over_time", "count_over_time",
                                                   "last_over_time", "stddev_over_time", "changes", "resets"};
    if (rangeFns.count(f)) {
        argc(1, 1);
        return rangeFunction(f, *n.args[0], t, ctx);
    }
    if (f == "time") {
        argc(0, 0);
        return scalarValue(static_cast<double>(t) / 1000.0);
    }
    if (f == "vector") {
        argc(1, 1);
        return vectorValue({{Labels(), scalarArg(*n.args[0], t, ctx, "vector()")}});
    }
    if (f == "scalar") {
        argc(1, 1);
        Value v = evalExpect(*n.args[0], t, ctx, ValueType::Vector, "scalar()");
        return scalarValue(v.vector.size() == 1 ? v.vector[0].v : kNaN);
    }
    if (f == "absent") {
        argc(1, 1);
        Value v = evalExpect(*n.args[0], t, ctx, ValueType::Vector, "absent()");
        if (!v.vector.empty()) return vectorValue({});
        std::vector<std::pair<std::string, std::string>> labels;
        if (n.args[0]->type == NodeType::VectorSelector)
            for (const Matcher& m : n.args[0]->matchers)
                if (m.type() == MatchType::Equal && m.name() != kMetricName) labels.emplace_back(m.name(), m.value());
        return vectorValue({{Labels(std::move(labels)), 1.0}});
    }
    if (f == "timestamp") {
        argc(1, 1);
        if (n.args[0]->type != NodeType::VectorSelector) throw PromQLError("timestamp() expects a vector selector");
        std::vector<VecSample> out;
        int64_t end = t - n.args[0]->offsetMs;
        for (const auto& [labels, samples] : ctx.fetch(*n.args[0])) {
            auto hi = std::upper_bound(samples.begin(), samples.end(), end, [](int64_t ts, const Sample& a) { return ts < a.t; });
            if (hi == samples.begin() || std::prev(hi)->t <= end - ctx.opts.lookbackMs) continue;
            out.push_back({labels.withoutName(), static_cast<double>(std::prev(hi)->t) / 1000.0});
        }
        return vectorValue(std::move(out));
    }
    if (f == "sort" || f == "sort_desc") {
        argc(1, 1);
        Value v = evalExpect(*n.args[0], t, ctx, ValueType::Vector, f.c_str());
        std::stable_sort(v.vector.begin(), v.vector.end(), [&](const VecSample& a, const VecSample& b) {
            return f == "sort" ? a.v < b.v : a.v > b.v;
        });
        return v;
    }
    // Element-wise math on an instant vector.
    argc(1, 3);
    Value v = evalExpect(*n.args[0], t, ctx, ValueType::Vector, f.c_str());
    double p1 = n.args.size() > 1 ? scalarArg(*n.args[1], t, ctx, f.c_str()) : 0;
    double p2 = n.args.size() > 2 ? scalarArg(*n.args[2], t, ctx, f.c_str()) : 0;
    for (VecSample& s : v.vector) {
        double x = s.v;
        if (f == "abs") x = std::fabs(x);
        else if (f == "ceil") x = std::ceil(x);
        else if (f == "floor") x = std::floor(x);
        else if (f == "round") {
            double to = n.args.size() > 1 ? p1 : 1.0;
            x = std::floor(x / to + 0.5) * to;
        } else if (f == "sqrt") x = std::sqrt(x);
        else if (f == "exp") x = std::exp(x);
        else if (f == "ln") x = std::log(x);
        else if (f == "log2") x = std::log2(x);
        else if (f == "log10") x = std::log10(x);
        else if (f == "clamp_min") x = std::max(x, p1);
        else if (f == "clamp_max") x = std::min(x, p1);
        else if (f == "clamp") x = p1 > p2 ? kNaN : std::clamp(x, p1, p2);
        else throw PromQLError("unknown function '" + f + "'");
        s.v = x;
        s.labels = s.labels.withoutName();
    }
    return v;
}

Value aggregate(const Node& n, int64_t t, Context& ctx) {
    const std::string& op = n.op;
    double param = 0;
    const Node& exprNode = *n.args.back();
    if (n.args.size() == 2) param = scalarArg(*n.args[0], t, ctx, op.c_str());
    Value in = evalExpect(exprNode, t, ctx, ValueType::Vector, op.c_str());

    struct Group {
        Labels labels;
        std::vector<VecSample> members;
    };
    std::map<std::string, Group> groups;
    std::vector<std::string> order;
    for (VecSample& s : in.vector) {
        Labels g;
        if (n.without) {
            std::vector<std::string> drop = n.grouping;
            drop.push_back(kMetricName);
            g = s.labels.without(drop);
        } else {
            g = s.labels.only(n.grouping);
        }
        std::string key;
        for (const auto& [name, value] : g.pairs()) key += value;
        auto [it, inserted] = groups.try_emplace(key);
        if (inserted) {
            it->second.labels = g;
            order.push_back(key);
        }
        it->second.members.push_back(std::move(s));
    }

    std::vector<VecSample> out;
    for (const std::string& key : order) {
        Group& grp = groups[key];
        auto& m = grp.members;
        if (op == "topk" || op == "bottomk") {
            size_t k = param < 1 ? 0 : static_cast<size_t>(param);
            std::stable_sort(m.begin(), m.end(), [&](const VecSample& a, const VecSample& b) {
                return op == "topk" ? a.v > b.v : a.v < b.v;
            });
            for (size_t i = 0; i < m.size() && i < k; ++i) out.push_back(m[i]);  // keep original labels
            continue;
        }
        double r = 0;
        if (op == "sum") {
            for (const auto& s : m) r += s.v;
        } else if (op == "avg") {
            for (const auto& s : m) r += s.v;
            r /= static_cast<double>(m.size());
        } else if (op == "min") {
            r = m[0].v;
            for (const auto& s : m) r = std::isnan(r) || s.v < r ? s.v : r;
        } else if (op == "max") {
            r = m[0].v;
            for (const auto& s : m) r = std::isnan(r) || s.v > r ? s.v : r;
        } else if (op == "count") {
            r = static_cast<double>(m.size());
        } else if (op == "group") {
            r = 1;
        } else if (op == "stddev" || op == "stdvar") {
            double mean = 0;
            for (const auto& s : m) mean += s.v;
            mean /= static_cast<double>(m.size());
            for (const auto& s : m) r += (s.v - mean) * (s.v - mean);
            r /= static_cast<double>(m.size());
            if (op == "stddev") r = std::sqrt(r);
        } else if (op == "quantile") {
            std::vector<double> vals;
            for (const auto& s : m) vals.push_back(s.v);
            std::sort(vals.begin(), vals.end());
            if (param < 0) r = -std::numeric_limits<double>::infinity();
            else if (param > 1) r = std::numeric_limits<double>::infinity();
            else {
                double rank = param * static_cast<double>(vals.size() - 1);
                size_t lo = static_cast<size_t>(std::floor(rank)), hi = static_cast<size_t>(std::ceil(rank));
                r = vals[lo] + (vals[hi] - vals[lo]) * (rank - static_cast<double>(lo));
            }
        } else {
            throw PromQLError("unknown aggregation '" + op + "'");
        }
        out.push_back({grp.labels, r});
    }
    return vectorValue(std::move(out));
}

double applyOp(const std::string& op, double a, double b) {
    if (op == "+") return a + b;
    if (op == "-") return a - b;
    if (op == "*") return a * b;
    if (op == "/") return a / b;
    if (op == "%") return std::fmod(a, b);
    if (op == "^") return std::pow(a, b);
    if (op == "==") return a == b;
    if (op == "!=") return a != b;
    if (op == ">") return a > b;
    if (op == "<") return a < b;
    if (op == ">=") return a >= b;
    if (op == "<=") return a <= b;
    throw PromQLError("unknown operator '" + op + "'");
}

bool isComparison(const std::string& op) {
    return op == "==" || op == "!=" || op == ">" || op == "<" || op == ">=" || op == "<=";
}

Labels signature(const Node& n, const Labels& l) {
    if (n.on) return l.only(n.matchLabels);
    std::vector<std::string> drop = n.matchLabels;
    drop.push_back(kMetricName);
    return l.without(drop);
}

Value binary(const Node& n, int64_t t, Context& ctx) {
    Value a = eval(*n.args[0], t, ctx);
    Value b = eval(*n.args[1], t, ctx);
    const std::string& op = n.op;
    bool cmp = isComparison(op);
    bool setOp = op == "and" || op == "or" || op == "unless";
    if (a.type == ValueType::String || b.type == ValueType::String || a.type == ValueType::Matrix || b.type == ValueType::Matrix)
        throw PromQLError("binary operators need scalars or instant vectors");
    if (setOp && (a.type != ValueType::Vector || b.type != ValueType::Vector))
        throw PromQLError("set operator '" + op + "' needs instant vectors on both sides");
    if (cmp && a.type == ValueType::Scalar && b.type == ValueType::Scalar && !n.returnBool)
        throw PromQLError("comparisons between scalars need the bool modifier");

    if (a.type == ValueType::Scalar && b.type == ValueType::Scalar) return scalarValue(applyOp(op, a.scalar, b.scalar));

    if (a.type == ValueType::Vector && b.type == ValueType::Vector) {
        if (setOp) {
            std::map<Labels, bool> rhs;
            for (const auto& s : b.vector) rhs[signature(n, s.labels)] = true;
            std::vector<VecSample> out;
            if (op == "and") {
                for (auto& s : a.vector)
                    if (rhs.count(signature(n, s.labels))) out.push_back(s);
            } else if (op == "unless") {
                for (auto& s : a.vector)
                    if (!rhs.count(signature(n, s.labels))) out.push_back(s);
            } else {
                std::map<Labels, bool> lhs;
                for (auto& s : a.vector) {
                    lhs[signature(n, s.labels)] = true;
                    out.push_back(s);
                }
                for (auto& s : b.vector)
                    if (!lhs.count(signature(n, s.labels))) out.push_back(s);
            }
            return vectorValue(std::move(out));
        }
        std::map<Labels, const VecSample*> rhs;
        for (const auto& s : b.vector) {
            Labels sig = signature(n, s.labels);
            if (rhs.count(sig)) throw PromQLError("many-to-many matching: duplicate series on the right side for " + sig.toString());
            rhs[sig] = &s;
        }
        std::map<Labels, bool> seen;
        std::vector<VecSample> out;
        for (const auto& s : a.vector) {
            Labels sig = signature(n, s.labels);
            auto it = rhs.find(sig);
            if (it == rhs.end()) continue;
            if (seen[sig]) throw PromQLError("many-to-many matching: duplicate series on the left side for " + sig.toString());
            seen[sig] = true;
            double r = applyOp(op, s.v, it->second->v);
            if (cmp && !n.returnBool) {
                if (r != 0) out.push_back({s.labels, s.v});
                continue;
            }
            Labels l = n.on ? sig : s.labels.withoutName();
            out.push_back({l, r});
        }
        return vectorValue(std::move(out));
    }

    // vector <op> scalar or scalar <op> vector
    bool vecLeft = a.type == ValueType::Vector;
    Value& vec = vecLeft ? a : b;
    double sc = vecLeft ? b.scalar : a.scalar;
    std::vector<VecSample> out;
    for (auto& s : vec.vector) {
        double r = vecLeft ? applyOp(op, s.v, sc) : applyOp(op, sc, s.v);
        if (cmp && !n.returnBool) {
            if (r != 0) out.push_back(s);
            continue;
        }
        out.push_back({s.labels.withoutName(), r});
    }
    return vectorValue(std::move(out));
}

Value eval(const Node& n, int64_t t, Context& ctx) {
    switch (n.type) {
        case NodeType::Number: return scalarValue(n.number);
        case NodeType::String: {
            Value v;
            v.type = ValueType::String;
            v.str = n.str;
            return v;
        }
        case NodeType::VectorSelector: return vectorValue(evalVectorSelector(n, t, ctx));
        case NodeType::MatrixSelector: {
            Value v;
            v.type = ValueType::Matrix;
            v.matrix = evalMatrix(n, t, ctx);
            return v;
        }
        case NodeType::Call: return call(n, t, ctx);
        case NodeType::Aggregate: return aggregate(n, t, ctx);
        case NodeType::Binary: return binary(n, t, ctx);
        case NodeType::Unary: {
            Value v = eval(*n.args[0], t, ctx);
            if (v.type == ValueType::Scalar) v.scalar = -v.scalar;
            else if (v.type == ValueType::Vector)
                for (auto& s : v.vector) {
                    s.v = -s.v;
                    s.labels = s.labels.withoutName();
                }
            else throw PromQLError("unary minus needs a scalar or an instant vector");
            return v;
        }
    }
    throw PromQLError("cannot evaluate node");
}

}  // namespace

const char* valueTypeName(ValueType t) { return kTypeNames[static_cast<int>(t)]; }

Value Engine::instant(const std::string& query, int64_t timeMs) const {
    NodePtr root = parse(query);
    Context ctx{storage_, opts_, timeMs, timeMs, {}, 0};
    return eval(*root, timeMs, ctx);
}

Value Engine::range(const std::string& query, int64_t startMs, int64_t endMs, int64_t stepMs) const {
    if (stepMs <= 0) throw PromQLError("step must be positive");
    if (endMs < startMs) throw PromQLError("end must not be before start");
    if (static_cast<size_t>((endMs - startMs) / stepMs) + 1 > opts_.maxSteps)
        throw PromQLError("too many points: reduce the range or increase the step");
    NodePtr root = parse(query);
    Context ctx{storage_, opts_, startMs, endMs, {}, 0};
    std::map<Labels, std::vector<Sample>> series;
    for (int64_t t = startMs; t <= endMs; t += stepMs) {
        Value v = eval(*root, t, ctx);
        if (v.type == ValueType::Scalar) {
            series[Labels()].push_back({t, v.scalar});
        } else if (v.type == ValueType::Vector) {
            for (const VecSample& s : v.vector) series[s.labels].push_back({t, s.v});
        } else {
            throw PromQLError(std::string("range queries need a scalar or instant vector expression, got ") + valueTypeName(v.type));
        }
    }
    Value out;
    out.type = ValueType::Matrix;
    for (auto& [labels, pts] : series) out.matrix.push_back({labels, std::move(pts)});
    return out;
}

std::string Engine::formatValue(double v) {
    if (std::isnan(v)) return "NaN";
    if (std::isinf(v)) return v > 0 ? "+Inf" : "-Inf";
    if (v == std::floor(v) && std::fabs(v) < 1e15) return core::format("%.0f", v);
    for (int prec = 6; prec <= 17; ++prec) {
        std::string s = core::format("%.*g", prec, v);
        if (std::strtod(s.c_str(), nullptr) == v) return s;
    }
    return core::format("%.17g", v);
}

core::Value Engine::toJson(const Value& v, int64_t timeMs) {
    using core::Value;
    auto point = [](int64_t t, const std::string& s) {
        return Value(Value::Array{Value(static_cast<double>(t) / 1000.0), Value(s)});
    };
    Value result = Value::array();
    switch (v.type) {
        case ValueType::Scalar: result = point(timeMs, formatValue(v.scalar)); break;
        case ValueType::String: result = point(timeMs, v.str); break;
        case ValueType::Vector:
            for (const VecSample& s : v.vector)
                result.push(Value::object({{"metric", s.labels.toJson()}, {"value", point(timeMs, formatValue(s.v))}}));
            break;
        case ValueType::Matrix:
            for (const Series& s : v.matrix) {
                Value values = Value::array();
                for (const Sample& p : s.points) values.push(point(p.t, formatValue(p.v)));
                result.push(Value::object({{"metric", s.labels.toJson()}, {"values", values}}));
            }
            break;
    }
    return Value::object({{"resultType", valueTypeName(v.type)}, {"result", result}});
}

}  // namespace ttsdb::promql
