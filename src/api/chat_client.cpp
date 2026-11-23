#include "core/strings.hpp"
#include "api/chat_client.hpp"

#include <algorithm>
#include <chrono>
#include <thread>
#include <cctype>

#include "api/anthropic_chat.hpp"
#include "api/openai_chat.hpp"
#include "api/responses_chat.hpp"

namespace api {
namespace {

}  // namespace

std::string normalizeApiFormat(const std::string& value) {
    const std::string key = core::lowerAscii(value);
    if (key == "openai-responses" || key == "responses" || key == "openai-response") {
        return "openai-responses";
    }
    if (key == "anthropic-messages" || key == "anthropic" || key == "claude") {
        return "anthropic-messages";
    }
    return "openai-chat-completions";
}

std::wstring apiFormatLabel(const std::string& value) {
    const std::string format = normalizeApiFormat(value);
    if (format == "anthropic-messages") return L"Anthropic Messages";
    if (format == "openai-responses") return L"OpenAI Responses";
    return L"OpenAI Chat Completions";
}

std::vector<std::string> supportedApiFormats() {
    return {"openai-chat-completions", "openai-responses", "anthropic-messages"};
}

ChatClient::ChatClient(HttpTransport& transport, domain::Connection connection)
    : transport_(transport), connection_(std::move(connection)) {
    connection_.apiFormat = normalizeApiFormat(connection_.apiFormat);
    anthropicVersion_ = connection_.anthropicVersion;
    anthropicAuth_ = connection_.anthropicAuth;
    if (anthropicVersion_.empty()) anthropicVersion_ = "2023-06-01";
    if (anthropicAuth_.empty()) anthropicAuth_ = "x-api-key";
}

bool ChatClient::retrySleep(int milliseconds, std::string& error) {
    constexpr int kSliceMs = 50;
    int remaining = milliseconds;
    while (remaining > 0) {
        if (cancelled()) {
            error = "cancelled";
            return false;
        }
        const int slice = std::min(remaining, kSliceMs);
        std::this_thread::sleep_for(std::chrono::milliseconds(slice));
        remaining -= slice;
    }
    if (cancelled()) {
        error = "cancelled";
        return false;
    }
    return true;
}

std::unique_ptr<ChatClient> makeChatClient(HttpTransport& transport,
                                           domain::Connection connection) {
    const std::string format = normalizeApiFormat(connection.apiFormat);
    connection.apiFormat = format;
    if (format == "anthropic-messages") {
        auto client = std::make_unique<AnthropicChatClient>(transport, std::move(connection));
        return client;
    }
    if (format == "openai-responses") {
        auto client = std::make_unique<ResponsesChatClient>(transport, std::move(connection));
        return client;
    }
    return std::make_unique<OpenAIChatClient>(transport, std::move(connection));
}

}  // namespace api
