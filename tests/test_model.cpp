#include "model/labels.h"
#include "test.h"

using namespace ttsdb;

TEST(model, labels_sorted_and_deduplicated) {
    Labels l{{"job", "api"}, {"__name__", "up"}, {"env", ""}, {"job", "web"}};
    REQUIRE(l.size() == 2);
    CHECK_EQ(l.pairs()[0].first, std::string("__name__"));
    CHECK_EQ(l.get("job"), std::string("web"));
    CHECK_EQ(l.get("env"), std::string(""));
    CHECK(!l.has("env"));
    CHECK_EQ(l.metricName(), std::string("up"));
    CHECK_EQ(l.toString(), std::string("up{job=\"web\"}"));
    CHECK_EQ((Labels{{"__name__", "x"}}.toString()), std::string("x"));
    CHECK_EQ(Labels({{"a", "q\"\\"}}).toString(), std::string("{a=\"q\\\"\\\\\"}"));
}

TEST(model, label_operations) {
    Labels l{{"__name__", "http_requests_total"}, {"code", "200"}, {"job", "api"}, {"instance", "a:1"}};
    CHECK_EQ(l.withoutName().size(), size_t(3));
    CHECK_EQ(l.only({"job", "code"}).size(), size_t(2));
    CHECK_EQ(l.without({"instance"}).size(), size_t(3));
    CHECK_EQ(l.with("code", "500").get("code"), std::string("500"));
    CHECK(!l.with("code", "").has("code"));
    CHECK(l.hash() == Labels(l.pairs()).hash());
    CHECK(l.hash() != l.with("code", "201").hash());
    CHECK(Labels::fromJson(l.toJson()) == l);
}

TEST(model, names) {
    CHECK(validMetricName("node_cpu:rate5m"));
    CHECK(!validMetricName("9lives"));
    CHECK(!validMetricName("a-b"));
    CHECK(validLabelName("_private"));
    CHECK(!validLabelName("a:b"));
}

TEST(model, matchers) {
    Matcher eq("job", "api", MatchType::Equal);
    CHECK(eq.matches("api"));
    CHECK(!eq.matches("apis"));
    Matcher ne("job", "api", MatchType::NotEqual);
    CHECK(ne.matches(""));
    Matcher re("job", "api|web", MatchType::Regex);
    CHECK(re.matches("api"));
    CHECK(re.matches("web"));
    CHECK(!re.matches("db"));
    Matcher nre("code", "5.*", MatchType::NotRegex);
    CHECK(nre.matches("200"));
    CHECK(!nre.matches("503"));
    CHECK_THROWS(Matcher("x", "(", MatchType::Regex));
    CHECK_EQ(re.toString(), std::string("job=~\"api|web\""));
}
