#include "app/agent_service.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <exception>
#include <filesystem>
#include <future>
#include <utility>
#include <vector>

#include "agent/checkpoints.hpp"
#include "agent/computer_tools.hpp"
#include "agent/memory.hpp"
#include "agent/repo_map.hpp"
#include "agent/skills.hpp"
#include "agent/remote_workspace.hpp"
#include "agent/tool_packs.hpp"
#include "agent/tools.hpp"
#include "agent/workspace.hpp"
#include "api/chat_client.hpp"
#include "app/agent_compaction.hpp"
#include "app/agent_tool_runner.hpp"
#include "app/agent_prompt.hpp"
#include "app/compact.hpp"
#include "core/json.hpp"
#include "core/log.hpp"
#include "core/utf8.hpp"
#include "domain/model.hpp"

namespace app {
namespace {

constexpr int kDefaultMaxSteps = 25;
void mergeUsage(domain::Usage& total, const domain::Usage& step) {
    total.promptTokens += step.promptTokens;
    total.completionTokens += step.completionTokens;
    total.totalTokens += step.totalTokens;
    total.cachedTokens += step.cachedTokens;
}

}  // namespace

AgentService::AgentService(api::HttpTransport& transport,
                           api::HttpTransportFactory& transportFactory,
                           ApprovalBroker& approval, EventCallback callback,
                           agent::SshManager* ssh)
    : transport_(transport), transportFactory_(transportFactory),
      approval_(approval), callback_(std::move(callback)), ssh_(ssh) {}

AgentService::~AgentService() { shutdown(); }

bool AgentService::start(domain::Connection connection,
                         std::vector<domain::Message> messages, bool stream,
                         std::string workspaceUtf8, int maxSteps,
                         std::string systemPrompt, domain::PersonaToolPolicy toolPolicy,
                         domain::ApprovalMode approvalMode, domain::ChatMode mode,
                         domain::TodoList todos, std::string scratchDir,
                         std::string sessionId, agent::SubagentGateway* subagents,
                         std::string& error, std::string remoteHostId,
                         std::string remoteRoot,
                         domain::ComputerUseSettings computerUse,
                         agent::ComputerGateway* computer) {
    std::lock_guard<std::mutex> lock(startMutex_);
    if (running_.load()) {
        error = "a request is already running";
        return false;
    }
    if (worker_.joinable()) worker_.join();
    cancelled_ = false;
    running_ = true;
    worker_ = std::thread([this, connection = std::move(connection),
                           messages = std::move(messages), stream,
                           workspaceUtf8 = std::move(workspaceUtf8),
                           maxSteps, systemPrompt = std::move(systemPrompt),
                           toolPolicy = std::move(toolPolicy), approvalMode, mode,
                           todos = std::move(todos),
                           scratchDir = std::move(scratchDir),
                           sessionId = std::move(sessionId), subagents,
                           remoteHostId = std::move(remoteHostId),
                           remoteRoot = std::move(remoteRoot),
                           computerUse, computer]() mutable {
        run(std::move(connection), std::move(messages), stream, std::move(workspaceUtf8),
            maxSteps, std::move(systemPrompt), std::move(toolPolicy), approvalMode, mode,
            std::move(todos), std::move(scratchDir), std::move(sessionId), subagents,
            std::move(remoteHostId), std::move(remoteRoot), computerUse, computer);
    });
    return true;
}

void AgentService::cancel() {
    cancelled_ = true;
    transport_.cancel();
    approval_.cancelPending();
}

void AgentService::shutdown() {
    cancelled_ = true;
    transport_.cancel();
    approval_.cancelPending();
    std::lock_guard<std::mutex> lock(startMutex_);
    if (worker_.joinable()) worker_.join();
    running_ = false;
}

void AgentService::emit(const ChatEvent& event) {
    if (callback_) callback_(event);
}

void AgentService::run(domain::Connection connection, std::vector<domain::Message> messages,
                       bool stream, std::string workspaceUtf8, int maxSteps,
                       std::string systemPrompt, domain::PersonaToolPolicy toolPolicy,
                       domain::ApprovalMode approvalMode, domain::ChatMode mode,
                       domain::TodoList todos, std::string scratchDir,
                       std::string sessionId, agent::SubagentGateway* subagents,
                       std::string remoteHostId, std::string remoteRoot,
                       domain::ComputerUseSettings computerUse,
                       agent::ComputerGateway* computer) {
    const int steps = std::max(1, std::min(maxSteps <= 0 ? kDefaultMaxSteps : maxSteps, 100));
    const domain::Connection parentConnection = connection;
    const std::string parentPersonaPrompt = systemPrompt;
    std::wstring root = core::toWide(workspaceUtf8.empty() ? "." : workspaceUtf8);
    agent::Workspace workspace(std::move(root));
    const bool remoteMode = ssh_ != nullptr && !remoteHostId.empty() &&
                            !remoteRoot.empty();
    std::unique_ptr<agent::RemoteWorkspace> remoteWorkspace;
    if (remoteMode) {
        remoteWorkspace = std::make_unique<agent::RemoteWorkspace>(
            *ssh_, remoteHostId, remoteRoot);
    }
    const std::string checkpointWorkspaceKey =
        remoteMode ? agent::EditCheckpointStore::remoteWorkspaceKey(remoteHostId,
                                                                    remoteRoot)
                   : agent::EditCheckpointStore::localWorkspaceKey(
                         workspace.rootUtf8());
    agent::EditCheckpointStore checkpoints(
        sessionId, checkpointWorkspaceKey, remoteMode ? ssh_ : nullptr,
        agent::SshAccessOrigin::Model);
    std::filesystem::path scratchPath;
    if (!scratchDir.empty()) {
        scratchPath = std::filesystem::path(core::toWide(scratchDir));
        std::error_code ec;
        std::filesystem::create_directories(scratchPath, ec);
    }
    auto client = api::makeChatClient(transport_, std::move(connection));
    client->setCancellation(&cancelled_);
    client->setMaxRetries(2);
    client->setTimeoutSeconds(120);
    client->setStreamIdleSeconds(300);

    domain::ModelInfo modelInfo =
        domain::ModelRegistry::instance().resolve(client->connection().model);
    if (client->connection().contextWindow > 0) {
        modelInfo.contextWindow = client->connection().contextWindow;
    }
    if (!client->connection().reasoningLevel.empty() && modelInfo.supportsReasoning) {
        const std::string provider =
            domain::defaultReasoningProvider(client->connection().apiFormat, modelInfo);
        if (!provider.empty()) {
            client->setReasoning({provider, client->connection().reasoningLevel});
        }
    }
    const auto allTools = agent::ToolRegistry::instance().tools();
    const auto eachComputerTool = [&](const auto& fn) {
        for (const auto& tool : allTools) {
            if (tool.pack == agent::toolpacks::kComputer) fn(tool.name);
        }
    };
    const auto addPolicyValue = [](std::vector<std::string>& values,
                                   const std::string& value) {
        if (std::find(values.begin(), values.end(), value) == values.end()) {
            values.push_back(value);
        }
    };
    const auto removePolicyValue = [](std::vector<std::string>& values,
                                      const std::string& value) {
        values.erase(std::remove(values.begin(), values.end(), value),
                     values.end());
    };
    if (computerUse.enabled) {
        addPolicyValue(toolPolicy.enabledToolPacks, agent::toolpacks::kComputer);
        eachComputerTool([&](const std::string& name) {
            removePolicyValue(toolPolicy.blockedTools, name);
            if (!toolPolicy.allowedTools.empty()) {
                addPolicyValue(toolPolicy.allowedTools, name);
            }
        });
        if (!computerUse.uiAutomation) {
            addPolicyValue(toolPolicy.blockedTools, "computer_ui");
        }
    } else {
        eachComputerTool([&](const std::string& name) {
            addPolicyValue(toolPolicy.blockedTools, name);
        });
    }
    const int configuredVision = client->connection().supportsVision;
    const bool modelVision =
        configuredVision >= 0 ? configuredVision != 0 : modelInfo.supportsVision;
    const bool mainVision =
        computerUse.visionSource == domain::ComputerVisionSource::Main ||
        (computerUse.visionSource == domain::ComputerVisionSource::Auto &&
         modelVision);
    const bool subagentVision =
        !mainVision &&
        computerUse.visionSource != domain::ComputerVisionSource::Main &&
        subagents != nullptr && subagents->visionAvailable();
    agent::SkillCatalog skills;
    agent::MemoryStore memory;
    AgentPromptInput promptInput{
        workspace,
        remoteWorkspace.get(),
        ssh_,
        remoteMode,
        remoteHostId,
        remoteRoot,
        systemPrompt,
        toolPolicy,
        computerUse,
        mode,
        todos,
        scratchDir,
        sessionId,
        parentConnection,
        parentPersonaPrompt,
        subagents,
        shell_,
        skills,
        memory,
        cancelled_};
    AgentPromptResult promptResult = assembleAgentPrompt(promptInput);
    systemPrompt = std::move(promptResult.systemPrompt);
    const domain::PersonaToolPolicy effectivePolicy =
        std::move(promptResult.effectivePolicy);
    const std::vector<domain::ToolSpec> tools =
        std::move(promptResult.tools);
    const bool subagentToolsAvailable = promptResult.subagentToolsAvailable;
    const domain::SubagentParentContext subagentParent =
        std::move(promptResult.subagentParent);
    const ToolPruneResult pruned = microcompactAgentMessages(messages);
    if (pruned.clearedResults > 0) {
        messages = pruned.messages;
        core::logInfo("microcompact cleared " +
                      std::to_string(pruned.clearedResults) + " old tool results");
    }

    const int64_t promptTokens = domain::estimateTextTokens(systemPrompt);
    const int64_t usedTokens =
        domain::estimateMessages(messages, tools) + promptTokens;
    const AgentCompactionSettings compactionSettings =
        makeAgentCompactionSettings(modelInfo.contextWindow,
                                    modelInfo.maxOutputTokens);
    bool compactedThisRun = false;
    if (shouldAutoCompact(usedTokens, compactionSettings)) {
        CompactResult compacted;
        std::string compactError;
        if (compactAgentHistory(*client, messages, compactionSettings, "auto",
                                compacted, compactError)) {
            messages = compacted.messages;
            compactedThisRun = true;
            ChatEvent event;
            event.type = ChatEvent::Type::Compact;
            event.compactedMessages = compacted.messages;
            event.compactSummary = compacted.summary;
            emit(event);
            if (compacted.omittedMessages > 0) {
                core::logWarn("auto compact omitted " +
                              std::to_string(compacted.omittedMessages) +
                              " old messages; transcript remains available");
            }
        } else {
            core::logWarn("auto compact skipped: " + compactError);
        }
    }
    if (!systemPrompt.empty()) {
        if (!messages.empty() && messages.front().role == "system") {
            messages.front().content += "\n\n" + systemPrompt;
        } else {
            domain::Message system;
            system.role = "system";
            system.content = std::move(systemPrompt);
            messages.insert(messages.begin(), std::move(system));
        }
    }
    AgentToolRunner toolRunner({
        workspace,
        shell_,
        cancelled_,
        skills,
        memory,
        ssh_,
        remoteWorkspace.get(),
        scratchPath,
        todos,
        checkpoints,
        sessionId,
        transportFactory_,
        subagents,
        computer,
        subagentToolsAvailable,
        &subagentParent,
        effectivePolicy,
        approvalMode,
        computerUse,
        mainVision,
        subagentVision,
        approval_,
        [this](const ChatEvent& event) { emit(event); }});

    domain::Usage totalUsage;
    bool pendingReminderSent = false;

    for (int step = 1; step <= steps; ++step) {
        if (cancelled_.load()) {
            ChatEvent event;
            event.type = ChatEvent::Type::Cancelled;
            event.step = step;
            emit(event);
            running_ = false;
            return;
        }

        domain::ChatReply reply;
        std::string error;
        const auto onDelta = [this, step](const domain::StreamDelta& delta) {
            if (cancelled_.load()) return;
            if (delta.content.empty() && delta.thinking.empty()) return;
            ChatEvent event;
            event.type = ChatEvent::Type::Delta;
            event.content = delta.content;
            event.thinking = delta.thinking;
            event.step = step;
            emit(event);
        };

        if (!client->chat(messages, stream, onDelta, reply, error, tools)) {
            if (!cancelled_.load() && !compactedThisRun &&
                isContextOverflowError(error)) {
                CompactResult compacted;
                std::string compactError;
                if (compactAgentHistory(*client, messages, compactionSettings,
                                        "auto_overflow", compacted,
                                        compactError)) {
                    const ToolPruneResult retryPruned =
                        microcompactAgentMessages(compacted.messages);
                    messages = retryPruned.messages;
                    compactedThisRun = true;
                    ChatEvent compactEvent;
                    compactEvent.type = ChatEvent::Type::Compact;
                    compactEvent.compactedMessages = messages;
                    compactEvent.compactSummary = compacted.summary;
                    compactEvent.step = step;
                    emit(compactEvent);
                    --step;
                    continue;
                }
                core::logWarn("overflow compact skipped: " + compactError);
            }
            ChatEvent event;
            event.type = cancelled_.load() ? ChatEvent::Type::Cancelled
                                           : ChatEvent::Type::Error;
            event.error = error;
            event.step = step;
            emit(event);
            running_ = false;
            return;
        }
        if (cancelled_.load()) {
            ChatEvent event;
            event.type = ChatEvent::Type::Cancelled;
            event.step = step;
            emit(event);
            running_ = false;
            return;
        }

        if (reply.message.toolCalls.empty() && subagentToolsAvailable &&
            subagents->hasUnconsumed(sessionId)) {
            mergeUsage(totalUsage, reply.usage);
            ChatEvent usage;
            usage.type = ChatEvent::Type::Usage;
            usage.usage = reply.usage;
            usage.step = step;
            emit(usage);
            if (pendingReminderSent) {
                ChatEvent errorEvent;
                errorEvent.type = ChatEvent::Type::Error;
                errorEvent.error =
                    "subagent results are still unconsumed; call subagent_wait before finishing";
                errorEvent.step = step;
                emit(errorEvent);
                running_ = false;
                return;
            }
            pendingReminderSent = true;
            messages.push_back(reply.message);
            domain::Message reminder;
            reminder.role = "user";
            reminder.content =
                "[系统] 还有子代理结果未读取。请先调用 subagent_wait 获取报告并核实证据，"
                "不要直接给出最终回答。";
            messages.push_back(reminder);
            ChatEvent warning;
            warning.type = ChatEvent::Type::Warning;
            warning.content = "等待子代理结果";
            warning.error = reminder.content;
            warning.step = step;
            emit(warning);
            continue;
        }

        ChatEvent messageEvent;
        messageEvent.type = ChatEvent::Type::AssistantMessage;
        messageEvent.message = reply.message;
        messageEvent.step = step;
        emit(messageEvent);
        messages.push_back(reply.message);

        mergeUsage(totalUsage, reply.usage);
        ChatEvent usageEvent;
        usageEvent.type = ChatEvent::Type::Usage;
        usageEvent.usage = reply.usage;
        usageEvent.step = step;
        emit(usageEvent);

        if (reply.message.toolCalls.empty()) {
            ChatEvent done;
            done.type = ChatEvent::Type::Done;
            done.usage = totalUsage;
            done.finishReason = reply.finishReason;
            done.step = step;
            emit(done);
            running_ = false;
            return;
        }

        if (toolRunner.run(reply.message.toolCalls, step, messages) ==
            AgentToolRunResult::Cancelled) {
            running_ = false;
            return;
        }
    }


    ChatEvent errorEvent;
    errorEvent.type = ChatEvent::Type::Error;
    errorEvent.error = "max steps reached without a final answer";
    emit(errorEvent);
    running_ = false;
}

}  // namespace app
