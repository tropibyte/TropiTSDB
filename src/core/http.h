// HTTP/1.1 server, router and a small blocking client.
//
// The server uses one accept thread and a fixed pool of worker threads; each
// worker serves one connection at a time with keep-alive. Request bodies must
// carry Content-Length (chunked request bodies are rejected with 411).
// Works with Winsock on Windows and BSD sockets elsewhere.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "core/json.h"

namespace ttsdb::core {

struct Request {
    std::string method;
    std::string target;   // raw request target, e.g. /v1/items?limit=5
    std::string path;     // decoded path without the query string
    std::string query;    // raw query string (after '?')
    std::string version = "HTTP/1.1";
    std::map<std::string, std::string> headers;  // lower-case names
    std::string body;
    std::map<std::string, std::string> params;  // path parameters from the route
    std::multimap<std::string, std::string> queryParams;
    std::string remoteAddr;

    std::string header(const std::string& lowerName, const std::string& def = {}) const;
    std::string param(const std::string& name) const;
    std::string queryParam(const std::string& name, const std::string& def = {}) const;
    std::vector<std::string> queryParamAll(const std::string& name) const;
    bool hasQueryParam(const std::string& name) const { return queryParams.count(name) != 0; }
    // Parses the body as JSON; throws JsonError. An empty body is an empty object.
    Value jsonBody() const;
};

struct Response {
    int status = 200;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;

    void setHeader(const std::string& name, const std::string& value);
    std::string header(const std::string& name) const;

    static Response json(const Value& v, int status = 200);
    static Response text(std::string body, int status = 200, const std::string& contentType = "text/plain; charset=utf-8");
    static Response error(int status, const std::string& message, const std::string& code = {});
    static Response noContent() { Response r; r.status = 204; return r; }
};

const char* statusText(int status);

// Thrown by handlers to produce an error response.
class HttpError : public std::runtime_error {
public:
    HttpError(int status, const std::string& message, std::string code = {})
        : std::runtime_error(message), status_(status), code_(std::move(code)) {}
    int status() const { return status_; }
    const std::string& code() const { return code_; }

private:
    int status_;
    std::string code_;
};

using Handler = std::function<Response(Request&)>;

// Routes "METHOD /path/{param}/..." patterns. A trailing "/*" segment matches
// the rest of the path into the parameter "*".
class Router {
public:
    void add(const std::string& method, const std::string& pattern, Handler handler);
    void get(const std::string& p, Handler h) { add("GET", p, std::move(h)); }
    void post(const std::string& p, Handler h) { add("POST", p, std::move(h)); }
    void put(const std::string& p, Handler h) { add("PUT", p, std::move(h)); }
    void del(const std::string& p, Handler h) { add("DELETE", p, std::move(h)); }

    // Dispatches the request. Unknown paths give 404, known paths with the
    // wrong method give 405, handler exceptions are turned into JSON errors.
    Response dispatch(Request& req) const;

    // Convenience for tests and tools: build a request and dispatch it.
    Response call(const std::string& method, const std::string& target, const std::string& body = {},
                  const std::map<std::string, std::string>& headers = {}) const;

private:
    struct Route {
        std::string method;
        std::vector<std::string> segments;
        Handler handler;
    };
    static bool match(const Route& r, const std::vector<std::string>& segs, std::map<std::string, std::string>& params);
    std::vector<Route> routes_;
};

// Parses the request line and headers (everything before the blank line).
// Returns false and sets *error on malformed input.
bool parseRequestHead(std::string_view head, Request& req, std::string* error);
// Splits req.target into path/query and fills queryParams.
void splitTarget(Request& req);
std::string serializeResponse(const Response& resp, bool keepAlive);

struct ServerOptions {
    std::string host = "127.0.0.1";
    uint16_t port = 8080;  // 0 picks a free port
    int threads = 4;
    size_t maxBodyBytes = 16 * 1024 * 1024;
    size_t maxHeaderBytes = 64 * 1024;
    int idleTimeoutMs = 15000;
    std::string serverName = "tropi";
};

class Server {
public:
    Server(const Router& router, ServerOptions options);
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    bool start(std::string* error = nullptr);
    void stop();
    uint16_t port() const { return boundPort_; }
    uint64_t requestsServed() const { return requests_.load(); }

private:
    void acceptLoop();
    void workerLoop();
    void serveConnection(intptr_t sock, const std::string& remote);

    const Router& router_;
    ServerOptions opts_;
    intptr_t listenSock_ = -1;
    uint16_t boundPort_ = 0;
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> requests_{0};
    std::thread acceptThread_;
    std::vector<std::thread> workers_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::pair<intptr_t, std::string>> pending_;
};

struct ClientResponse {
    int status = 0;
    std::map<std::string, std::string> headers;
    std::string body;
    std::string error;  // set when the request could not be made
    bool ok() const { return error.empty() && status >= 200 && status < 300; }
};

// One request per connection (Connection: close).
ClientResponse httpRequest(const std::string& host, uint16_t port, const std::string& method,
                           const std::string& target, const std::string& body = {},
                           const std::map<std::string, std::string>& headers = {}, int timeoutMs = 10000);

// Must be called once before using sockets on Windows; harmless elsewhere.
void initSockets();

}  // namespace ttsdb::core
