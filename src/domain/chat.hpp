#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/json.hpp"

namespace domain {

struct ToolCall {
    std::string id;
    std::string name;
    std::string arguments;
};

struct ToolSpec {
    std::string name;
    std::string description;
    core::Json parameters;
};

inline constexpr char kCompactSummaryPrefix[] = "[历史对话摘要]\n\n";

struct CompactInfo {
    int beforeMessages = 0;
    int afterMessages = 0;
    int keptMessages = 0;
    int64_t beforeTokens = 0;
    int64_t afterTokens = 0;
    std::string trigger;
};

struct Message {
    std::string role;
    std::string content;
    std::string reasoning;
    std::vector<ToolCall> toolCalls;
    std::string toolCallId;
    std::string toolName;
    bool compact = false;
    CompactInfo compactInfo;
    std::string reasoningSignature;
    std::vector<std::string> images;
    std::vector<uint64_t> imageKeys;
};

struct Usage {
    int64_t promptTokens = 0;
    int64_t completionTokens = 0;
    int64_t totalTokens = 0;
    int64_t cachedTokens = 0;

    bool empty() const {
        return promptTokens == 0 && completionTokens == 0 && totalTokens == 0;
    }
};

struct ChatReply {
    Message message;
    Usage usage;
    std::string finishReason;
};

struct StreamDelta {
    std::string content;
    std::string thinking;
};

using DeltaCallback = std::function<void(const StreamDelta&)>;

struct ReasoningConfig {
    std::string provider;
    std::string level;

    bool empty() const { return provider.empty() || level.empty(); }
};

struct Connection {
    std::string baseUrl = "https://api.deepseek.com/v1";
    std::string apiKey;
    std::string model = "deepseek-chat";
    std::string apiFormat = "openai-chat-completions";
    std::string reasoningLevel;
    int64_t contextWindow = 0;
    // -1 = infer from model, 0 = force off, 1 = force on.
    int supportsVision = -1;
    std::string anthropicVersion = "2023-06-01";
    std::string anthropicAuth = "x-api-key";
};

}  // namespace domain
