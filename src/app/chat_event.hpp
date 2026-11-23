#pragma once

#include <string>
#include <vector>

#include "domain/chat.hpp"
#include "domain/plan.hpp"

namespace app {

struct ChatEvent {
    enum class Type {
        Delta,
        AssistantMessage,
        ToolStarted,
        ToolOutput,
        ToolProgress,
        ToolResult,
        Todo,
        Usage,
        Compact,
        Done,
        Warning,
        Error,
        Cancelled,
    };

    Type type = Type::Error;
    std::string content;
    std::string thinking;
    domain::Message message;
    std::vector<domain::Message> compactedMessages;
    std::string compactSummary;
    domain::Usage usage;
    domain::TodoList todos;
    std::string finishReason;
    std::string error;
    std::string toolCallId;
    std::string toolName;
    std::string toolDetail;
    std::string toolOutput;
    int toolProgress = -1;
    bool stderrStream = false;
    int step = 0;
};

}  // namespace app
