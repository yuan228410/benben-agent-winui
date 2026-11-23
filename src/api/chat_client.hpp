#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "api/http.hpp"
#include "domain/chat.hpp"

namespace api {

std::string normalizeApiFormat(const std::string& value);
std::wstring apiFormatLabel(const std::string& value);
std::vector<std::string> supportedApiFormats();

class ChatClient {
public:
    ChatClient(HttpTransport& transport, domain::Connection connection);
    virtual ~ChatClient() = default;
    ChatClient(const ChatClient&) = delete;
    ChatClient& operator=(const ChatClient&) = delete;

    virtual bool chat(const std::vector<domain::Message>& messages, bool stream,
                      const domain::DeltaCallback& onDelta, domain::ChatReply& reply,
                      std::string& error,
                      const std::vector<domain::ToolSpec>& tools = {}) = 0;
    virtual bool listModels(std::vector<std::string>& models, std::string& error) = 0;

    domain::Connection& connection() { return connection_; }
    const domain::Connection& connection() const { return connection_; }

    void setTemperature(double value) { temperature_ = value; }
    void setMaxTokens(int value) { maxTokens_ = value; }
    void setTimeoutSeconds(int value) { timeoutSeconds_ = value; }
    void setStreamIdleSeconds(int value) { streamIdleSeconds_ = value; }
    void setStreamTotalTimeoutSeconds(int value) { streamTotalTimeoutSeconds_ = value; }
    void setMaxRetries(int value) { maxRetries_ = value; }
    void setIncludeUsage(bool value) { includeUsage_ = value; }
    void setReasoning(const domain::ReasoningConfig& value) { reasoning_ = value; }
    void setAnthropicVersion(const std::string& value) { anthropicVersion_ = value; }
    void setAnthropicAuth(const std::string& value) { anthropicAuth_ = value; }
    void setCancellation(std::atomic<bool>* flag) { cancelFlag_ = flag; }

protected:
    bool cancelled() const {
        return cancelFlag_ != nullptr && cancelFlag_->load();
    }
    bool retrySleep(int milliseconds, std::string& error);

    HttpTransport& transport_;
    domain::Connection connection_;
    domain::ReasoningConfig reasoning_;
    double temperature_ = -1.0;
    int maxTokens_ = 0;
    int timeoutSeconds_ = 120;
    int streamIdleSeconds_ = 300;
    int streamTotalTimeoutSeconds_ = 1800;
    int maxRetries_ = 3;
    bool includeUsage_ = true;
    std::string anthropicVersion_ = "2023-06-01";
    std::string anthropicAuth_ = "x-api-key";
    std::atomic<bool>* cancelFlag_ = nullptr;
};

std::unique_ptr<ChatClient> makeChatClient(HttpTransport& transport,
                                           domain::Connection connection);

}  // namespace api
