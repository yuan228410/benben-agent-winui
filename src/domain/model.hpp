#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "domain/chat.hpp"

namespace domain {

struct ModelInfo {
    std::string key;
    std::string name;
    int64_t contextWindow = 256000;
    int64_t maxOutputTokens = 8192;
    bool supportsReasoning = true;
    bool supportsVision = false;
    std::vector<std::string> reasoningProviders;
    std::string source = "default";
};

struct ModelOverride {
    std::string key;
    std::string name;
    int64_t contextWindow = 0;
    int64_t maxOutputTokens = 0;
    int supportsReasoning = -1;
    int supportsVision = -1;
};

struct ContextUsage {
    int64_t tokens = 0;
    int64_t window = 1;
    int64_t remaining = 0;
    int percent = 0;
};

class ModelRegistry {
public:
    static ModelRegistry& instance();

    ModelInfo resolve(const std::string& model) const;
    void setProviderModels(std::vector<ModelOverride> models);
    void reload();

private:
    ModelRegistry();
    void loadLocked();
    void applyFileModels();

    mutable std::mutex mutex_;
    ModelInfo fallback_;
    std::vector<std::pair<std::string, ModelInfo>> fileModels_;
    std::vector<ModelOverride> providerModels_;
};

int64_t estimateTextTokens(std::string_view text);
int64_t estimateMessageTokens(const Message& message);
int64_t estimateMessages(const std::vector<Message>& messages,
                         const std::vector<ToolSpec>& tools = {});
ContextUsage contextUsage(const std::vector<Message>& messages, const ModelInfo& info,
                          int64_t realPromptTokens = 0, int64_t estimatedPromptTokens = 0);
std::string defaultReasoningProvider(const std::string& apiFormat, const ModelInfo& info);

}  // namespace domain
