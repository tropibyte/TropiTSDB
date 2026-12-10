#include "server/api.h"
#include "test.h"

using namespace ttsdb;
using core::Value;

namespace {
struct Fixture {
    Storage st;
    core::Router router;
    int64_t now = 1'700'000'100'000;
    Fixture() {
        st.open();
        ApiOptions o;
        o.clock = [this] { return now; };
        registerRoutes(router, st, o);
    }
    Value call(const std::string& method, const std::string& target, const std::string& body = {}, int expect = 0) {
        core::Response r = router.call(method, target, body);
        if (expect) CHECK_EQ(r.status, expect);
        return r.body.empty() ? Value() : Value::parse(r.body);
    }
};
}  // namespace

TEST(api, write_and_query) {
    Fixture f;
    Value w = f.call("POST", "/api/v1/write?precision=ms",
                     "cpu,host=a usage=10 1700000000000\ncpu,host=a usage=20 1700000060000\ncpu,host=b usage=5 1700000060000\n",
                     200);
    CHECK_EQ(w.getInt("accepted"), int64_t(3));
    Value q = f.call("GET", "/api/v1/query?query=sum(cpu_usage)&time=1700000060", {}, 200);
    CHECK_EQ(q.getString("status"), std::string("success"));
    CHECK_EQ(q.at("data").at("result")[0].at("value")[1].asString(), std::string("25"));
    Value r = f.call("GET", "/api/v1/query_range?query=cpu_usage%7Bhost%3D%22a%22%7D&start=1700000000&end=1700000060&step=30s", {}, 200);
    CHECK_EQ(r.at("data").getString("resultType"), std::string("matrix"));
    CHECK_EQ(r.at("data").at("result")[0].at("values").size(), size_t(3));
    Value form = f.call("POST", "/api/v1/query", {}, 400);
    CHECK_EQ(form.getString("errorType"), std::string("bad_data"));
    core::Response post = f.router.call("POST", "/api/v1/query", "query=count(cpu_usage)&time=1700000060",
                                        {{"Content-Type", "application/x-www-form-urlencoded"}});
    CHECK_EQ(post.status, 200);
    CHECK_EQ(Value::parse(post.body).at("data").at("result")[0].at("value")[1].asString(), std::string("2"));
}

TEST(api, metadata_endpoints) {
    Fixture f;
    f.call("POST", "/api/v1/import/prometheus?timestamp=1700000000",
           "up{job=\"api\",instance=\"x\"} 1\nup{job=\"db\",instance=\"y\"} 0\n", 200);
    Value series = f.call("GET", "/api/v1/series?match[]=up%7Bjob%3D%22api%22%7D", {}, 200);
    CHECK_EQ(series.at("data").size(), size_t(1));
    Value labels = f.call("GET", "/api/v1/labels", {}, 200);
    CHECK_EQ(labels.at("data").size(), size_t(3));
    Value values = f.call("GET", "/api/v1/label/job/values", {}, 200);
    CHECK_EQ(values.at("data").size(), size_t(2));
    f.call("GET", "/api/v1/series", {}, 400);
    f.call("GET", "/api/v1/query?query=sum(", {}, 400);
    Value status = f.call("GET", "/api/v1/status/tsdb", {}, 200);
    CHECK_EQ(status.at("data").at("head").getInt("series"), int64_t(2));
    Value fmt = f.call("GET", "/api/v1/format_query?query=sum%20by(job)(up)", {}, 200);
    CHECK_EQ(fmt.at("data").asString(), std::string("sum by (job) (up)"));
}

TEST(api, time_parsing) {
    CHECK_EQ(parseTimeParam("1700000000"), int64_t(1'700'000'000'000));
    CHECK_EQ(parseTimeParam("1700000000.25"), int64_t(1'700'000'000'250));
    CHECK_EQ(parseTimeParam("2023-11-14T22:13:20Z"), int64_t(1'700'000'000'000));
    CHECK_EQ(parseTimeParam("2023-11-14T22:13:20.5Z"), int64_t(1'700'000'000'500));
    CHECK_EQ(parseTimeParam("2023-11-15T00:13:20+02:00"), int64_t(1'700'000'000'000));
    CHECK_THROWS(parseTimeParam("yesterday"));
    CHECK_EQ(parseStepParam("15s"), int64_t(15'000));
    CHECK_EQ(parseStepParam("0.5"), int64_t(500));
    CHECK_THROWS(parseStepParam("-1"));
}
