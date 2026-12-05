#include "http.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <thread>
#include <unistd.h>

#include "common.h"

namespace mg {
namespace {

std::string url_decode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        if (c == '+') {
            o.push_back(' ');
        } else if (c == '%' && i + 2 < s.size()) {
            auto hex = [](char h) -> int {
                if (h >= '0' && h <= '9') return h - '0';
                if (h >= 'a' && h <= 'f') return h - 'a' + 10;
                if (h >= 'A' && h <= 'F') return h - 'A' + 10;
                return -1;
            };
            int a = hex(s[i + 1]), b = hex(s[i + 2]);
            if (a >= 0 && b >= 0) {
                o.push_back(static_cast<char>((a << 4) | b));
                i += 2;
            } else {
                o.push_back(c);
            }
        } else {
            o.push_back(c);
        }
    }
    return o;
}

std::map<std::string, std::string> parse_query(const std::string& q) {
    std::map<std::string, std::string> m;
    for (auto& kv : split(q, '&')) {
        if (kv.empty()) continue;
        auto pos = kv.find('=');
        if (pos == std::string::npos) {
            m[url_decode(kv)] = "";
        } else {
            m[url_decode(kv.substr(0, pos))] = url_decode(kv.substr(pos + 1));
        }
    }
    return m;
}

bool send_all(int fd, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        ssize_t n = ::send(fd, data.data() + off, data.size() - off, MSG_NOSIGNAL);
        if (n <= 0) return false;
        off += static_cast<size_t>(n);
    }
    return true;
}

const char* status_text(int st) {
    switch (st) {
        case 200: return "OK";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 500: return "Internal Server Error";
        default: return "OK";
    }
}

}  // namespace

std::string HttpRequest::header(const std::string& k) const {
    auto it = headers.find(lower(k));
    return it == headers.end() ? "" : it->second;
}

std::string HttpRequest::param(const std::string& k, const std::string& def) const {
    auto it = params.find(k);
    return it == params.end() ? def : it->second;
}

HttpResponse HttpResponse::json(const std::string& b, int st) {
    HttpResponse r;
    r.status = st;
    r.type = "application/json; charset=utf-8";
    r.body = b;
    return r;
}

HttpResponse HttpResponse::text(const std::string& b, const std::string& t, int st) {
    HttpResponse r;
    r.status = st;
    r.type = t;
    r.body = b;
    return r;
}

void HttpServer::route(const std::string& method, const std::string& path, Handler h) {
    routes_.push_back({method, path, std::move(h)});
}

bool HttpServer::open(const std::string& host, int port) {
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd_ < 0) return false;
    int one = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) return false;
    if (::bind(listen_fd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    if (::listen(listen_fd_, 64) != 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    return true;
}

void HttpServer::run() {
    while (!stop_) {
        struct sockaddr_in peer{};
        socklen_t len = sizeof(peer);
        int fd = ::accept4(listen_fd_, reinterpret_cast<struct sockaddr*>(&peer), &len, SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        std::thread([this, fd]() { handle_client(fd); }).detach();
    }
}

void HttpServer::close() {
    stop_ = true;
    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
}

void HttpServer::handle_client(int fd) {
    struct timeval tv{5, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    std::string buf;
    char tmp[4096];
    size_t header_end = std::string::npos;

    while (header_end == std::string::npos && buf.size() < 64 * 1024) {
        ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n <= 0) {
            ::close(fd);
            return;
        }
        buf.append(tmp, static_cast<size_t>(n));
        header_end = buf.find("\r\n\r\n");
    }
    if (header_end == std::string::npos) {
        send_all(fd, "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        ::close(fd);
        return;
    }

    HttpRequest req;
    std::string head = buf.substr(0, header_end);
    auto lines = split(head, '\n');
    if (lines.empty()) {
        ::close(fd);
        return;
    }
    {
        auto parts = split(trim(lines[0]), ' ');
        if (parts.size() >= 2) {
            req.method = parts[0];
            std::string target = parts[1];
            auto qp = target.find('?');
            if (qp == std::string::npos) {
                req.path = target;
            } else {
                req.path = target.substr(0, qp);
                req.query = target.substr(qp + 1);
                req.params = parse_query(req.query);
            }
        }
    }
    for (size_t i = 1; i < lines.size(); i++) {
        std::string line = lines[i];
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        auto pos = line.find(':');
        if (pos == std::string::npos) continue;
        req.headers[lower(trim(line.substr(0, pos)))] = trim(line.substr(pos + 1));
    }

    size_t content_len = 0;
    {
        std::string cl = req.header("content-length");
        if (!cl.empty()) content_len = static_cast<size_t>(std::strtoull(cl.c_str(), nullptr, 10));
    }
    if (content_len > 1024 * 1024) content_len = 0;
    std::string body = buf.substr(header_end + 4);
    while (body.size() < content_len) {
        ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n <= 0) break;
        body.append(tmp, static_cast<size_t>(n));
    }
    if (body.size() > content_len) body.resize(content_len);
    req.body = body;

    // 表单体合并进 params，和 query 共用一套读取方式
    std::string ctype = lower(req.header("content-type"));
    if (!body.empty() && (ctype.empty() || ctype.find("urlencoded") != std::string::npos)) {
        auto bm = parse_query(body);
        for (auto& kv : bm) req.params[kv.first] = kv.second;
    }

    HttpResponse resp;
    bool matched = false;
    Handler fallback;
    for (auto& e : routes_) {
        if (e.path != req.path) continue;
        if (e.method == req.method) {
            matched = true;
            resp = e.h(req);
            break;
        }
        fallback = e.h;
    }
    if (!matched) {
        if (fallback) {
            resp = HttpResponse::json("{\"ok\":false,\"error\":\"method not allowed\"}", 405);
        } else {
            resp = HttpResponse::json("{\"ok\":false,\"error\":\"not found\"}", 404);
        }
    }

    std::string out = "HTTP/1.1 " + std::to_string(resp.status) + " " + status_text(resp.status) +
                      "\r\nContent-Type: " + resp.type +
                      "\r\nContent-Length: " + std::to_string(resp.body.size()) +
                      "\r\nCache-Control: no-store\r\nConnection: close\r\n";
    for (auto& kv : resp.extra) out += kv.first + ": " + kv.second + "\r\n";
    out += "\r\n";
    out += resp.body;
    send_all(fd, out);
    ::shutdown(fd, SHUT_RDWR);
    ::close(fd);
}

}  // namespace mg
