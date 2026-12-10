#include <cmath>

#include "promql/promql.h"
#include "test.h"

using namespace ttsdb;
using namespace ttsdb::promql;

namespace {

Labels L(const char* name, std::initializer_list<std::pair<std::string, std::string>> extra = {}) {
    std::vector<std::pair<std::string, std::string>> p(extra);
    p.emplace_back(kMetricName, name);
    return Labels(std::move(p));
}

// Samples every 15 s starting at 5 s, so no sample sits on a window edge
// for evaluation times that are multiples of 15 s.
struct Fixture {
    Storage st;
    Fixture() {
        st.open();
        for (int i = 0; i < 40; ++i) {
            int64_t t = 5'000 + i * 15'000LL;
            st.append(L("requests_total", {{"job", "api"}, {"instance", "a"}}), t, 10.0 * i);
            st.append(L("requests_total", {{"job", "api"}, {"instance", "b"}}), t, 20.0 * i);
            st.append(L("requests_total", {{"job", "web"}, {"instance", "c"}}), t, 5.0 * i);
            st.append(L("temperature", {{"room", "kitchen"}}), t, 20 + (i % 5));
        }
    }
    Value q(const std::string& query, int64_t tMs) { return Engine(st).instant(query, tMs); }
    double scalar(const std::string& query, int64_t tMs) {
        Value v = q(query, tMs);
        if (v.type == ValueType::Scalar) return v.scalar;
        if (v.vector.size() != 1) return NAN;
        return v.vector[0].v;
    }
};

}  // namespace

TEST(promql, parse_and_format) {
    CHECK_EQ(parse("sum by (job) (rate(http_requests_total{code=~\"5..\"}[5m]))")->toString(),
             std::string("sum by (job) (rate(http_requests_total{code=~\"5..\"}[5m]))"));
    CHECK_EQ(parse("a + b * c")->toString(), std::string("a + b * c"));
    NodePtr pow = parse("2 ^ 3 ^ 2");
    CHECK_EQ(pow->args[1]->type, NodeType::Binary);  // right associative
    CHECK_EQ(parse("x offset 1h")->offsetMs, int64_t(3600000));
    CHECK_EQ(parse("x[1h30m]")->rangeMs, int64_t(5400000));
    CHECK_EQ(parse("topk(3, x)")->args.size(), size_t(2));
    CHECK_EQ(parse("sum(x) without (instance)")->without, true);
    CHECK_EQ(parse("a > bool on(job) b")->returnBool, true);
    CHECK_EQ(parseDuration("250ms"), int64_t(250));
    for (const char* bad : {"", "sum(", "x[5m", "rate(x[5m]", "unknownfn(x)", "x{a=b}", "{}", "x[5m][5m]", "1 +", "topk(x)", "'open"})
        CHECK_THROWS(parse(bad));
}

TEST(promql, selectors_and_lookback) {
    Fixture f;
    Value v = f.q("requests_total", 60'000);
    CHECK_EQ(v.vector.size(), size_t(3));
    CHECK_EQ(f.q("requests_total{job=\"api\"}", 60'000).vector.size(), size_t(2));
    CHECK_EQ(f.q("requests_total{job=~\"api|web\",instance!=\"b\"}", 60'000).vector.size(), size_t(2));
    CHECK_EQ(f.scalar("requests_total{instance=\"a\"}", 60'000), 30.0);   // sample at 50 s
    CHECK_EQ(f.scalar("requests_total{instance=\"a\"} offset 30s", 60'000), 10.0);
    CHECK_EQ(f.q("requests_total", 5'000 + 39 * 15'000 + 400'000).vector.size(), size_t(0));  // beyond lookback
}

TEST(promql, range_functions) {
    Fixture f;
    // Window (0, 60s]: samples at 5, 20, 35, 50 s.
    CHECK_EQ(f.scalar("count_over_time(requests_total{instance=\"a\"}[1m])", 60'000), 4.0);
    CHECK_EQ(f.scalar("increase(requests_total{instance=\"a\"}[1m])", 60'000), 30.0);
    CHECK_NEAR(f.scalar("rate(requests_total{instance=\"a\"}[1m])", 60'000), 30.0 / 45.0, 1e-9);
    CHECK_NEAR(f.scalar("irate(requests_total{instance=\"a\"}[1m])", 60'000), 10.0 / 15.0, 1e-9);
    CHECK_EQ(f.scalar("delta(temperature[1m])", 60'000), 3.0);
    CHECK_EQ(f.scalar("max_over_time(temperature[1m])", 60'000), 23.0);
    CHECK_EQ(f.scalar("min_over_time(temperature[1m])", 60'000), 20.0);
    CHECK_EQ(f.scalar("sum_over_time(temperature[1m])", 60'000), 86.0);
    CHECK_EQ(f.scalar("avg_over_time(temperature[1m])", 60'000), 21.5);
    CHECK_EQ(f.scalar("last_over_time(temperature[1m])", 60'000), 23.0);
    CHECK_EQ(f.scalar("changes(temperature[2m])", 120'000), 7.0);
    CHECK_EQ(f.scalar("resets(temperature[2m])", 120'000), 1.0);
    Value r = f.q("rate(requests_total[1m])", 60'000);
    REQUIRE(r.vector.size() == 3);
    CHECK(!r.vector[0].labels.has(kMetricName));
    CHECK_THROWS(f.q("rate(requests_total)", 60'000));
}

TEST(promql, aggregations) {
    Fixture f;
    CHECK_EQ(f.scalar("sum(requests_total)", 60'000), 30.0 + 60.0 + 15.0);
    Value byJob = f.q("sum by (job) (requests_total)", 60'000);
    REQUIRE(byJob.vector.size() == 2);
    CHECK_EQ(byJob.vector[0].labels.get("job"), std::string("api"));
    CHECK_EQ(byJob.vector[0].v, 90.0);
    CHECK_EQ(f.q("sum without (instance) (requests_total)", 60'000).vector.size(), size_t(2));
    CHECK_EQ(f.scalar("count(requests_total)", 60'000), 3.0);
    CHECK_EQ(f.scalar("max(requests_total)", 60'000), 60.0);
    CHECK_EQ(f.scalar("min(requests_total)", 60'000), 15.0);
    CHECK_EQ(f.scalar("avg(requests_total)", 60'000), 35.0);
    Value top = f.q("topk(2, requests_total)", 60'000);
    REQUIRE(top.vector.size() == 2);
    CHECK_EQ(top.vector[0].labels.get("instance"), std::string("b"));
    CHECK(top.vector[0].labels.has(kMetricName));
    CHECK_EQ(f.q("bottomk(1, requests_total)", 60'000).vector[0].labels.get("instance"), std::string("c"));
    CHECK_EQ(f.scalar("quantile(0.5, requests_total)", 60'000), 30.0);
    CHECK_NEAR(f.scalar("stddev(requests_total)", 60'000), std::sqrt(((5.0 * 5) + 25.0 * 25 + 20.0 * 20) / 3.0), 1e-9);
    CHECK_EQ(f.scalar("group(requests_total)", 60'000), 1.0);
}

TEST(promql, binary_operators) {
    Fixture f;
    CHECK_EQ(f.scalar("1 + 2 * 3", 0), 7.0);
    CHECK_EQ(f.scalar("2 ^ 3 ^ 2", 0), 512.0);
    CHECK_EQ(f.scalar("-2 ^ 2", 0), -4.0);
    CHECK_EQ(f.scalar("10 % 4", 0), 2.0);
    CHECK_EQ(f.scalar("1 > bool 2", 0), 0.0);
    CHECK_THROWS(f.q("1 > 2", 0));
    Value scaled = f.q("requests_total{job=\"web\"} * 2", 60'000);
    REQUIRE(scaled.vector.size() == 1);
    CHECK_EQ(scaled.vector[0].v, 30.0);
    CHECK(!scaled.vector[0].labels.has(kMetricName));
    CHECK_EQ(f.q("requests_total > 20", 60'000).vector.size(), size_t(2));
    CHECK_EQ(f.q("requests_total > bool 20", 60'000).vector.size(), size_t(3));
    Value ratio = f.q("requests_total{instance=\"b\"} / on(job) requests_total{instance=\"a\"}", 60'000);
    REQUIRE(ratio.vector.size() == 1);
    CHECK_EQ(ratio.vector[0].v, 2.0);
    CHECK_EQ(f.q("requests_total / requests_total", 60'000).vector.size(), size_t(3));
    CHECK_THROWS(f.q("requests_total / on(job) requests_total", 60'000));  // many-to-many
    CHECK_EQ(f.q("requests_total and requests_total{job=\"web\"}", 60'000).vector.size(), size_t(1));
    CHECK_EQ(f.q("requests_total unless requests_total{job=\"web\"}", 60'000).vector.size(), size_t(2));
    CHECK_EQ(f.q("requests_total{job=\"web\"} or temperature", 60'000).vector.size(), size_t(2));
}

TEST(promql, functions) {
    Fixture f;
    CHECK_EQ(f.scalar("time()", 60'000), 60.0);
    CHECK_EQ(f.scalar("abs(vector(-3))", 0), 3.0);
    CHECK_EQ(f.scalar("round(vector(2.46), 0.1)", 0), 2.5);
    CHECK_EQ(f.scalar("clamp_max(requests_total{instance=\"b\"}, 50)", 60'000), 50.0);
    CHECK_EQ(f.scalar("clamp_min(requests_total{instance=\"c\"}, 50)", 60'000), 50.0);
    CHECK_EQ(f.scalar("scalar(requests_total{instance=\"a\"})", 60'000), 30.0);
    CHECK(std::isnan(f.scalar("scalar(requests_total)", 60'000)));
    Value absent = f.q("absent(nonexistent{job=\"x\"})", 60'000);
    REQUIRE(absent.vector.size() == 1);
    CHECK_EQ(absent.vector[0].labels.get("job"), std::string("x"));
    CHECK(f.q("absent(requests_total)", 60'000).vector.empty());
    Value sorted = f.q("sort_desc(requests_total)", 60'000);
    CHECK_EQ(sorted.vector[0].labels.get("instance"), std::string("b"));
    CHECK_EQ(f.scalar("timestamp(requests_total{instance=\"a\"})", 60'000), 50.0);
    CHECK_EQ(f.scalar("sqrt(vector(16))", 0), 4.0);
}

TEST(promql, range_query) {
    Fixture f;
    Value m = Engine(f.st).range("requests_total{instance=\"a\"} / 10", 60'000, 120'000, 15'000);
    REQUIRE(m.type == ValueType::Matrix);
    REQUIRE(m.matrix.size() == 1);
    REQUIRE(m.matrix[0].points.size() == 5);
    CHECK_EQ(m.matrix[0].points[0].v, 3.0);
    CHECK_EQ(m.matrix[0].points[4].v, 7.0);
    Value s = Engine(f.st).range("time()", 0, 30'000, 15'000);
    REQUIRE(s.matrix.size() == 1);
    CHECK_EQ(s.matrix[0].points.size(), size_t(3));
    CHECK_THROWS(Engine(f.st).range("x", 10, 0, 1));
    CHECK_THROWS(Engine(f.st).range("x", 0, 10, 0));
    CHECK_THROWS(Engine(f.st).range("x[1m]", 0, 10, 1));
}

TEST(promql, json_format) {
    Fixture f;
    core::Value j = Engine::toJson(f.q("requests_total{instance=\"a\"}", 60'000), 60'000);
    CHECK_EQ(j.getString("resultType"), std::string("vector"));
    CHECK_EQ(j.at("result")[0].at("value")[1].asString(), std::string("30"));
    CHECK_EQ(j.at("result")[0].at("metric").getString("instance"), std::string("a"));
    CHECK_EQ(Engine::formatValue(0.1), std::string("0.1"));
    CHECK_EQ(Engine::formatValue(NAN), std::string("NaN"));
    CHECK_EQ(Engine::formatValue(-INFINITY), std::string("-Inf"));
    core::Value s = Engine::toJson(f.q("1.5", 1'500), 1'500);
    CHECK_EQ(s.getString("resultType"), std::string("scalar"));
    CHECK_EQ(s.at("result")[0].asNumber(), 1.5);
}
