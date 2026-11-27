#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "api/chat_client.hpp"
#include "domain/chat.hpp"

namespace app {

struct CompactOptions {
    int keepTurns = 5;
    int64_t contextWindow = 0;
    int64_t summaryMaxOutputTokens = 4096;
    int64_t preserveRecentTokens = 0;
    int64_t maxToolResultTokens = 40000;
    int keepRecentToolTurns = 2;
    std::string transcriptPath;
};

struct CompactResult {
    std::vector<domain::Message> messages;
    std::string summary;
    int beforeMessages = 0;
    int afterMessages = 0;
    int keptMessages = 0;
    int omittedMessages = 0;
    int omittedToolResults = 0;
    int64_t beforeTokens = 0;
    int64_t afterTokens = 0;
};

struct ToolPruneResult {
    std::vector<domain::Message> messages;
    int clearedResults = 0;
    int64_t clearedTokens = 0;
};

ToolPruneResult pruneOldToolResults(const std::vector<domain::Message>& messages,
                                    int keepRecentUserTurns = 2,
                                    int64_t maxToolResultTokens = 40000);

bool compactHistory(api::ChatClient& client,
                    const std::vector<domain::Message>& messages,
                    const CompactOptions& options, const std::string& trigger,
                    CompactResult& result, std::string& error);

bool compactHistory(api::ChatClient& client,
                    const std::vector<domain::Message>& messages, int keep,
                    const std::string& trigger, CompactResult& result,
                    std::string& error);

}  // namespace app
