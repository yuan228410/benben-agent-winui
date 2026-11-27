#include "app/agent_session_service.hpp"

#include <utility>

#include "agent/ssh.hpp"

namespace app {

AgentSessionService::AgentSessionService(
    std::string sessionId, api::HttpTransportFactory& transportFactory,
    ChatCallback chat, CompactCallback compact,
    ApprovalBroker::Notify approval, agent::SshManager* ssh)
    : sessionId_(std::move(sessionId)),
      transport_(transportFactory.create()),
      compactTransport_(transportFactory.create()),
      approval_(std::make_unique<ApprovalBroker>(std::move(approval))),
      agent_(std::make_unique<AgentService>(*transport_, transportFactory,
                                            *approval_, std::move(chat), ssh)),
      compact_(std::make_unique<CompactService>(*compactTransport_,
                                                std::move(compact))) {}

AgentSessionService::~AgentSessionService() { shutdown(); }

bool AgentSessionService::startTurn(
    domain::Connection connection, std::vector<domain::Message> messages,
    bool stream, std::string workspaceUtf8, int maxSteps,
    std::string systemPrompt, domain::PersonaToolPolicy toolPolicy,
    domain::ApprovalMode approvalMode, domain::ChatMode mode,
    domain::TodoList todos, std::string scratchDir,
    agent::SubagentGateway* subagents, std::string& error,
    std::string remoteHostId, std::string remoteRoot,
    domain::ComputerUseSettings computerUse, agent::ComputerGateway* computer) {
    const bool started = agent_->start(
        std::move(connection), std::move(messages), stream,
        std::move(workspaceUtf8), maxSteps, std::move(systemPrompt),
        std::move(toolPolicy), approvalMode, mode, std::move(todos),
        std::move(scratchDir), sessionId_, subagents, error,
        std::move(remoteHostId), std::move(remoteRoot), computerUse, computer);
    turnActive_ = started;
    if (started) streaming_ = false;
    return started;
}

void AgentSessionService::cancelTurn() { agent_->cancel(); }

bool AgentSessionService::turnActive() const { return turnActive_; }

void AgentSessionService::setTurnActive(bool active) { turnActive_ = active; }

bool AgentSessionService::streaming() const { return streaming_; }

void AgentSessionService::setStreaming(bool streaming) { streaming_ = streaming; }

bool AgentSessionService::startCompact(domain::Connection connection,
                                       std::vector<domain::Message> messages,
                                       int keep, std::string trigger,
                                       std::string& error) {
    const size_t messageCount = messages.size();
    const bool started = compact_->start(std::move(connection),
                                         std::move(messages), keep,
                                         std::move(trigger), error);
    if (started) {
        compacting_ = true;
        compactMessageCount_ = messageCount;
    }
    return started;
}

void AgentSessionService::cancelCompact() { compact_->cancel(); }

bool AgentSessionService::compactRunning() const { return compact_->running(); }

bool AgentSessionService::compacting() const { return compacting_; }

void AgentSessionService::finishCompact() {
    compacting_ = false;
    compactMessageCount_ = 0;
}

bool AgentSessionService::compactStale(size_t messageCount) const {
    return messageCount != compactMessageCount_ || turnActive_ || streaming_;
}

void AgentSessionService::respondApproval(uint64_t id,
                                          ApprovalDecision decision) {
    approval_->respond(id, decision);
}

void AgentSessionService::clearSessionApprovals() {
    approval_->clearSessionApprovals();
}

void AgentSessionService::shutdown() {
    if (agent_) agent_->shutdown();
    if (compact_) compact_->shutdown();
    if (approval_) approval_->cancelPending();
    turnActive_ = false;
    streaming_ = false;
    compacting_ = false;
    compactMessageCount_ = 0;
}

}  // namespace app
