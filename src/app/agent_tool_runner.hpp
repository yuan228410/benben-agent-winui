#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "agent/checkpoints.hpp"
#include "agent/memory.hpp"
#include "agent/remote_workspace.hpp"
#include "agent/shell.hpp"
#include "agent/skills.hpp"
#include "agent/subagent_gateway.hpp"
#include "agent/tools.hpp"
#include "agent/workspace.hpp"
#include "app/approval.hpp"
#include "app/chat_event.hpp"
#include "domain/approval.hpp"
#include "domain/chat.hpp"
#include "domain/persona.hpp"
#include "domain/plan.hpp"
#include "domain/subagent.hpp"

namespace api {
class HttpTransportFactory;
}

namespace app {

enum class AgentToolRunResult { Completed, Cancelled };

struct AgentToolRunContext {
    agent::Workspace& workspace;
    agent::ShellService& shell;
    std::atomic<bool>& cancelled;
    agent::SkillCatalog& skills;
    agent::MemoryStore& memory;
    agent::SshManager* ssh = nullptr;
    agent::RemoteWorkspace* remoteWorkspace = nullptr;
    std::filesystem::path scratchPath;
    domain::TodoList& todos;
    agent::EditCheckpointStore& checkpoints;
    std::string sessionId;
    api::HttpTransportFactory& httpFactory;
    agent::SubagentGateway* subagents = nullptr;
    agent::ComputerGateway* computer = nullptr;
    bool subagentToolsAvailable = false;
    const domain::SubagentParentContext* subagentParent = nullptr;
    domain::PersonaToolPolicy effectivePolicy;
    domain::ApprovalMode approvalMode = domain::ApprovalMode::Standard;
    domain::ComputerUseSettings computerUse;
    bool includeComputerImages = false;
    bool useVisionSubagent = false;
    ApprovalBroker& approval;
    std::function<void(const ChatEvent&)> emit;
};

class AgentToolRunner {
public:
    explicit AgentToolRunner(AgentToolRunContext context);

    AgentToolRunResult run(const std::vector<domain::ToolCall>& calls, int step,
                           std::vector<domain::Message>& messages);

private:
    bool toolEnabled(const std::string& name) const;
    domain::Message deniedMessage(const domain::ToolCall& call) const;
    domain::Message executeTool(const domain::ToolCall& call, int step);

    AgentToolRunContext context_;
};

}  // namespace app
