#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "api/chat_client.hpp"
#include "app/compact.hpp"
#include "domain/chat.hpp"

namespace app {

struct AgentCompactionSettings {
    int64_t contextWindow = 0;
    int64_t maxOutputTokens = 0;
};

AgentCompactionSettings makeAgentCompactionSettings(int64_t contextWindow,
                                                    int64_t maxOutputTokens);
int64_t agentReservedTokens(const AgentCompactionSettings& settings);
bool shouldAutoCompact(int64_t usedTokens, const AgentCompactionSettings& settings);
ToolPruneResult microcompactAgentMessages(
    const std::vector<domain::Message>& messages);
bool compactAgentHistory(api::ChatClient& client,
                         const std::vector<domain::Message>& messages,
                         const AgentCompactionSettings& settings,
                         const std::string& trigger, CompactResult& result,
                         std::string& error);
bool isContextOverflowError(const std::string& error);

}  // namespace app
