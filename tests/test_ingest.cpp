#include <cmath>

#include "ingest/ingest.h"
#include "test.h"

using namespace ttsdb;

TEST(ingest, line_protocol_basics) {
    ParsedBatch b = parseLineProtocol(
        "cpu,host=server01,region=us-west usage_idle=92.5,usage_user=3i 1700000000000000000\n"
        "# comment\n"
        "\n"
        "mem value=1024u 1700000000000000000\n"
        "status,host=a up=true,msg=\"all good, really\" 1700000000000000000\n",
        Precision::Nanoseconds, 0);
    CHECK(b.errors.empty());
    REQUIRE(b.samples.size() == 4);
    CHECK_EQ(b.samples[0].first.metricName(), std::string("cpu_usage_idle"));
    CHECK_EQ(b.samples[0].first.get("region"), std::string("us-west"));
    CHECK_EQ(b.samples[0].second.t, int64_t(1'700'000'000'000));
    CHECK_EQ(b.samples[1].second.v, 3.0);
    CHECK_EQ(b.samples[2].first.metricName(), std::string("mem"));
    CHECK_EQ(b.samples[3].first.metricName(), std::string("status_up"));
    CHECK_EQ(b.samples[3].second.v, 1.0);
}

TEST(ingest, line_protocol_escapes_and_precision) {
    ParsedBatch b = parseLineProtocol("disk\\ io,path=/var/log,dev=sd\\,a reads=5 1700000000\n", Precision::Seconds, 0);
    REQUIRE(b.samples.size() == 1);
    CHECK_EQ(b.samples[0].first.metricName(), std::string("disk_io_reads"));
    CHECK_EQ(b.samples[0].first.get("dev"), std::string("sd,a"));
    CHECK_EQ(b.samples[0].second.t, int64_t(1'700'000'000'000));
    ParsedBatch now = parseLineProtocol("m value=1", Precision::Nanoseconds, 42);
    REQUIRE(now.samples.size() == 1);
    CHECK_EQ(now.samples[0].second.t, int64_t(42));
    ParsedBatch us = parseLineProtocol("m value=1 5000000", Precision::Microseconds, 0);
    CHECK_EQ(us.samples[0].second.t, int64_t(5000));
}

TEST(ingest, line_protocol_errors) {
    ParsedBatch b = parseLineProtocol("good value=1 1\nbad\nworse value=abc 1\n,tag=x value=1\n", Precision::Milliseconds, 0);
    CHECK_EQ(b.samples.size(), size_t(1));
    CHECK_EQ(b.errors.size(), size_t(3));
    CHECK_THROWS(parseLineProtocol("bad", Precision::Milliseconds, 0, true));
    CHECK_THROWS(parsePrecision("weeks"));
}

TEST(ingest, prometheus_text) {
    ParsedBatch b = parsePrometheusText(
        "# HELP http_requests_total Requests.\n"
        "# TYPE http_requests_total counter\n"
        "http_requests_total{method=\"post\",code=\"200\"} 1027 1395066363000\n"
        "http_requests_total{method=\"post\",code=\"400\"}    3 1395066363000\n"
        "msg{text=\"say \\\"hi\\\"\\nbye\"} 1\n"
        "up 1\n"
        "temp NaN\n"
        "big +Inf\n",
        99);
    CHECK(b.errors.empty());
    REQUIRE(b.samples.size() == 6);
    CHECK_EQ(b.samples[0].first.get("code"), std::string("200"));
    CHECK_EQ(b.samples[0].second.t, int64_t(1395066363000));
    CHECK_EQ(b.samples[2].first.get("text"), std::string("say \"hi\"\nbye"));
    CHECK_EQ(b.samples[3].second.t, int64_t(99));
    CHECK(std::isnan(b.samples[4].second.v));
    CHECK(std::isinf(b.samples[5].second.v));
    ParsedBatch bad = parsePrometheusText("9x 1\nm{a=1} 2\nm{a=\"1\" 3\n", 0);
    CHECK_EQ(bad.errors.size(), size_t(3));
}

TEST(ingest, sanitize) {
    CHECK_EQ(sanitizeName("disk io", true), std::string("disk_io"));
    CHECK_EQ(sanitizeName("1st", false), std::string("_1st"));
    CHECK_EQ(sanitizeName("a:b", true), std::string("a:b"));
    CHECK_EQ(sanitizeName("a:b", false), std::string("a_b"));
}
