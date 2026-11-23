#include "app/compact_service.hpp"

#include <utility>

#include "api/chat_client.hpp"

namespace app {

CompactService::CompactService(api::HttpTransport& transport, Callback callback)
    : transport_(transport), callback_(std::move(callback)) {}

CompactService::~CompactService() { shutdown(); }

bool CompactService::start(domain::Connection connection,
                           std::vector<domain::Message> messages, int keep,
                           std::string trigger, std::string& error) {
    std::lock_guard<std::mutex> lock(startMutex_);
    if (running_.load()) {
        error = "a compaction is already running";
        return false;
    }
    if (worker_.joinable()) worker_.join();
    cancelled_ = false;
    running_ = true;
    worker_ = std::thread([this, connection = std::move(connection),
                           messages = std::move(messages), keep,
                           trigger = std::move(trigger)]() mutable {
        run(std::move(connection), std::move(messages), keep, std::move(trigger));
    });
    return true;
}

void CompactService::cancel() {
    cancelled_ = true;
    transport_.cancel();
}

void CompactService::shutdown() {
    cancelled_ = true;
    transport_.cancel();
    std::lock_guard<std::mutex> lock(startMutex_);
    if (worker_.joinable()) worker_.join();
    running_ = false;
}

void CompactService::run(domain::Connection connection,
                         std::vector<domain::Message> messages, int keep,
                         std::string trigger) {
    auto client = api::makeChatClient(transport_, std::move(connection));
    client->setCancellation(&cancelled_);
    client->setMaxRetries(1);
    client->setTimeoutSeconds(120);
    client->setStreamIdleSeconds(120);

    CompactResult result;
    std::string error;
    const bool ok = !cancelled_.load() &&
                    compactHistory(*client, messages, keep, trigger, result, error);
    if (!ok && error.empty()) error = "已取消";
    running_ = false;
    if (callback_) callback_(ok, result, error);
}

}  // namespace app
