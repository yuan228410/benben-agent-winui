#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "app/agent_service.hpp"
#include "app/approval.hpp"
#include "app/compact_service.hpp"
#include "domain/chat.hpp"
#include "domain/persona.hpp"
#include "domain/plan.hpp"

namespace agent {
class SshManager;
}

namespace platform {
class WinHttpTransport;
}

namespace app {

class AgentSessionService {
public:
    using ChatCallback = AgentService::EventCallback;
    using CompactCallback = CompactService::Callback;

    AgentSessionService(std::string sessionId, ChatCallback chat,
                        CompactCallback compact, ApprovalBroker::Notify approval,
                        agent::SshManager* ssh);
    ~AgentSessionService();
    AgentSessionService(const AgentSessionService&) = delete;
    AgentSessionService& operator=(const AgentSessionService&) = delete;

    bool startTurn(domain::Connection connection,
                   std::vector<domain::Message> messages, bool stream,
                   std::string workspaceUtf8, int maxSteps,
                   std::string systemPrompt, domain::PersonaToolPolicy toolPolicy,
                   domain::ApprovalMode approvalMode, domain::ChatMode mode,
                   domain::TodoList todos, std::string scratchDir, agent::SubagentGateway* subagents, std::string& error, std::string remoteHostId = {}, std::string remoteRoot = {});
    void cancelTurn();
    bool turnActive() const;
    void setTurnActive(bool active);
    bool streaming() const;
    void setStreaming(bool streaming);

    bool startCompact(domain::Connection connection,
                      std::vector<domain::Message> messages, int keep,
                      std::string trigger, std::string& error);
    void cancelCompact();
    bool compactRunning() const;
    bool compacting() const;
    void finishCompact();
    bool compactStale(size_t messageCount) const;

    void respondApproval(uint64_t id, ApprovalDecision decision);
    void clearSessionApprovals();
    void shutdown();

private:
    std::string sessionId_;
    std::unique_ptr<platform::WinHttpTransport> transport_;
    std::unique_ptr<platform::WinHttpTransport> compactTransport_;
    std::unique_ptr<ApprovalBroker> approval_;
    std::unique_ptr<AgentService> agent_;
    std::unique_ptr<CompactService> compact_;
    bool turnActive_ = false;
    bool streaming_ = false;
    bool compacting_ = false;
    size_t compactMessageCount_ = 0;
};

}  // namespace app

