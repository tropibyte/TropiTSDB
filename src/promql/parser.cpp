#include <cctype>
#include <cmath>
#include <limits>
#include <set>

#include "core/config.h"
#include "core/strings.h"
#include "promql/promql.h"

namespace ttsdb::promql {

namespace {

enum class T { Ident, Number, String, Duration, LParen, RParen, LBrace, RBrace, LBracket, RBracket, Comma, Op, Eq, End };

struct Tok {
    T kind = T::End;
    std::string text;
    double num = 0;
    size_t pos = 0;
};

const std::set<std::string> kAggregations = {"sum", "avg", "min", "max", "count", "stddev", "stdvar",
                                             "topk", "bottomk", "quantile", "group"};
const std::set<std::string> kFunctions = {
    "rate", "irate", "increase", "delta", "idelta", "avg_over_time", "min_over_time", "max_over_time", "sum_over_time",
    "count_over_time", "last_over_time", "stddev_over_time", "abs", "ceil", "floor", "round", "sqrt", "exp", "ln", "log2",
    "log10", "clamp", "clamp_min", "clamp_max", "time", "scalar", "vector", "absent", "sort", "sort_desc", "timestamp",
    "changes", "resets"};

class Lexer {
public:
    explicit Lexer(const std::string& s) : s_(s) {}

    std::vector<Tok> run() {
        std::vector<Tok> out;
        int bracketDepth = 0;
        for (;;) {
            while (i_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[i_]))) ++i_;
            if (i_ < s_.size() && s_[i_] == '#') {
                while (i_ < s_.size() && s_[i_] != '\n') ++i_;
                continue;
            }
            Tok t;
            t.pos = i_;
            if (i_ >= s_.size()) {
                out.push_back(t);
                return out;
            }
            char c = s_[i_];
            if (bracketDepth > 0 && std::isdigit(static_cast<unsigned char>(c))) {
                size_t st = i_;
                while (i_ < s_.size() && std::isalnum(static_cast<unsigned char>(s_[i_]))) ++i_;
                t.kind = T::Duration;
                t.text = s_.substr(st, i_ - st);
            } else if (std::isdigit(static_cast<unsigned char>(c)) || (c == '.' && i_ + 1 < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_ + 1])))) {
                size_t st = i_;
                while (i_ < s_.size() && (std::isalnum(static_cast<unsigned char>(s_[i_])) || s_[i_] == '.' ||
                                          ((s_[i_] == '+' || s_[i_] == '-') && (s_[i_ - 1] == 'e' || s_[i_ - 1] == 'E'))))
                    ++i_;
                t.text = s_.substr(st, i_ - st);
                auto v = core::parseDouble(t.text);
                if (v) {
                    t.kind = T::Number;
                    t.num = *v;
                } else {
                    t.kind = T::Duration;  // e.g. "offset 5m"
                }
            } else if (std::isalpha(static_cast<unsigned char>(c)) || c == '_' || c == ':') {
                size_t st = i_;
                while (i_ < s_.size() && (std::isalnum(static_cast<unsigned char>(s_[i_])) || s_[i_] == '_' || s_[i_] == ':')) ++i_;
                t.kind = T::Ident;
                t.text = s_.substr(st, i_ - st);
                std::string lower = core::toLower(t.text);
                if (lower == "nan" || lower == "inf") {
                    t.kind = T::Number;
                    t.num = lower == "nan" ? std::numeric_limits<double>::quiet_NaN() : std::numeric_limits<double>::infinity();
                }
            } else if (c == '"' || c == '\'' || c == '`') {
                char q = c;
                ++i_;
                std::string v;
                bool closed = false;
                while (i_ < s_.size()) {
                    char d = s_[i_++];
                    if (d == '\\' && q != '`' && i_ < s_.size()) {
                        char e = s_[i_++];
                        switch (e) {
                            case 'n': v.push_back('\n'); break;
                            case 't': v.push_back('\t'); break;
                            case '\\': v.push_back('\\'); break;
                            default: v.push_back(e);
                        }
                    } else if (d == q) {
                        closed = true;
                        break;
                    } else {
                        v.push_back(d);
                    }
                }
                if (!closed) throw PromQLError(core::format("unterminated string at position %zu", t.pos));
                t.kind = T::String;
                t.text = v;
            } else {
                ++i_;
                switch (c) {
                    case '(': t.kind = T::LParen; break;
                    case ')': t.kind = T::RParen; break;
                    case '{': t.kind = T::LBrace; break;
                    case '}': t.kind = T::RBrace; break;
                    case '[': t.kind = T::LBracket; ++bracketDepth; break;
                    case ']': t.kind = T::RBracket; --bracketDepth; break;
                    case ',': t.kind = T::Comma; break;
                    case '=':
                        if (i_ < s_.size() && s_[i_] == '=') { ++i_; t.kind = T::Op; t.text = "=="; }
                        else if (i_ < s_.size() && s_[i_] == '~') { ++i_; t.kind = T::Eq; t.text = "=~"; }
                        else { t.kind = T::Eq; t.text = "="; }
                        break;
                    case '!':
                        if (i_ < s_.size() && s_[i_] == '=') { ++i_; t.kind = T::Op; t.text = "!="; }
                        else if (i_ < s_.size() && s_[i_] == '~') { ++i_; t.kind = T::Eq; t.text = "!~"; }
                        else throw PromQLError(core::format("unexpected '!' at position %zu", t.pos));
                        break;
                    case '<':
                    case '>':
                        t.kind = T::Op;
                        t.text = std::string(1, c);
                        if (i_ < s_.size() && s_[i_] == '=') { ++i_; t.text += "="; }
                        break;
                    case '+': case '-': case '*': case '/': case '%': case '^':
                        t.kind = T::Op;
                        t.text = std::string(1, c);
                        break;
                    default: throw PromQLError(core::format("unexpected character '%c' at position %zu", c, t.pos));
                }
            }
            out.push_back(t);
        }
    }

private:
    const std::string& s_;
    size_t i_ = 0;
};

class Parser {
public:
    explicit Parser(std::vector<Tok> toks) : t_(std::move(toks)) {}

    NodePtr parseAll() {
        NodePtr n = expr(0);
        if (peek().kind != T::End) fail("unexpected '" + peek().text + "'");
        return n;
    }

private:
    const Tok& peek(size_t k = 0) const { return t_[std::min(i_ + k, t_.size() - 1)]; }
    const Tok& take() { return t_[std::min(i_++, t_.size() - 1)]; }
    [[noreturn]] void fail(const std::string& msg) const {
        throw PromQLError(core::format("%s at position %zu", msg.c_str(), peek().pos));
    }
    void expect(T kind, const char* what) {
        if (peek().kind != kind) fail(std::string("expected ") + what);
        take();
    }
    bool isKeyword(const char* kw) const { return peek().kind == T::Ident && core::toLower(peek().text) == kw; }

    static int precedence(const std::string& op) {
        if (op == "or") return 1;
        if (op == "and" || op == "unless") return 2;
        if (op == "==" || op == "!=" || op == "<" || op == "<=" || op == ">" || op == ">=") return 3;
        if (op == "+" || op == "-") return 4;
        if (op == "*" || op == "/" || op == "%") return 5;
        if (op == "^") return 6;
        return -1;
    }

    std::string binaryOp() const {
        if (peek().kind == T::Op) return peek().text;
        if (peek().kind == T::Ident) {
            std::string l = core::toLower(peek().text);
            if (l == "and" || l == "or" || l == "unless") return l;
        }
        return {};
    }

    NodePtr expr(int minPrec) {
        NodePtr lhs = unary();
        for (;;) {
            std::string op = binaryOp();
            int prec = op.empty() ? -1 : precedence(op);
            if (prec < 0 || prec < minPrec) break;
            take();
            auto bin = std::make_shared<Node>();
            bin->type = NodeType::Binary;
            bin->op = op;
            if (isKeyword("bool")) {
                take();
                bin->returnBool = true;
            }
            if (isKeyword("on") || isKeyword("ignoring")) {
                bin->on = isKeyword("on");
                bin->ignoring = !bin->on;
                take();
                bin->matchLabels = labelList();
            }
            // '^' is right-associative.
            NodePtr rhs = expr(op == "^" ? prec : prec + 1);
            bin->args = {lhs, rhs};
            lhs = bin;
        }
        return lhs;
    }

    NodePtr unary() {
        if (peek().kind == T::Op && (peek().text == "-" || peek().text == "+")) {
            std::string op = take().text;
            NodePtr inner = expr(precedence("*"));  // -a^b is -(a^b); -a*b is -(a*b), which is equal
            if (op == "+") return inner;
            if (inner->type == NodeType::Number) {
                inner->number = -inner->number;
                return inner;
            }
            auto n = std::make_shared<Node>();
            n->type = NodeType::Unary;
            n->op = "-";
            n->args = {inner};
            return n;
        }
        return postfix(primary());
    }

    std::vector<std::string> labelList() {
        expect(T::LParen, "'('");
        std::vector<std::string> out;
        while (peek().kind != T::RParen) {
            if (peek().kind != T::Ident) fail("expected a label name");
            out.push_back(take().text);
            if (peek().kind == T::Comma) take();
            else if (peek().kind != T::RParen) fail("expected ',' or ')'");
        }
        take();
        return out;
    }

    NodePtr postfix(NodePtr n) {
        for (;;) {
            if (peek().kind == T::LBracket) {
                if (n->type != NodeType::VectorSelector || n->rangeMs) fail("ranges are only allowed on vector selectors");
                take();
                if (peek().kind != T::Duration) fail("expected a duration");
                n->rangeMs = parseDuration(take().text);
                expect(T::RBracket, "']'");
                n->type = NodeType::MatrixSelector;
            } else if (isKeyword("offset")) {
                if (n->type != NodeType::VectorSelector && n->type != NodeType::MatrixSelector)
                    fail("offset is only allowed on selectors");
                take();
                bool neg = false;
                if (peek().kind == T::Op && peek().text == "-") {
                    take();
                    neg = true;
                }
                if (peek().kind != T::Duration && peek().kind != T::Ident) fail("expected a duration after offset");
                n->offsetMs = parseDuration(take().text) * (neg ? -1 : 1);
            } else {
                return n;
            }
        }
    }

    void matchers(Node& n) {
        expect(T::LBrace, "'{'");
        while (peek().kind != T::RBrace) {
            if (peek().kind != T::Ident) fail("expected a label name");
            std::string name = take().text;
            if (peek().kind != T::Eq && !(peek().kind == T::Op && peek().text == "!=")) fail("expected a match operator");
            std::string op = take().text;
            if (peek().kind != T::String) fail("expected a quoted label value");
            std::string value = take().text;
            MatchType mt = op == "=" ? MatchType::Equal : op == "!=" ? MatchType::NotEqual : op == "=~" ? MatchType::Regex : MatchType::NotRegex;
            n.matchers.emplace_back(name, value, mt);
            if (peek().kind == T::Comma) take();
            else if (peek().kind != T::RBrace) fail("expected ',' or '}'");
        }
        take();
    }

    NodePtr primary() {
        const Tok& t = peek();
        auto n = std::make_shared<Node>();
        switch (t.kind) {
            case T::Number:
                take();
                n->type = NodeType::Number;
                n->number = t.num;
                return n;
            case T::String:
                take();
                n->type = NodeType::String;
                n->str = t.text;
                return n;
            case T::LParen: {
                take();
                NodePtr inner = expr(0);
                expect(T::RParen, "')'");
                return inner;
            }
            case T::LBrace:
                n->type = NodeType::VectorSelector;
                matchers(*n);
                if (n->matchers.empty()) fail("a selector needs a metric name or a matcher");
                return n;
            case T::Ident: {
                std::string name = take().text;
                std::string lower = core::toLower(name);
                if (kAggregations.count(lower) && (peek().kind == T::LParen || isKeyword("by") || isKeyword("without")))
                    return aggregate(lower);
                if (peek().kind == T::LParen) {
                    if (!kFunctions.count(lower)) fail("unknown function '" + name + "'");
                    take();
                    n->type = NodeType::Call;
                    n->op = lower;
                    while (peek().kind != T::RParen) {
                        n->args.push_back(expr(0));
                        if (peek().kind == T::Comma) take();
                        else if (peek().kind != T::RParen) fail("expected ',' or ')'");
                    }
                    take();
                    return n;
                }
                n->type = NodeType::VectorSelector;
                n->metric = name;
                n->matchers.emplace_back(kMetricName, name, MatchType::Equal);
                if (peek().kind == T::LBrace) matchers(*n);
                return n;
            }
            default: fail("unexpected '" + t.text + "'");
        }
    }

    NodePtr aggregate(const std::string& op) {
        auto n = std::make_shared<Node>();
        n->type = NodeType::Aggregate;
        n->op = op;
        auto modifier = [&] {
            if (isKeyword("by") || isKeyword("without")) {
                n->without = isKeyword("without");
                take();
                n->grouping = labelList();
            }
        };
        modifier();
        expect(T::LParen, "'('");
        std::vector<NodePtr> args;
        while (peek().kind != T::RParen) {
            args.push_back(expr(0));
            if (peek().kind == T::Comma) take();
            else if (peek().kind != T::RParen) fail("expected ',' or ')'");
        }
        take();
        modifier();
        bool needsParam = op == "topk" || op == "bottomk" || op == "quantile";
        if (args.size() != (needsParam ? 2u : 1u))
            fail(op + (needsParam ? " needs a parameter and an expression" : " takes one expression"));
        n->args = args;
        return n;
    }

    std::vector<Tok> t_;
    size_t i_ = 0;
};

}  // namespace

int64_t parseDuration(const std::string& s) {
    int64_t ms = core::parseDurationMs(s);
    if (ms <= 0) throw PromQLError("invalid duration '" + s + "'");
    return ms;
}

NodePtr parse(const std::string& query) {
    if (core::trim(query).empty()) throw PromQLError("empty query");
    return Parser(Lexer(query).run()).parseAll();
}

std::string Node::toString() const {
    auto dur = [](int64_t ms) {
        if (ms % 3600000 == 0) return std::to_string(ms / 3600000) + "h";
        if (ms % 60000 == 0) return std::to_string(ms / 60000) + "m";
        if (ms % 1000 == 0) return std::to_string(ms / 1000) + "s";
        return std::to_string(ms) + "ms";
    };
    switch (type) {
        case NodeType::Number: return core::format("%g", number);
        case NodeType::String: return "\"" + escapeLabelValue(str) + "\"";
        case NodeType::VectorSelector:
        case NodeType::MatrixSelector: {
            std::string s = metric;
            std::vector<std::string> ms;
            for (const Matcher& m : matchers)
                if (!(m.name() == kMetricName && m.type() == MatchType::Equal && m.value() == metric)) ms.push_back(m.toString());
            if (!ms.empty() || metric.empty()) s += "{" + core::join(ms, ",") + "}";
            if (type == NodeType::MatrixSelector) s += "[" + dur(rangeMs) + "]";
            if (offsetMs) s += " offset " + dur(offsetMs);
            return s;
        }
        case NodeType::Call: {
            std::vector<std::string> a;
            for (const auto& x : args) a.push_back(x->toString());
            return op + "(" + core::join(a, ", ") + ")";
        }
        case NodeType::Aggregate: {
            std::vector<std::string> a;
            for (const auto& x : args) a.push_back(x->toString());
            std::string s = op;
            if (!grouping.empty() || without) s += std::string(without ? " without" : " by") + " (" + core::join(grouping, ", ") + ")";
            return s + " (" + core::join(a, ", ") + ")";
        }
        case NodeType::Binary: {
            std::string mod = returnBool ? " bool" : "";
            if (on || ignoring) mod += std::string(on ? " on" : " ignoring") + "(" + core::join(matchLabels, ", ") + ")";
            return args[0]->toString() + " " + op + mod + " " + args[1]->toString();
        }
        case NodeType::Unary: return "-" + args[0]->toString();
    }
    return {};
}

}  // namespace ttsdb::promql
