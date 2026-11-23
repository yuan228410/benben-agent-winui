#pragma once

#include <winsock2.h>

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class MockHttpServer {
public:
    struct Response {
        int status = 200;
        std::string contentType = "application/json";
        std::vector<std::string> chunks;
        std::string retryAfter;
        int chunkDelayMs = 0;
    };

    MockHttpServer() = default;
    ~MockHttpServer();
    MockHttpServer(const MockHttpServer&) = delete;
    MockHttpServer& operator=(const MockHttpServer&) = delete;

    bool start(std::string& error);
    void stop();
    int port() const { return port_; }

    void enqueue(Response response);
    void setDefault(Response response);

    std::string lastMethod() const;
    std::string lastPath() const;
    std::string lastBody() const;
    std::string lastHeaders() const;
    int requestCount() const;

private:
    void run();
    void handleClient(SOCKET client);
    Response nextResponse();

    SOCKET listen_ = INVALID_SOCKET;
    int port_ = 0;
    std::atomic<bool> running_{false};
    std::thread thread_;
    mutable std::mutex mutex_;
    std::deque<Response> queue_;
    Response default_{};
    std::string lastMethod_;
    std::string lastPath_;
    std::string lastBody_;
    std::string lastHeaders_;
    int requestCount_ = 0;
};
