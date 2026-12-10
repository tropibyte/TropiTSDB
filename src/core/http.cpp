#include "core/http.h"

#include <algorithm>
#include <cstring>

#include "core/log.h"
#include "core/strings.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
static constexpr socket_t kBadSocket = INVALID_SOCKET;
static void closeSocket(socket_t s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using socket_t = int;
static constexpr socket_t kBadSocket = -1;
static void closeSocket(socket_t s) { ::close(s); }
#endif

namespace ttsdb::core {

namespace {

socket_t toSock(intptr_t s) { return static_cast<socket_t>(s); }

void setTimeouts(socket_t s, int ms) {
#ifdef _WIN32
    DWORD tv = static_cast<DWORD>(ms);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof tv);
#else
    timeval tv{};
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#endif
}

bool sendAll(socket_t s, std::string_view data) {
    size_t sent = 0;
    while (sent < data.size()) {
        int chunk = static_cast<int>(std::min<size_t>(data.size() - sent, 1 << 20));
#ifdef _WIN32
        int n = ::send(s, data.data() + sent, chunk, 0);
#else
        ssize_t n = ::send(s, data.data() + sent, static_cast<size_t>(chunk), MSG_NOSIGNAL);
#endif
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

// Reads more bytes into buf; returns false on EOF, error or timeout.
bool recvSome(socket_t s, std::string& buf) {
    char tmp[16384];
#ifdef _WIN32
    int n = ::recv(s, tmp, sizeof tmp, 0);
#else
    ssize_t n = ::recv(s, tmp, sizeof tmp, 0);
#endif
    if (n <= 0) return false;
    buf.append(tmp, static_cast<size_t>(n));
    return true;
}

std::vector<std::string> pathSegments(std::string_view path) {
    std::vector<std::string> segs;
    for (auto& p : split(path, '/', true)) segs.push_back(urlDecode(p, false));
    return segs;
}

std::once_flag g_sockInit;

}  // namespace

void initSockets() {
    std::call_once(g_sockInit, [] {
#ifdef _WIN32
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
#endif
    });
}

// ------------------------------------------------------------------ Request

std::string Request::header(const std::string& lowerName, const std::string& def) const {
    auto it = headers.find(lowerName);
    return it == headers.end() ? def : it->second;
}

std::string Request::param(const std::string& name) const {
    auto it = params.find(name);
    return it == params.end() ? std::string() : it->second;
}

std::string Request::queryParam(const std::string& name, const std::string& def) const {
    auto it = queryParams.find(name);
    return it == queryParams.end() ? def : it->second;
}

std::vector<std::string> Request::queryParamAll(const std::string& name) const {
    std::vector<std::string> out;
    auto range = queryParams.equal_range(name);
    for (auto it = range.first; it != range.second; ++it) out.push_back(it->second);
    return out;
}

Value Request::jsonBody() const {
    if (trim(body).empty()) return Value::object();
    return Value::parse(body);
}

// ----------------------------------------------------------------- Response

void Response::setHeader(const std::string& name, const std::string& value) {
    for (auto& h : headers) {
        if (iequals(h.first, name)) {
            h.second = value;
            return;
        }
    }
    headers.emplace_back(name, value);
}

std::string Response::header(const std::string& name) const {
    for (const auto& h : headers)
        if (iequals(h.first, name)) return h.second;
    return {};
}

Response Response::json(const Value& v, int status) {
    Response r;
    r.status = status;
    r.body = v.dump();
    r.body.push_back('\n');
    r.setHeader("Content-Type", "application/json");
    return r;
}

Response Response::text(std::string body, int status, const std::string& contentType) {
    Response r;
    r.status = status;
    r.body = std::move(body);
    r.setHeader("Content-Type", contentType);
    return r;
}

Response Response::error(int status, const std::string& message, const std::string& code) {
    Value err = Value::object();
    err.set("status", status);
    err.set("error", code.empty() ? std::string(statusText(status)) : code);
    err.set("message", message);
    return json(Value::object({{"error", err}}), status);
}

const char* statusText(int status) {
    switch (status) {
        case 200: return "OK";
        case 201: return "Created";
        case 202: return "Accepted";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 402: return "Payment Required";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 411: return "Length Required";
        case 413: return "Payload Too Large";
        case 422: return "Unprocessable Entity";
        case 429: return "Too Many Requests";
        case 431: return "Request Header Fields Too Large";
        case 500: return "Internal Server Error";
        case 501: return "Not Implemented";
        case 503: return "Service Unavailable";
        default: return "Unknown";
    }
}

// ------------------------------------------------------------------- Router

void Router::add(const std::string& method, const std::string& pattern, Handler handler) {
    Route r;
    r.method = method;
    r.segments = split(pattern, '/', true);
    r.handler = std::move(handler);
    routes_.push_back(std::move(r));
}

bool Router::match(const Route& r, const std::vector<std::string>& segs, std::map<std::string, std::string>& params) {
    size_t n = r.segments.size();
    bool wildcard = n > 0 && r.segments.back() == "*";
    if (wildcard) {
        if (segs.size() < n - 1) return false;
    } else if (segs.size() != n) {
        return false;
    }
    for (size_t i = 0; i < n; ++i) {
        const std::string& p = r.segments[i];
        if (wildcard && i == n - 1) {
            std::vector<std::string> rest(segs.begin() + static_cast<long>(i), segs.end());
            params["*"] = join(rest, "/");
            return true;
        }
        if (p.size() >= 2 && p.front() == '{' && p.back() == '}') {
            params[p.substr(1, p.size() - 2)] = segs[i];
        } else if (p != segs[i]) {
            return false;
        }
    }
    return true;
}

Response Router::dispatch(Request& req) const {
    std::vector<std::string> segs = pathSegments(req.path);
    bool pathMatched = false;
    for (const Route& r : routes_) {
        std::map<std::string, std::string> params;
        if (!match(r, segs, params)) continue;
        pathMatched = true;
        if (r.method != req.method && !(req.method == "HEAD" && r.method == "GET")) continue;
        req.params = std::move(params);
        try {
            Response resp = r.handler(req);
            if (req.method == "HEAD") resp.body.clear();
            return resp;
        } catch (const HttpError& e) {
            return Response::error(e.status(), e.what(), e.code());
        } catch (const JsonError& e) {
            return Response::error(400, std::string("invalid JSON: ") + e.what(), "invalid_json");
        } catch (const std::invalid_argument& e) {
            return Response::error(400, e.what(), "invalid_request");
        } catch (const std::out_of_range& e) {
            return Response::error(404, e.what(), "not_found");
        } catch (const std::exception& e) {
            logError("http", std::string("handler failed: ") + e.what());
            return Response::error(500, e.what(), "internal_error");
        }
    }
    if (pathMatched) return Response::error(405, "method not allowed for " + req.path);
    return Response::error(404, "no route for " + req.path);
}

Response Router::call(const std::string& method, const std::string& target, const std::string& body,
                      const std::map<std::string, std::string>& headers) const {
    Request req;
    req.method = method;
    req.target = target;
    req.body = body;
    for (const auto& h : headers) req.headers[toLower(h.first)] = h.second;
    splitTarget(req);
    return dispatch(req);
}

// ---------------------------------------------------------------- parsing

void splitTarget(Request& req) {
    std::string_view t = req.target;
    size_t q = t.find('?');
    std::string_view rawPath = q == std::string_view::npos ? t : t.substr(0, q);
    req.query = q == std::string_view::npos ? std::string() : std::string(t.substr(q + 1));
    req.path = std::string(rawPath);
    req.queryParams.clear();
    for (const std::string& kv : split(req.query, '&', true)) {
        size_t eq = kv.find('=');
        if (eq == std::string::npos) req.queryParams.emplace(urlDecode(kv), "");
        else req.queryParams.emplace(urlDecode(kv.substr(0, eq)), urlDecode(kv.substr(eq + 1)));
    }
}

bool parseRequestHead(std::string_view head, Request& req, std::string* error) {
    auto fail = [&](const char* msg) {
        if (error) *error = msg;
        return false;
    };
    size_t lineEnd = head.find("\r\n");
    std::string_view requestLine = head.substr(0, lineEnd);
    size_t sp1 = requestLine.find(' ');
    size_t sp2 = sp1 == std::string_view::npos ? sp1 : requestLine.find(' ', sp1 + 1);
    if (sp1 == std::string_view::npos || sp2 == std::string_view::npos) return fail("malformed request line");
    req.method = std::string(requestLine.substr(0, sp1));
    req.target = std::string(requestLine.substr(sp1 + 1, sp2 - sp1 - 1));
    req.version = std::string(requestLine.substr(sp2 + 1));
    if (req.method.empty() || req.target.empty() || req.target.front() != '/') return fail("malformed request line");
    if (!startsWith(req.version, "HTTP/1.")) return fail("unsupported HTTP version");
    size_t pos = lineEnd == std::string_view::npos ? head.size() : lineEnd + 2;
    while (pos < head.size()) {
        size_t e = head.find("\r\n", pos);
        if (e == std::string_view::npos) e = head.size();
        std::string_view line = head.substr(pos, e - pos);
        pos = e + 2;
        if (line.empty()) break;
        size_t colon = line.find(':');
        if (colon == std::string_view::npos || colon == 0) return fail("malformed header");
        std::string name = toLower(trim(line.substr(0, colon)));
        std::string value(trim(line.substr(colon + 1)));
        auto it = req.headers.find(name);
        if (it != req.headers.end()) it->second += ", " + value;
        else req.headers.emplace(std::move(name), std::move(value));
    }
    splitTarget(req);
    return true;
}

std::string serializeResponse(const Response& resp, bool keepAlive) {
    std::string out = format("HTTP/1.1 %d %s\r\n", resp.status, statusText(resp.status));
    bool hasType = false;
    for (const auto& h : resp.headers) {
        if (iequals(h.first, "content-length") || iequals(h.first, "connection")) continue;
        if (iequals(h.first, "content-type")) hasType = true;
        out += h.first + ": " + h.second + "\r\n";
    }
    if (!hasType && !resp.body.empty()) out += "Content-Type: text/plain; charset=utf-8\r\n";
    out += "Content-Length: " + std::to_string(resp.body.size()) + "\r\n";
    out += keepAlive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n";
    out += resp.body;
    return out;
}

// ------------------------------------------------------------------- Server

Server::Server(const Router& router, ServerOptions options) : router_(router), opts_(std::move(options)) {}

Server::~Server() { stop(); }

bool Server::start(std::string* error) {
    initSockets();
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    addrinfo* res = nullptr;
    std::string portStr = std::to_string(opts_.port);
    if (getaddrinfo(opts_.host.empty() ? nullptr : opts_.host.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
        if (error) *error = "cannot resolve " + opts_.host;
        return false;
    }
    socket_t s = ::socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == kBadSocket) {
        freeaddrinfo(res);
        if (error) *error = "socket() failed";
        return false;
    }
    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof yes);
    if (::bind(s, res->ai_addr, static_cast<int>(res->ai_addrlen)) != 0 || ::listen(s, 128) != 0) {
        freeaddrinfo(res);
        closeSocket(s);
        if (error) *error = "cannot listen on " + opts_.host + ":" + portStr;
        return false;
    }
    freeaddrinfo(res);
    sockaddr_storage addr{};
    socklen_t len = sizeof addr;
    getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len);
    if (addr.ss_family == AF_INET) boundPort_ = ntohs(reinterpret_cast<sockaddr_in*>(&addr)->sin_port);
    else boundPort_ = ntohs(reinterpret_cast<sockaddr_in6*>(&addr)->sin6_port);
    listenSock_ = static_cast<intptr_t>(s);
    running_ = true;
    int n = std::max(1, opts_.threads);
    for (int i = 0; i < n; ++i) workers_.emplace_back([this] { workerLoop(); });
    acceptThread_ = std::thread([this] { acceptLoop(); });
    return true;
}

void Server::stop() {
    if (!running_.exchange(false)) return;
    if (listenSock_ != -1) {
#ifdef _WIN32
        ::shutdown(toSock(listenSock_), SD_BOTH);
#else
        ::shutdown(toSock(listenSock_), SHUT_RDWR);
#endif
        closeSocket(toSock(listenSock_));
        listenSock_ = -1;
    }
    cv_.notify_all();
    if (acceptThread_.joinable()) acceptThread_.join();
    for (auto& w : workers_)
        if (w.joinable()) w.join();
    workers_.clear();
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& p : pending_) closeSocket(toSock(p.first));
    pending_.clear();
}

void Server::acceptLoop() {
    while (running_) {
        sockaddr_storage addr{};
        socklen_t len = sizeof addr;
        socket_t c = ::accept(toSock(listenSock_), reinterpret_cast<sockaddr*>(&addr), &len);
        if (c == kBadSocket) {
            if (!running_) break;
            continue;
        }
        char host[INET6_ADDRSTRLEN] = "?";
        if (addr.ss_family == AF_INET)
            inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(&addr)->sin_addr, host, sizeof host);
        else if (addr.ss_family == AF_INET6)
            inet_ntop(AF_INET6, &reinterpret_cast<sockaddr_in6*>(&addr)->sin6_addr, host, sizeof host);
        {
            std::lock_guard<std::mutex> lock(mu_);
            pending_.emplace_back(static_cast<intptr_t>(c), host);
        }
        cv_.notify_one();
    }
}

void Server::workerLoop() {
    for (;;) {
        std::pair<intptr_t, std::string> item;
        {
            std::unique_lock<std::mutex> lock(mu_);
            cv_.wait(lock, [this] { return !running_ || !pending_.empty(); });
            if (!running_ && pending_.empty()) return;
            item = std::move(pending_.front());
            pending_.pop_front();
        }
        serveConnection(item.first, item.second);
    }
}

void Server::serveConnection(intptr_t sockHandle, const std::string& remote) {
    socket_t s = toSock(sockHandle);
    setTimeouts(s, opts_.idleTimeoutMs);
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
    std::string buf;
    while (running_) {
        size_t headEnd;
        while ((headEnd = buf.find("\r\n\r\n")) == std::string::npos) {
            if (buf.size() > opts_.maxHeaderBytes) {
                sendAll(s, serializeResponse(Response::error(431, "headers too large"), false));
                closeSocket(s);
                return;
            }
            if (!recvSome(s, buf)) {
                closeSocket(s);
                return;
            }
        }
        Request req;
        req.remoteAddr = remote;
        std::string err;
        if (!parseRequestHead(std::string_view(buf).substr(0, headEnd + 2), req, &err)) {
            sendAll(s, serializeResponse(Response::error(400, err), false));
            closeSocket(s);
            return;
        }
        buf.erase(0, headEnd + 4);
        if (!req.header("transfer-encoding").empty()) {
            sendAll(s, serializeResponse(Response::error(411, "chunked request bodies are not supported"), false));
            closeSocket(s);
            return;
        }
        size_t contentLength = 0;
        std::string cl = req.header("content-length");
        if (!cl.empty()) {
            auto v = parseInt(cl);
            if (!v || *v < 0) {
                sendAll(s, serializeResponse(Response::error(400, "invalid Content-Length"), false));
                closeSocket(s);
                return;
            }
            contentLength = static_cast<size_t>(*v);
        }
        if (contentLength > opts_.maxBodyBytes) {
            sendAll(s, serializeResponse(Response::error(413, "request body too large"), false));
            closeSocket(s);
            return;
        }
        while (buf.size() < contentLength) {
            if (!recvSome(s, buf)) {
                closeSocket(s);
                return;
            }
        }
        req.body = buf.substr(0, contentLength);
        buf.erase(0, contentLength);
        bool keepAlive = !iequals(req.header("connection"), "close") && req.version == "HTTP/1.1";
        Response resp = router_.dispatch(req);
        resp.setHeader("Server", opts_.serverName);
        ++requests_;
        if (!sendAll(s, serializeResponse(resp, keepAlive)) || !keepAlive) break;
    }
    closeSocket(s);
}

// ------------------------------------------------------------------- client

ClientResponse httpRequest(const std::string& host, uint16_t port, const std::string& method,
                           const std::string& target, const std::string& body,
                           const std::map<std::string, std::string>& headers, int timeoutMs) {
    initSockets();
    ClientResponse out;
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    std::string portStr = std::to_string(port);
    if (getaddrinfo(host.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
        out.error = "cannot resolve " + host;
        return out;
    }
    socket_t s = kBadSocket;
    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        s = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == kBadSocket) continue;
        if (::connect(s, ai->ai_addr, static_cast<int>(ai->ai_addrlen)) == 0) break;
        closeSocket(s);
        s = kBadSocket;
    }
    freeaddrinfo(res);
    if (s == kBadSocket) {
        out.error = "cannot connect to " + host + ":" + portStr;
        return out;
    }
    setTimeouts(s, timeoutMs);
    std::string reqText = method + " " + target + " HTTP/1.1\r\nHost: " + host + ":" + portStr + "\r\n";
    bool hasType = false;
    for (const auto& h : headers) {
        if (iequals(h.first, "content-type")) hasType = true;
        reqText += h.first + ": " + h.second + "\r\n";
    }
    if (!body.empty() && !hasType) reqText += "Content-Type: application/json\r\n";
    reqText += "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n";
    reqText += body;
    if (!sendAll(s, reqText)) {
        closeSocket(s);
        out.error = "send failed";
        return out;
    }
    std::string buf;
    while (recvSome(s, buf)) {
    }
    closeSocket(s);
    size_t headEnd = buf.find("\r\n\r\n");
    if (headEnd == std::string::npos) {
        out.error = "malformed response";
        return out;
    }
    std::string_view head(buf.data(), headEnd);
    size_t lineEnd = head.find("\r\n");
    std::string_view statusLine = head.substr(0, lineEnd);
    size_t sp = statusLine.find(' ');
    if (sp == std::string_view::npos) {
        out.error = "malformed status line";
        return out;
    }
    out.status = static_cast<int>(parseInt(statusLine.substr(sp + 1, 3)).value_or(0));
    if (lineEnd != std::string_view::npos) {
        for (const std::string& line : split(head.substr(lineEnd + 2), '\n')) {
            std::string_view l = trim(line);
            size_t c = l.find(':');
            if (c == std::string_view::npos) continue;
            out.headers[toLower(trim(l.substr(0, c)))] = std::string(trim(l.substr(c + 1)));
        }
    }
    out.body = buf.substr(headEnd + 4);
    return out;
}

}  // namespace ttsdb::core
