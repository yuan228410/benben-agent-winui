#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace api {

struct HttpRequest {
    std::wstring url;
    std::string method = "POST";
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    int timeoutMs = 30000;
    int streamTotalTimeoutMs = 0;
    int idleTimeoutMs = 300000;
    bool followRedirects = true;
};

struct HttpResponse {
    int status = 0;
    std::string body;
    std::string contentType;
    std::string retryAfter;
    std::vector<std::pair<std::string, std::string>> headers;
};

class HttpStream {
public:
    virtual ~HttpStream() = default;
    // Returns bytes read (>0), 0 on end of stream, -1 on error.
    virtual int read(char* buffer, int size, std::string* error) = 0;
};

class HttpTransport {
public:
    virtual ~HttpTransport() = default;
    // Performs a blocking request and reads the whole body.
    // Returns false only for transport-level failures (not HTTP error codes).
    virtual bool send(const HttpRequest& request, HttpResponse& response,
                      std::string& error) = 0;
    // Opens a response stream. Returns nullptr on transport failure. A non-2xx
    // status is still delivered with a valid stream so the body can be read.
    virtual std::unique_ptr<HttpStream> open(const HttpRequest& request,
                                             HttpResponse& response, std::string& error) = 0;
    virtual void cancel() = 0;
    virtual void setCancellation(const std::atomic<bool>* flag) { (void)flag; }
};

class HttpTransportFactory {
public:
    virtual ~HttpTransportFactory() = default;
    virtual std::unique_ptr<HttpTransport> create() const = 0;
};

}  // namespace api
