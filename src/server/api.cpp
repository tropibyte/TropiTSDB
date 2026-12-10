#include "server/api.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <set>

#include "core/config.h"
#include "core/strings.h"
#include "ingest/ingest.h"

namespace ttsdb {

using core::Request;
using core::Response;
using core::Value;

int64_t systemClockMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

static int64_t daysFromCivil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

int64_t parseTimeParam(const std::string& raw) {
    std::string s(core::trim(raw));
    if (s.empty()) throw std::invalid_argument("empty time");
    if (auto d = core::parseDouble(s)) {
        if (!std::isfinite(*d)) throw std::invalid_argument("invalid time '" + s + "'");
        return static_cast<int64_t>(std::llround(*d * 1000.0));
    }
    int y, mo, d, h, mi, sec;
    if (s.size() < 20 || std::sscanf(s.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &sec) != 6)
        throw std::invalid_argument("invalid time '" + s + "' (use RFC 3339 or Unix seconds)");
    size_t pos = 19;
    int64_t ms = 0;
    if (pos < s.size() && s[pos] == '.') {
        ++pos;
        int digits = 0;
        while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) {
            if (digits < 3) ms = ms * 10 + (s[pos] - '0');
            ++digits;
            ++pos;
        }
        for (; digits < 3; ++digits) ms *= 10;
    }
    int64_t offset = 0;
    std::string tz = s.substr(pos);
    if (tz == "Z" || tz == "z") offset = 0;
    else if (tz.size() == 6 && (tz[0] == '+' || tz[0] == '-') && tz[3] == ':')
        offset = (std::stoi(tz.substr(1, 2)) * 3600 + std::stoi(tz.substr(4, 2)) * 60) * (tz[0] == '-' ? -1 : 1);
    else
        throw std::invalid_argument("invalid time zone in '" + s + "'");
    int64_t secs = daysFromCivil(y, static_cast<unsigned>(mo), static_cast<unsigned>(d)) * 86400 + h * 3600 + mi * 60 + sec - offset;
    return secs * 1000 + ms;
}

int64_t parseStepParam(const std::string& s) {
    if (auto d = core::parseDouble(s)) {
        if (*d <= 0) throw std::invalid_argument("step must be positive");
        return static_cast<int64_t>(std::llround(*d * 1000.0));
    }
    int64_t ms = core::parseDurationMs(s);
    if (ms <= 0) throw std::invalid_argument("invalid step '" + s + "'");
    return ms;
}

namespace {

Response promError(int status, const std::string& type, const std::string& msg) {
    return Response::json(Value::object({{"status", "error"}, {"errorType", type}, {"error", msg}}), status);
}

Response success(Value data) { return Response::json(Value::object({{"status", "success"}, {"data", std::move(data)}})); }

// match[] selectors -> matcher lists.
std::vector<std::vector<Matcher>> selectors(const Request& req) {
    std::vector<std::vector<Matcher>> out;
    for (const std::string& m : req.queryParamAll("match[]")) {
        promql::NodePtr n = promql::parse(m);
        if (n->type != promql::NodeType::VectorSelector) throw promql::PromQLError("match[] must be a series selector: " + m);
        out.push_back(n->matchers);
    }
    return out;
}

std::string param(const Request& req, const std::string& name) {
    if (req.hasQueryParam(name)) return req.queryParam(name);
    // Form-encoded POST bodies, as Grafana sends them.
    if (core::startsWith(req.header("content-type"), "application/x-www-form-urlencoded")) {
        for (const std::string& kv : core::split(req.body, '&', true)) {
            size_t eq = kv.find('=');
            if (eq != std::string::npos && core::urlDecode(kv.substr(0, eq)) == name) return core::urlDecode(kv.substr(eq + 1));
        }
    }
    return {};
}

}  // namespace

void registerRoutes(core::Router& r, Storage& st, ApiOptions options) {
    auto opts = std::make_shared<ApiOptions>(std::move(options));
    if (!opts->clock) opts->clock = systemClockMs;
    auto guard = [](std::function<Response(Request&)> fn) {
        return [fn](Request& req) -> Response {
            try {
                return fn(req);
            } catch (const promql::PromQLError& e) {
                return promError(400, "bad_data", e.what());
            } catch (const std::invalid_argument& e) {
                return promError(400, "bad_data", e.what());
            } catch (const std::exception& e) {
                return promError(500, "internal", e.what());
            }
        };
    };

    r.get("/health", [](Request&) { return Response::text("ok\n"); });
    r.get("/-/ready", [](Request&) { return Response::text("ready\n"); });

    r.post("/api/v1/write", guard([&st, opts](Request& req) {
        Precision p = parsePrecision(req.queryParam("precision", "ns"));
        ParsedBatch batch = parseLineProtocol(req.body, p, opts->clock());
        AppendStats stats = st.appendBatch(batch.samples);
        for (const std::string& e : batch.errors) stats.errors.push_back(e);
        stats.rejected += batch.errors.size();
        return Response::json(stats.toJson(), stats.rejected && !stats.accepted ? 400 : 200);
    }));
    r.post("/api/v1/import/prometheus", guard([&st, opts](Request& req) {
        int64_t ts = req.hasQueryParam("timestamp") ? parseTimeParam(req.queryParam("timestamp")) : opts->clock();
        ParsedBatch batch = parsePrometheusText(req.body, ts);
        AppendStats stats = st.appendBatch(batch.samples);
        for (const std::string& e : batch.errors) stats.errors.push_back(e);
        stats.rejected += batch.errors.size();
        return Response::json(stats.toJson(), stats.rejected && !stats.accepted ? 400 : 200);
    }));

    auto query = guard([&st, opts](Request& req) {
        std::string q = param(req, "query");
        if (q.empty()) return promError(400, "bad_data", "missing 'query'");
        std::string time = param(req, "time");
        int64_t t = time.empty() ? opts->clock() : parseTimeParam(time);
        promql::Engine engine(st, opts->engine);
        return success(promql::Engine::toJson(engine.instant(q, t), t));
    });
    r.get("/api/v1/query", query);
    r.post("/api/v1/query", query);

    auto queryRange = guard([&st, opts](Request& req) {
        std::string q = param(req, "query");
        std::string start = param(req, "start"), end = param(req, "end"), step = param(req, "step");
        if (q.empty() || start.empty() || end.empty() || step.empty())
            return promError(400, "bad_data", "query_range needs query, start, end and step");
        promql::Engine engine(st, opts->engine);
        int64_t s = parseTimeParam(start);
        return success(promql::Engine::toJson(engine.range(q, s, parseTimeParam(end), parseStepParam(step)), s));
    });
    r.get("/api/v1/query_range", queryRange);
    r.post("/api/v1/query_range", queryRange);

    r.get("/api/v1/series", guard([&st](Request& req) {
        auto sels = selectors(req);
        if (sels.empty()) return promError(400, "bad_data", "at least one match[] is required");
        std::set<Labels> all;
        for (const auto& m : sels)
            for (const Labels& l : st.series(m)) all.insert(l);
        Value data = Value::array();
        for (const Labels& l : all) data.push(l.toJson());
        return success(data);
    }));
    r.get("/api/v1/labels", guard([&st](Request&) {
        Value data = Value::array();
        for (const std::string& n : st.labelNames()) data.push(n);
        return success(data);
    }));
    r.get("/api/v1/label/{name}/values", guard([&st](Request& req) {
        Value data = Value::array();
        for (const std::string& v : st.labelValues(req.param("name"))) data.push(v);
        return success(data);
    }));
    r.get("/api/v1/rollup", guard([&st, opts](Request& req) {
        auto sels = selectors(req);
        if (sels.size() != 1) return promError(400, "bad_data", "exactly one match[] is required");
        int64_t res = parseStepParam(req.queryParam("resolution", "5m"));
        int64_t end = req.hasQueryParam("end") ? parseTimeParam(req.queryParam("end")) : opts->clock();
        int64_t start = req.hasQueryParam("start") ? parseTimeParam(req.queryParam("start")) : end - 86400000;
        std::vector<Matcher> m = sels[0];
        std::string agg = req.queryParam("agg");
        if (!agg.empty()) m.emplace_back(kRollupLabel, agg, MatchType::Equal);
        promql::Value v;
        v.type = promql::ValueType::Matrix;
        for (auto& [labels, samples] : st.selectRollup(m, res, start, end)) v.matrix.push_back({labels, samples});
        return success(promql::Engine::toJson(v, start));
    }));
    r.get("/api/v1/status/tsdb", guard([&st](Request&) { return success(st.status()); }));
    r.post("/api/v1/admin/compact", guard([&st, opts](Request&) {
        int n = st.compact(opts->clock());
        return success(Value::object({{"blocks_written", n}}));
    }));
    r.post("/api/v1/admin/retention", guard([&st, opts](Request&) {
        int n = st.applyRetention(opts->clock());
        return success(Value::object({{"blocks_removed", n}}));
    }));
    r.get("/api/v1/format_query", guard([](Request& req) {
        return success(Value(promql::parse(req.queryParam("query"))->toString()));
    }));
}

}  // namespace ttsdb
