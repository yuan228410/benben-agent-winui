#pragma once

#include <atomic>
#include <string>
#include <vector>

#include "domain/chat.hpp"
#include "domain/persona.hpp"
#include "domain/plan.hpp"
#include "domain/settings.hpp"
#include "domain/subagent.hpp"

namespace agent {
class Workspace;
class RemoteWorkspace;
class SshManager;
class ShellService;
class SkillCatalog;
class MemoryStore;
class SubagentGateway;
}  // namespace agent

namespace app {

struct AgentPromptInput {
    agent::Workspace& workspace;
    agent::RemoteWorkspace* remoteWorkspace = nullptr;
    agent::SshManager* ssh = nullptr;
    bool remoteMode = false;
    std::string remoteHostId;
    std::string remoteRoot;
    std::string systemPrompt;
    domain::PersonaToolPolicy toolPolicy;
    domain::ComputerUseSettings computerUse;
    domain::ChatMode mode = domain::ChatMode::Execute;
    domain::TodoList todos;
    std::string scratchDir;
    std::string sessionId;
    domain::Connection parentConnection;
    std::string parentPersonaPrompt;
    agent::SubagentGateway* subagents = nullptr;
    agent::ShellService& shell;
    agent::SkillCatalog& skills;
    agent::MemoryStore& memory;
    const std::atomic<bool>& cancelled;
};

struct AgentPromptResult {
    std::string systemPrompt;
    domain::PersonaToolPolicy effectivePolicy;
    std::vector<domain::ToolSpec> tools;
    domain::SubagentParentContext subagentParent;
    bool subagentToolsAvailable = false;
};

AgentPromptResult assembleAgentPrompt(const AgentPromptInput& input);

}  // namespace app
