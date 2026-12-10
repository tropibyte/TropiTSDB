#include <thread>

#include "core/config.h"
#include "core/http.h"
#include "core/json.h"
#include "core/strings.h"
#include "test.h"

using namespace ttsdb::core;

TEST(core, json_round_trip) {
    Value v = Value::parse(R"({"a":1,"b":[true,false,null],"c":"x\"y\u00e9","d":-2.5,"e":{}})");
    CHECK(v.isObject());
    CHECK_EQ(v.getInt("a"), 1);
    CHECK_EQ(v.at("b").size(), size_t(3));
    CHECK_EQ(v.getString("c"), std::string("x\"y\xC3\xA9"));
    CHECK_NEAR(v.getNumber("d"), -2.5, 1e-12);
    Value again = Value::parse(v.dump());
    CHECK(again == v);
    CHECK(Value::parse(v.dump(2)) == v);
}

TEST(core, json_errors) {
    CHECK_THROWS(Value::parse("{"));
    CHECK_THROWS(Value::parse("[1,]"));
    CHECK_THROWS(Value::parse("\"\\ud800\""));
    CHECK_THROWS(Value::parse("01"));
    CHECK_THROWS(Value::parse(std::string(1000, '[')));
    CHECK_THROWS(Value::parse("{} x"));
}

TEST(core, json_numbers) {
    CHECK(Value::parse("9007199254740993").isInteger());
    CHECK_EQ(Value::parse("9007199254740993").asInt(), int64_t(9007199254740993LL));
    CHECK_EQ(Value(0.1).dump(), std::string("0.1"));
    CHECK_EQ(Value(1e300).dump(), std::string("1e+300"));
    CHECK_EQ(Value(std::string("\x01")).dump(), std::string("\"\\u0001\""));
}

TEST(core, strings) {
    CHECK_EQ(std::string(trim("  hi \n")), std::string("hi"));
    CHECK_EQ(split("a,,b", ',').size(), size_t(3));
    CHECK_EQ(split("a,,b", ',', true).size(), size_t(2));
    CHECK_EQ(urlDecode("a%20b+c"), std::string("a b c"));
    CHECK_EQ(urlDecode("100%"), std::string("100%"));
    CHECK_EQ(urlEncode("a b/c"), std::string("a%20b%2Fc"));
    CHECK(parseInt("42").value() == 42);
    CHECK(!parseInt("4x2").has_value());
    CHECK(iequals("Content-Type", "content-type"));
}

TEST(core, durations_and_config) {
    CHECK_EQ(parseDurationMs("1h30m"), int64_t(5400000));
    CHECK_EQ(parseDurationMs("250ms"), int64_t(250));
    CHECK_EQ(parseDurationMs("2w"), int64_t(14) * 86400000);
    CHECK_EQ(parseDurationMs("5x"), int64_t(-1));
    Config c;
    c.loadString("top = 1\n[server]\nport = 9000 \n# comment\nname = \"x y\"\n");
    CHECK_EQ(c.getInt("top"), int64_t(1));
    CHECK_EQ(c.getInt("server.port"), int64_t(9000));
    CHECK_EQ(c.getString("server.name"), std::string("x y"));
}

TEST(core, router) {
    Router r;
    r.get("/items/{id}", [](Request& req) { return Response::json(Value::object({{"id", req.param("id")}})); });
    r.post("/items", [](Request& req) { return Response::json(req.jsonBody(), 201); });
    r.get("/files/*", [](Request& req) { return Response::text(req.param("*")); });
    CHECK_EQ(r.call("GET", "/items/a%20b").status, 200);
    CHECK_EQ(Value::parse(r.call("GET", "/items/a%20b").body).getString("id"), std::string("a b"));
    CHECK_EQ(r.call("DELETE", "/items/1").status, 405);
    CHECK_EQ(r.call("GET", "/nothing").status, 404);
    CHECK_EQ(r.call("POST", "/items", "{bad").status, 400);
    CHECK_EQ(r.call("GET", "/files/a/b/c").body, std::string("a/b/c"));
}

TEST(core, request_head) {
    Request req;
    std::string err;
    CHECK(parseRequestHead("GET /x?a=1&b=two%20words&a=3 HTTP/1.1\r\nHost: h\r\nX-A: 1\r\nx-a: 2\r\n", req, &err));
    CHECK_EQ(req.path, std::string("/x"));
    CHECK_EQ(req.queryParamAll("a").size(), size_t(2));
    CHECK_EQ(req.queryParam("b"), std::string("two words"));
    CHECK_EQ(req.header("x-a"), std::string("1, 2"));
    Request bad;
    CHECK(!parseRequestHead("GARBAGE\r\n", bad, &err));
}

TEST(core, server_smoke) {
    Router r;
    r.post("/echo", [](Request& req) { return Response::text(req.body); });
    ServerOptions opts;
    opts.port = 0;
    opts.threads = 2;
    Server s(r, opts);
    std::string err;
    REQUIRE(s.start(&err));
    ClientResponse resp = httpRequest("127.0.0.1", s.port(), "POST", "/echo", "hello");
    CHECK(resp.ok());
    CHECK_EQ(resp.body, std::string("hello"));
    ClientResponse missing = httpRequest("127.0.0.1", s.port(), "GET", "/none");
    CHECK_EQ(missing.status, 404);
    s.stop();
}
