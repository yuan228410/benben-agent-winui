#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "api/http.hpp"
#include "app/compact.hpp"
#include "domain/chat.hpp"

namespace app {

class CompactService {
public:
    using Callback =
        std::function<void(bool ok, const CompactResult& result, const std::string& error)>;

    CompactService(api::HttpTransport& transport, Callback callback);
    ~CompactService();
    CompactService(const CompactService&) = delete;
    CompactService& operator=(const CompactService&) = delete;

    bool start(domain::Connection connection, std::vector<domain::Message> messages, int keep,
               std::string trigger, std::string& error);
    void cancel();
    void shutdown();
    bool running() const { return running_.load(); }

private:
    void run(domain::Connection connection, std::vector<domain::Message> messages, int keep,
             std::string trigger);

    api::HttpTransport& transport_;
    Callback callback_;
    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<bool> cancelled_{false};
    std::mutex startMutex_;
};

}  // namespace app
