#include "app/agent_compaction.hpp"

#include <algorithm>
#include <cctype>

namespace app {
namespace {

constexpr int64_t kAgentReservedMax = 20000;
constexpr int64_t kAgentReservedMin = 4096;
constexpr int64_t kAgentSummaryOutputCap = 4096;

}  // namespace

AgentCompactionSettings makeAgentCompactionSettings(int64_t contextWindow,
                                                    int64_t maxOutputTokens) {
    AgentCompactionSettings settings;
    settings.contextWindow = contextWindow;
    settings.maxOutputTokens = maxOutputTokens;
    return settings;
}

int64_t agentReservedTokens(const AgentCompactionSettings& settings) {
    const int64_t context = settings.contextWindow > 0 ? settings.contextWindow : 0;
    return std::min<int64_t>(kAgentReservedMax,
                             std::max<int64_t>(kAgentReservedMin, context / 8));
}

bool shouldAutoCompact(int64_t usedTokens,
                       const AgentCompactionSettings& settings) {
    return settings.contextWindow > 0 &&
           usedTokens + agentReservedTokens(settings) >= settings.contextWindow;
}

ToolPruneResult microcompactAgentMessages(
    const std::vector<domain::Message>& messages) {
    return pruneOldToolResults(messages, 2, 40000);
}

bool compactAgentHistory(api::ChatClient& client,
                         const std::vector<domain::Message>& messages,
                         const AgentCompactionSettings& settings,
                         const std::string& trigger, CompactResult& result,
                         std::string& error) {
    CompactOptions options;
    options.keepTurns = 5;
    options.contextWindow = settings.contextWindow;
    options.summaryMaxOutputTokens =
        std::min<int64_t>(kAgentSummaryOutputCap,
                          settings.maxOutputTokens > 0
                              ? settings.maxOutputTokens
                              : kAgentSummaryOutputCap);
    return compactHistory(client, messages, options, trigger, result, error);
}

bool isContextOverflowError(const std::string& error) {
    std::string lower = error;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return lower.find("context length") != std::string::npos ||
           lower.find("context window") != std::string::npos ||
           lower.find("context overflow") != std::string::npos ||
           lower.find("maximum context") != std::string::npos ||
           lower.find("prompt is too long") != std::string::npos ||
           lower.find("too many tokens") != std::string::npos ||
           lower.find("maximum number of tokens") != std::string::npos ||
           lower.find("exceeds the model") != std::string::npos;
}

}  // namespace app
