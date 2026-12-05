#pragma once

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace mg {

struct HttpRequest {
    std::string method;
    std::string path;
    std::string query;
    std::map<std::string, std::string> headers;  // 键已转小写
    std::map<std::string, std::string> params;   // 已解析的 query
    std::string body;

    std::string header(const std::string& k) const;
    std::string param(const std::string& k, const std::string& def = "") const;
};

struct HttpResponse {
    int status = 200;
    std::string type = "application/json; charset=utf-8";
    std::string body;
    std::map<std::string, std::string> extra;

    static HttpResponse json(const std::string& b, int st = 200);
    static HttpResponse text(const std::string& b, const std::string& t = "text/plain; charset=utf-8",
                             int st = 200);
};

class HttpServer {
  public:
    using Handler = std::function<HttpResponse(const HttpRequest&)>;

    void route(const std::string& method, const std::string& path, Handler h);
    bool open(const std::string& host, int port);
    void run();
    void close();

  private:
    void handle_client(int fd);
    struct Entry {
        std::string method;
        std::string path;
        Handler h;
    };
    std::vector<Entry> routes_;
    int listen_fd_ = -1;
    volatile bool stop_ = false;
};

}  // namespace mg
