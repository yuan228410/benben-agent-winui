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
#include "agent/memory.hpp"
#include "agent/repo_map.hpp"
#include "agent/skills.hpp"
#include "agent/remote_workspace.hpp"
#include "agent/tool_packs.hpp"
#include "agent/tools.hpp"
#include "agent/workspace.hpp"
#include "api/chat_client.hpp"
#include "app/compact.hpp"
#include "core/json.hpp"
#include "core/log.hpp"
#include "core/utf8.hpp"
#include "domain/model.hpp"

namespace app {
namespace {

constexpr int kDefaultMaxSteps = 25;
constexpr int kToolTimeoutSeconds = 300;
constexpr int kCommandTimeoutSeconds = 600;
// Byte budget for one tool result. Kept in sync with the read tools so a
// truncated read is reported by the read tool itself, not silently cut here.
constexpr size_t kMaxToolResultBytes = 256u * 1024u;

void mergeUsage(domain::Usage& total, const domain::Usage& step) {
    total.promptTokens += step.promptTokens;
    total.completionTokens += step.completionTokens;
    total.totalTokens += step.totalTokens;
    total.cachedTokens += step.cachedTokens;
}

bool isRemoteTool(const std::string& name) {
    return name == "ssh_exec" || name == "ssh_inspect" ||
           name == "ssh_service_action" || name.rfind("sftp_", 0) == 0;
}

// First word of a shell command, used to scope a session approval to one
// program. Returns an empty string for commands that do not start with a
// plain program name.
std::string commandProgram(const std::string& command) {
    size_t position = 0;
    while (position < command.size() &&
           std::isspace(static_cast<unsigned char>(command[position]))) {
        ++position;
    }
    const size_t start = position;
    while (position < command.size() &&
           !std::isspace(static_cast<unsigned char>(command[position]))) {
        ++position;
    }
    std::string program = command.substr(start, position - start);
    // Strip a leading path so that "C:\tools\git.exe" and "git" share a scope.
    const size_t slash = program.find_last_of("/\\");
    if (slash != std::string::npos) program = program.substr(slash + 1);
    if (program.size() > 4 && program.compare(program.size() - 4, 4, ".exe") == 0) {
        program = program.substr(0, program.size() - 4);
    }
    if (program.empty()) return {};
    // Only plain program names are safe to remember.
    for (const char c : program) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                        c == '.' || c == '+';
        if (!ok) return {};
    }
    return program;
}

bool isParallelReadTool(const std::string& name) {
    return name == "list_dir" || name == "read_file" || name == "read_files" ||
           name == "file_outline" ||
           name == "search" || name == "glob" || name == "file_info" ||
           name == "git_status" || name == "git_diff" || name == "git_log" ||
           name == "git_show" || name == "git_blame" || name == "project_info" ||
           name == "current_datetime" || name == "list_shells" ||
           name == "load_skill" || name == "search_memory";
}

std::string todoPrompt(const domain::TodoList& todos) {
    if (todos.items.empty()) return {};
    std::string text = "当前待办";
    if (!todos.summary.empty()) text += ": " + todos.summary;
    text += "\n";
    for (const auto& item : todos.items) {
        text += "- [" + item.status + "] " + item.content;
        if (!item.evidence.empty()) text += " | evidence: " + item.evidence;
        text += "\n";
    }
    return text;
}

const char* kPlanModePrompt =
    "[计划模式]\n"
    "当前为调研与规划阶段。除临时目录外，不要修改任何文件。\n"
    "工作区默认只读。不要写业务文件、改配置、删除或移动工作区内容。\n"
    "临时脚本、日志、截图、分析输出统一使用 scratch_file 写入临时目录；"
    "临时文件用完立即删除。\n"
    "优先使用只读工具。若使用命令，只运行调研所需的只读命令。\n"
    "不要安装依赖、构建、测试、格式化、提交、部署或重启服务。\n"
    "需要实际修改或执行写操作时，说明原因并建议切换到执行模式。\n"
    "只报告实际观察到的内容，禁止编造命令输出或文件内容。\n"
    "调研完成后输出：结论、依据、实施步骤、风险、验证方式。\n"
    "只有用户明确确认最终计划后，才调用 todo_write 生成待办；"
    "中间讨论和修改不要反复生成待办。计划阶段待办保持 pending。";

const char* kExecuteModePrompt =
    "[执行模式]\n"
    "工作区可用于正式修改。调试脚本、临时日志、截图和下载草稿写入临时目录，"
    "不要污染工作区。\n"
    "简单任务不要创建待办。复杂任务（多步骤、多文件、多次工具调用、"
    "跨轮完成）先调用 todo_write 创建 3-8 项待办，再开始执行。\n"
    "新任务替换旧待办；继续同一任务时更新现有状态。\n"
    "开始一项设为 in_progress，完成一项立即设为 completed，不要批量到最后。\n"
    "completed 必须填写 evidence，记录命令、退出码、测试结果、文件路径或实际观察。\n"
    "复杂任务必须包含“自查与验证”待办，并在最终回答前完成。\n"
    "没有证据时不得声称完成；无法验证时明确说明未验证及原因。\n"
    "最终回答必须包含：结果、验证依据、未覆盖/风险。";

}  // namespace

AgentService::AgentService(api::HttpTransport& transport, ApprovalBroker& approval,
                           EventCallback callback, agent::SshManager* ssh)
    : transport_(transport), approval_(approval), callback_(std::move(callback)),
      ssh_(ssh) {}

AgentService::~AgentService() { shutdown(); }

bool AgentService::start(domain::Connection connection,
                         std::vector<domain::Message> messages, bool stream,
                         std::string workspaceUtf8, int maxSteps,
                         std::string systemPrompt, domain::PersonaToolPolicy toolPolicy,
                         domain::ApprovalMode approvalMode, domain::ChatMode mode,
                         domain::TodoList todos, std::string scratchDir,
                         std::string sessionId, agent::SubagentGateway* subagents,
                         std::string& error, std::string remoteHostId,
                         std::string remoteRoot) {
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
                           remoteRoot = std::move(remoteRoot)]() mutable {
        run(std::move(connection), std::move(messages), stream, std::move(workspaceUtf8),
            maxSteps, std::move(systemPrompt), std::move(toolPolicy), approvalMode, mode,
            std::move(todos), std::move(scratchDir), std::move(sessionId), subagents,
            std::move(remoteHostId), std::move(remoteRoot));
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
                       std::string remoteHostId, std::string remoteRoot) {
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
    agent::SkillCatalog skills;
    skills.discover(workspace.root(), toolPolicy.allowedSkills);
    agent::MemoryStore memory;
    memory.reload(workspace.root());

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
    domain::PersonaToolPolicy effectivePolicy =
        agent::policyForChatMode(toolPolicy, mode);
    if (subagents == nullptr) {
        for (const auto& tool : agent::ToolRegistry::instance().tools()) {
            if (tool.source == "subagent" &&
                std::find(effectivePolicy.blockedTools.begin(),
                          effectivePolicy.blockedTools.end(),
                          tool.name) == effectivePolicy.blockedTools.end()) {
                effectivePolicy.blockedTools.push_back(tool.name);
            }
        }
    }
    auto tools = agent::schemasForPolicy(effectivePolicy);
    if (skills.empty()) {
        tools.erase(std::remove_if(tools.begin(), tools.end(),
                                   [](const domain::ToolSpec& tool) {
                                       return tool.name == "load_skill";
                                   }), tools.end());
    }
    const bool hasDelegateTool =
        std::any_of(tools.begin(), tools.end(), [](const domain::ToolSpec& tool) {
            return tool.name == "delegate";
        });
    const bool hasVisionTool =
        std::any_of(tools.begin(), tools.end(), [](const domain::ToolSpec& tool) {
            return tool.name == "inspect_image";
        });
    const bool subagentToolsAvailable =
        subagents != nullptr && subagents->available() &&
        (hasDelegateTool || hasVisionTool);
    const auto toolEnabled = [&](const std::string& name) {
        const auto tool = agent::ToolRegistry::instance().find(name);
        return tool.has_value() &&
               agent::toolEnabledByPolicy(*tool, effectivePolicy);
    };
    const auto appendPrompt = [&](const std::string& section) {
        if (section.empty()) return;
        if (!systemPrompt.empty()) systemPrompt += "\n\n";
        systemPrompt += section;
    };
    const std::string workspacePath = workspace.rootUtf8();
    if (remoteMode) {
        appendPrompt("当前远程工作区: " + remoteHostId + ":" + remoteRoot +
                     "\n文件工具的路径默认相对于远程根目录。"
                     "\n代码、构建、测试和日志都以远端为准；不要为了普通修改反复上传下载文件。");
        for (const char* name : {"AGENTS.md", "CLAUDE.md"}) {
            std::string readError;
            std::string instructions = remoteWorkspace->readRaw(name, readError);
            if (!instructions.empty()) {
                constexpr size_t kMaxInstructionBytes = 48u * 1024u;
                if (instructions.size() > kMaxInstructionBytes) {
                    instructions.resize(kMaxInstructionBytes);
                    instructions += "\n...[truncated]";
                }
                appendPrompt(std::string("远程项目说明（") + name + "）：\n" +
                             instructions);
            }
        }
    } else if (!workspacePath.empty()) {
        appendPrompt("当前工作空间: " + workspacePath +
                     "\n文件工具的路径默认相对于该目录。");
    }
    const bool codingContext =
        toolPolicy.enabledToolPacks.empty() ||
        std::find(toolPolicy.enabledToolPacks.begin(),
                  toolPolicy.enabledToolPacks.end(),
                  "coding") != toolPolicy.enabledToolPacks.end() ||
        std::find(toolPolicy.enabledToolPacks.begin(),
                  toolPolicy.enabledToolPacks.end(),
                  "remote") != toolPolicy.enabledToolPacks.end();
    if (codingContext) {
        const std::string map =
            remoteMode ? agent::buildRemoteRepoMap(*ssh_, remoteHostId, remoteRoot,
                                                    80, &cancelled_)
                       : agent::buildLocalRepoMap(workspace, 80);
        appendPrompt("仓库概览（只用于定位，不要臆测未列出的文件）：\n" + map);
    }
    domain::SubagentParentContext subagentParent;
    if (subagentToolsAvailable) {
        subagentParent.sessionId = sessionId;
        subagentParent.workspacePath = workspacePath;
        subagentParent.remoteHostId = remoteHostId;
        subagentParent.remoteRoot = remoteRoot;
        subagentParent.personaPrompt = parentPersonaPrompt;
        subagentParent.connection = parentConnection;
        subagentParent.toolPolicy = toolPolicy;
        subagentParent.mode = mode;
        if (hasDelegateTool) {
            appendPrompt(
                "[子代理]\n"
                "子代理是可选加速器，不是默认流程。优先自己完成任务。"
                "只有在多个独立调研分支、搜索空间大、需要独立验证或信息冲突时，"
                "才使用 delegate；简单问题、单文件读取、强顺序任务不要派发。"
                "单轮最多派发 3 个，优先 1-2 个。"
                "子代理只读，不修改工作区。最终回答前必须 subagent_wait 收集结果，"
                "关键结论必须自行交叉验证。子代理之间不能直接通信，"
                "需要传递结论时由父代理筛选后作为 delegate.context。");
        }
        if (hasVisionTool) {
            appendPrompt(
                "[视觉子代理]\n"
                "截图或本地图片先用 inspect_image 查看，只把文字报告带回主对话。"
                "不要用 read_file 读取图片，也不要把图片二进制或 data URL 放入消息。"
                "inspect_image 只支持本地工作区和会话 scratch 中的图片；"
                "远程工作区图片暂不支持。");
        }
    }
    std::string shellKinds;
    for (const auto& kind : agent::ShellService::availableShells()) {
        if (!shellKinds.empty()) shellKinds += ", ";
        shellKinds += kind;
    }
    if (!shellKinds.empty()) {
        appendPrompt("可用 shell: " + shellKinds +
                     "。默认 shell: " + shell_.kind() +
                     "。调用 run_command 时可用 shell 参数选择；省略则使用默认 shell。");
    }
    appendPrompt(memory.prompt());
    if (!skills.empty()) appendPrompt(skills.prompt());
    appendPrompt(mode == domain::ChatMode::Plan ? kPlanModePrompt
                                               : kExecuteModePrompt);
    appendPrompt(todoPrompt(todos));
    if (!scratchDir.empty()) {
        appendPrompt("临时目录: " + scratchDir +
                     "\n临时脚本、日志、截图和分析输出使用 scratch_file 写入该目录。"
                     "\n执行模式下的临时调试命令可使用 run_command workdir=scratch。");
    }

    const int64_t promptTokens = domain::estimateTextTokens(systemPrompt);
    const int64_t usedTokens = domain::estimateMessages(messages) + promptTokens;
    if (usedTokens * 100 >= modelInfo.contextWindow * 80) {
        CompactResult compacted;
        std::string compactError;
        if (compactHistory(*client, messages, 5, "auto", compacted, compactError)) {
            messages = compacted.messages;
            ChatEvent event;
            event.type = ChatEvent::Type::Compact;
            event.compactedMessages = compacted.messages;
            event.compactSummary = compacted.summary;
            emit(event);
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

        auto deniedMessage = [&](const domain::ToolCall& call) {
            domain::Message message;
            message.role = "tool";
            message.toolCallId = call.id;
            message.toolName = call.name;
            message.content = toolEnabled(call.name)
                                  ? "error: user denied this tool call"
                                  : "error: this tool is not available for the active persona";
            return message;
        };
        auto executeTool = [&](const domain::ToolCall& call,
                               int stepNumber) -> domain::Message {
            domain::Message message;
            message.role = "tool";
            message.toolCallId = call.id;
            message.toolName = call.name;
            const int timeoutSeconds =
                call.name == "run_command" || call.name == "ssh_exec" ||
                        call.name == "verify" || call.name == "diagnostics" ||
                        call.name.rfind("sftp_", 0) == 0
                    ? kCommandTimeoutSeconds
                    : kToolTimeoutSeconds;
            agent::ToolContext context{
                workspace, shell_, cancelled_,
                std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSeconds),
                &skills, &memory, ssh_, remoteWorkspace.get()};
            context.workspaceMutex = agent::workspaceMutexFor(workspace.root());
            context.scratchRoot = scratchPath;
            context.todos = &todos;
            context.checkpoints = &checkpoints;
            context.sessionId = sessionId;
            if (subagentToolsAvailable) {
                context.subagents = subagents;
                context.subagentParent = &subagentParent;
            }
            context.onTodosChanged = [this, stepNumber](const domain::TodoList& list) {
                ChatEvent changed;
                changed.type = ChatEvent::Type::Todo;
                changed.todos = list;
                changed.step = stepNumber;
                emit(changed);
            };
            if (isRemoteTool(call.name)) {
                const std::string callId = call.id;
                const std::string toolName = call.name;
                context.onOutput =
                    [this, callId, toolName, stepNumber](const std::string& chunk,
                                                         bool stderrStream) {
                        if (chunk.empty()) return;
                        ChatEvent output;
                        output.type = ChatEvent::Type::ToolOutput;
                        output.toolCallId = callId;
                        output.toolName = toolName;
                        output.toolOutput = chunk;
                        output.stderrStream = stderrStream;
                        output.step = stepNumber;
                        emit(output);
                    };
                context.onProgress =
                    [this, callId, toolName, stepNumber](int percent,
                                                         const std::string& label) {
                        ChatEvent progress;
                        progress.type = ChatEvent::Type::ToolProgress;
                        progress.toolCallId = callId;
                        progress.toolName = toolName;
                        progress.toolProgress = percent;
                        progress.toolDetail = label;
                        progress.step = stepNumber;
                        emit(progress);
                    };
            }
            try {
                const agent::ToolResult result =
                    agent::ToolRegistry::instance().execute(call.name, call.arguments,
                                                            context);
                message.content =
                    result.content.empty() ? "(empty)" : result.content;
            } catch (const std::exception& exception) {
                message.content = std::string("error: tool failed: ") + exception.what();
            } catch (...) {
                message.content = "error: tool failed with an unknown exception";
            }
            if (message.content.size() > kMaxToolResultBytes) {
                size_t cut = message.content.rfind('\n', kMaxToolResultBytes);
                if (cut == std::string::npos) cut = kMaxToolResultBytes;
                message.content.resize(cut);
                message.content += "\n...[truncated]";
            }
            return message;
        };
        auto appendResult = [&](domain::Message message) {
            ChatEvent resultEvent;
            resultEvent.type = ChatEvent::Type::ToolResult;
            resultEvent.message = message;
            resultEvent.step = step;
            emit(resultEvent);
            messages.push_back(std::move(message));
        };
        std::vector<std::future<domain::Message>> pendingReads;
        auto flushReads = [&]() {
            for (auto& future : pendingReads) appendResult(future.get());
            pendingReads.clear();
        };

        for (const auto& call : reply.message.toolCalls) {
            if (cancelled_.load()) {
                flushReads();
                ChatEvent event;
                event.type = ChatEvent::Type::Cancelled;
                event.step = step;
                emit(event);
                running_ = false;
                return;
            }

            bool denied = !toolEnabled(call.name);
            const bool requireApproval = domain::approvalRequired(
                approvalMode, agent::ToolRegistry::instance().needsApproval(call.name));
            if (!denied && requireApproval) {
                const std::string detail = agent::ToolRegistry::instance().approvalDetail(
                    call.name, call.arguments);
                std::string approvalScope = call.name;
                std::string approvalScopeLabel;
                if (call.name == "ssh_exec" || call.name == "ssh_inspect" ||
                    call.name == "ssh_service_action" ||
                    call.name.rfind("sftp_", 0) == 0) {
                    std::string parseError;
                    const core::Json args =
                        core::Json::parse(call.arguments, &parseError);
                    if (parseError.empty() && args.isObject()) {
                        if (const core::Json* host = args.find("host");
                            host != nullptr && host->isString()) {
                            approvalScope += ":" + host->string();
                            approvalScopeLabel = "该主机";
                        }
                    }
                } else if (call.name == "run_command") {
                    // Remembering the tool alone would exempt every later
                    // command, so narrow the grant to the command program.
                    std::string parseError;
                    const core::Json args =
                        core::Json::parse(call.arguments, &parseError);
                    if (parseError.empty() && args.isObject()) {
                        if (const core::Json* command = args.find("command");
                            command != nullptr && command->isString()) {
                            const std::string program = commandProgram(
                                command->string());
                            if (!program.empty()) {
                                approvalScope += ":" + program;
                                approvalScopeLabel = program + " 命令";
                            }
                        }
                    }
                }
                const ApprovalDecision decision =
                    approval_.request(approvalScope, detail, approvalScope,
                                      approvalScopeLabel, cancelled_);
                if (cancelled_.load()) {
                    flushReads();
                    ChatEvent event;
                    event.type = ChatEvent::Type::Cancelled;
                    event.step = step;
                    emit(event);
                    running_ = false;
                    return;
                }
                denied = decision == ApprovalDecision::Deny;
            }

            if (denied) {
                flushReads();
                appendResult(deniedMessage(call));
            } else if (isParallelReadTool(call.name)) {
                if (pendingReads.size() >= 4) flushReads();
                pendingReads.push_back(std::async(
                    std::launch::async,
                    [&, call, step]() { return executeTool(call, step); }));
            } else {
                flushReads();
                if (isRemoteTool(call.name)) {
                    ChatEvent started;
                    started.type = ChatEvent::Type::ToolStarted;
                    started.toolCallId = call.id;
                    started.toolName = call.name;
                    started.toolDetail =
                        agent::ToolRegistry::instance().approvalDetail(call.name,
                                                                       call.arguments);
                    started.step = step;
                    emit(started);
                }
                appendResult(executeTool(call, step));
            }

            if (cancelled_.load()) {
                flushReads();
                ChatEvent event;
                event.type = ChatEvent::Type::Cancelled;
                event.step = step;
                emit(event);
                running_ = false;
                return;
            }
        }
        flushReads();
    }

    ChatEvent errorEvent;
    errorEvent.type = ChatEvent::Type::Error;
    errorEvent.error = "max steps reached without a final answer";
    emit(errorEvent);
    running_ = false;
}

}  // namespace app
