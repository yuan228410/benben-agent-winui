#include <windows.h>

#include <iostream>
#include <string>
#include <vector>

#include "domain/model.hpp"

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at line " << __LINE__ << ": "           \
                      << #condition << "\n";                                   \
            return 1;                                                          \
        }                                                                      \
    } while (false)

int testEstimateText() {
    CHECK(domain::estimateTextTokens("") == 1);
    CHECK(domain::estimateTextTokens("hello world") == 2);
    CHECK(domain::estimateTextTokens("你好世界") == 4);
    CHECK(domain::estimateTextTokens("hello 你好") == 3);
    return 0;
}

int testRegistry() {
    auto& registry = domain::ModelRegistry::instance();
    CHECK(registry.resolve("Deepseek-V4.1-Flash").contextWindow == 128000);
    CHECK(registry.resolve("Deepseek-V4.1-Flash").supportsVision);
    CHECK(!registry.resolve("deepseek-chat").supportsVision);
    CHECK(registry.resolve("deepseek-reasoner").maxOutputTokens == 65536);
    CHECK(registry.resolve("claude-3-7-sonnet").contextWindow == 200000);
    CHECK(registry.resolve("claude-3-7-sonnet").supportsVision);
    CHECK(registry.resolve("gpt-4o-mini").supportsVision);
    CHECK(registry.resolve("gpt-4.1-mini").contextWindow == 1047576);
    CHECK(registry.resolve("o3-mini").contextWindow == 200000);
    CHECK(registry.resolve("kimi-k2").contextWindow == 256000);
    CHECK(registry.resolve("").contextWindow == 256000);

    const domain::ModelInfo info = registry.resolve("deepseek-chat");
    CHECK(domain::defaultReasoningProvider("anthropic-messages", info) == "anthropic");
    CHECK(domain::defaultReasoningProvider("openai-responses", info) == "openai");
    CHECK(domain::defaultReasoningProvider("openai-chat-completions", info) == "deepseek");

    registry.setProviderModels({domain::ModelOverride{"custom-model", "Custom", 64000,
                                                       4096, 0, 1}});
    const domain::ModelInfo custom = registry.resolve("custom-model");
    CHECK(custom.contextWindow == 64000);
    CHECK(custom.maxOutputTokens == 4096);
    CHECK(!custom.supportsReasoning);
    CHECK(custom.supportsVision);
    CHECK(custom.source == "provider");
    registry.setProviderModels({});
    CHECK(registry.resolve("custom-model").contextWindow == 256000);
    return 0;
}

int testContextUsage() {
    std::vector<domain::Message> messages;
    domain::Message user;
    user.role = "user";
    user.content = "hello";
    messages.push_back(user);
    domain::ModelInfo info;
    info.contextWindow = 1000;
    const domain::ContextUsage usage = domain::contextUsage(messages, info);
    CHECK(usage.window == 1000);
    CHECK(usage.tokens == 5);
    CHECK(usage.percent == 0);
    CHECK(usage.remaining == 995);

    info.contextWindow = 5;
    const domain::ContextUsage full = domain::contextUsage(messages, info);
    CHECK(full.percent == 100);
    CHECK(full.remaining == 0);
    return 0;
}

}  // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    if (testEstimateText() != 0) return 1;
    if (testRegistry() != 0) return 1;
    if (testContextUsage() != 0) return 1;
    std::cout << "model tests passed\n";
    return 0;
}
