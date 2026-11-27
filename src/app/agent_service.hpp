#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "agent/shell.hpp"
#include "agent/ssh.hpp"
#include "agent/subagent_gateway.hpp"
#include "api/http.hpp"
#include "app/approval.hpp"
#include "app/chat_event.hpp"
#include "domain/approval.hpp"
#include "domain/chat.hpp"
#include "domain/persona.hpp"
#include "domain/plan.hpp"
#include "domain/settings.hpp"

namespace agent {
class ComputerGateway;
}

namespace app {

class AgentService {
public:
    using EventCallback = std::function<void(const ChatEvent&)>;

    AgentService(api::HttpTransport& transport,
                 api::HttpTransportFactory& transportFactory,
                 ApprovalBroker& approval, EventCallback callback,
                 agent::SshManager* ssh = nullptr);
    ~AgentService();
    AgentService(const AgentService&) = delete;
    AgentService& operator=(const AgentService&) = delete;

    bool start(domain::Connection connection, std::vector<domain::Message> messages, bool stream,
               std::string workspaceUtf8, int maxSteps, std::string systemPrompt,
               domain::PersonaToolPolicy toolPolicy, domain::ApprovalMode approvalMode,
               domain::ChatMode mode, domain::TodoList todos, std::string scratchDir,
               std::string sessionId, agent::SubagentGateway* subagents, std::string& error, std::string remoteHostId = {}, std::string remoteRoot = {},
               domain::ComputerUseSettings computerUse = {},
               agent::ComputerGateway* computer = nullptr);
    void cancel();
    void shutdown();
    bool running() const { return running_.load(); }

private:
    void run(domain::Connection connection, std::vector<domain::Message> messages, bool stream,
             std::string workspaceUtf8, int maxSteps, std::string systemPrompt,
             domain::PersonaToolPolicy toolPolicy, domain::ApprovalMode approvalMode,
             domain::ChatMode mode, domain::TodoList todos, std::string scratchDir,
             std::string sessionId, agent::SubagentGateway* subagents,
             std::string remoteHostId, std::string remoteRoot,
             domain::ComputerUseSettings computerUse,
             agent::ComputerGateway* computer);
    void emit(const ChatEvent& event);

    api::HttpTransport& transport_;
    api::HttpTransportFactory& transportFactory_;
    ApprovalBroker& approval_;
    EventCallback callback_;
    agent::ShellService shell_;
    agent::SshManager* ssh_ = nullptr;
    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<bool> cancelled_{false};
    std::mutex startMutex_;
};

}  // namespace app

