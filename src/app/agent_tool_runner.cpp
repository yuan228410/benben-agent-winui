#include "app/agent_tool_runner.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <exception>
#include <future>
#include <utility>

#include "agent/computer_tools.hpp"
#include "agent/tool_packs.hpp"
#include "api/http.hpp"
#include "core/json.hpp"
#include "core/utf8.hpp"

namespace app {
namespace {

constexpr int kToolTimeoutSeconds = 300;
constexpr int kCommandTimeoutSeconds = 600;
constexpr size_t kMaxToolResultBytes = 256u * 1024u;
constexpr size_t kMaxComputerObservations = 2;
constexpr char kComputerObservationPrefix[] = "[computer observation]";

bool isComputerObservation(const domain::Message& message) {
    return message.role == "user" &&
           message.content.rfind(kComputerObservationPrefix, 0) == 0;
}

void pruneComputerObservations(std::vector<domain::Message>& messages) {
    size_t seen = 0;
    for (size_t i = messages.size(); i-- > 0;) {
        if (!isComputerObservation(messages[i])) continue;
        ++seen;
        if (seen > kMaxComputerObservations) {
            messages.erase(messages.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
}

bool isRemoteTool(const std::string& name) {
    return name == "ssh_exec" || name == "ssh_inspect" ||
           name == "ssh_service_action" || name.rfind("sftp_", 0) == 0;
}

bool isParallelReadTool(const std::string& name) {
    return name == "list_dir" || name == "read_file" || name == "read_files" ||
           name == "file_outline" || name == "search" || name == "glob" ||
           name == "file_info" || name == "git_status" || name == "git_diff" ||
           name == "git_log" || name == "git_show" || name == "git_blame" ||
           name == "project_info" || name == "current_datetime" ||
           name == "list_shells" || name == "load_skill" ||
           name == "search_memory";
}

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
    const size_t slash = program.find_last_of("/\\");
    if (slash != std::string::npos) program = program.substr(slash + 1);
    if (program.size() > 4 && program.compare(program.size() - 4, 4, ".exe") == 0) {
        program = program.substr(0, program.size() - 4);
    }
    if (program.empty()) return {};
    for (const char c : program) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                        c == '.' || c == '+';
        if (!ok) return {};
    }
    return program;
}

}  // namespace

AgentToolRunner::AgentToolRunner(AgentToolRunContext context)
    : context_(std::move(context)) {}

bool AgentToolRunner::toolEnabled(const std::string& name) const {
    if (agent::isComputerToolName(name.c_str()) &&
        !context_.computerUse.enabled) {
        return false;
    }
    const auto tool = agent::ToolRegistry::instance().find(name);
    return tool.has_value() &&
           agent::toolEnabledByPolicy(*tool, context_.effectivePolicy);
}

domain::Message AgentToolRunner::deniedMessage(const domain::ToolCall& call) const {
    domain::Message message;
    message.role = "tool";
    message.toolCallId = call.id;
    message.toolName = call.name;
    message.content =
        toolEnabled(call.name)
            ? "error: user denied this tool call"
            : "error: this tool is not available for the active persona";
    return message;
}

domain::Message AgentToolRunner::executeTool(const domain::ToolCall& call,
                                             int step) {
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
        context_.workspace, context_.shell, context_.cancelled,
        std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSeconds),
        &context_.skills, &context_.memory, context_.ssh,
        context_.remoteWorkspace};
    context.workspaceMutex =
        agent::workspaceMutexFor(context_.workspace.root());
    context.scratchRoot = context_.scratchPath;
    context.todos = &context_.todos;
    context.checkpoints = &context_.checkpoints;
    context.sessionId = context_.sessionId;
    context.httpFactory = &context_.httpFactory;
    context.computer = context_.computer;
    context.computerUse = context_.computerUse;
    context.includeComputerImages = context_.includeComputerImages;
    context.useVisionSubagent = context_.useVisionSubagent;
    if (context_.subagentToolsAvailable) {
        context.subagents = context_.subagents;
        context.subagentParent = context_.subagentParent;
    }
    context.onTodosChanged = [this, step](const domain::TodoList& list) {
        ChatEvent changed;
        changed.type = ChatEvent::Type::Todo;
        changed.todos = list;
        changed.step = step;
        context_.emit(changed);
    };
    if (isRemoteTool(call.name)) {
        const std::string callId = call.id;
        const std::string toolName = call.name;
        context.onOutput = [this, callId, toolName, step](const std::string& chunk,
                                                          bool stderrStream) {
            if (chunk.empty()) return;
            ChatEvent output;
            output.type = ChatEvent::Type::ToolOutput;
            output.toolCallId = callId;
            output.toolName = toolName;
            output.toolOutput = chunk;
            output.stderrStream = stderrStream;
            output.step = step;
            context_.emit(output);
        };
        context.onProgress = [this, callId, toolName, step](
                                 int percent, const std::string& label) {
            ChatEvent progress;
            progress.type = ChatEvent::Type::ToolProgress;
            progress.toolCallId = callId;
            progress.toolName = toolName;
            progress.toolProgress = percent;
            progress.toolDetail = label;
            progress.step = step;
            context_.emit(progress);
        };
    }
    try {
        const agent::ToolResult result =
            agent::ToolRegistry::instance().execute(call.name, call.arguments,
                                                    context);
        message.content = result.content.empty() ? "(empty)" : result.content;
        message.images = result.images;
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
}

AgentToolRunResult AgentToolRunner::run(
    const std::vector<domain::ToolCall>& calls, int step,
    std::vector<domain::Message>& messages) {
    std::vector<std::string> pendingObservationImages;
    const auto appendResult = [&](domain::Message message) {
        std::vector<std::string> images = std::move(message.images);
        message.images.clear();
        ChatEvent resultEvent;
        resultEvent.type = ChatEvent::Type::ToolResult;
        resultEvent.message = message;
        resultEvent.step = step;
        context_.emit(resultEvent);
        messages.push_back(std::move(message));
        for (auto& image : images) {
            if (pendingObservationImages.size() >= 4) {
                pendingObservationImages.erase(pendingObservationImages.begin());
            }
            pendingObservationImages.push_back(std::move(image));
        }
    };
    std::vector<std::future<domain::Message>> pendingReads;
    const auto appendObservation = [&]() {
        if (pendingObservationImages.empty()) return;
        domain::Message observation;
        observation.role = "user";
        observation.content =
            std::string(kComputerObservationPrefix) +
            " Screenshot attached for the latest Computer Use action. "
            "Use the metadata in the preceding tool result to map image "
            "coordinates to screen coordinates.";
        observation.images = std::move(pendingObservationImages);
        pendingObservationImages.clear();
        messages.push_back(std::move(observation));
        pruneComputerObservations(messages);
    };
    const auto flushReads = [&]() {
        for (auto& future : pendingReads) appendResult(future.get());
        pendingReads.clear();
    };
    const auto cancel = [&]() {
        flushReads();
        ChatEvent event;
        event.type = ChatEvent::Type::Cancelled;
        event.step = step;
        context_.emit(event);
        return AgentToolRunResult::Cancelled;
    };

    for (const auto& call : calls) {
        if (context_.cancelled.load()) return cancel();

        bool denied = !toolEnabled(call.name);
        const bool computerAuto =
            context_.computerUse.fullAuto &&
            agent::isComputerToolName(call.name.c_str());
        const bool requireApproval =
            !computerAuto &&
            domain::approvalRequired(
                context_.approvalMode,
                agent::ToolRegistry::instance().needsApproval(call.name));
        if (!denied && requireApproval) {
            const std::string detail =
                agent::ToolRegistry::instance().approvalDetail(call.name,
                                                               call.arguments);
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
                std::string parseError;
                const core::Json args =
                    core::Json::parse(call.arguments, &parseError);
                if (parseError.empty() && args.isObject()) {
                    if (const core::Json* command = args.find("command");
                        command != nullptr && command->isString()) {
                        const std::string program =
                            commandProgram(command->string());
                        if (!program.empty()) {
                            approvalScope += ":" + program;
                            approvalScopeLabel = program + " 命令";
                        }
                    }
                }
            }
            const ApprovalDecision decision = context_.approval.request(
                approvalScope, detail, approvalScope, approvalScopeLabel,
                context_.cancelled);
            if (context_.cancelled.load()) return cancel();
            denied = decision == ApprovalDecision::Deny;
        }

        if (denied) {
            flushReads();
            appendResult(deniedMessage(call));
        } else if (isParallelReadTool(call.name)) {
            if (pendingReads.size() >= 4) flushReads();
            pendingReads.push_back(std::async(
                std::launch::async,
                [this, call, step]() { return executeTool(call, step); }));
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
                context_.emit(started);
            }
            appendResult(executeTool(call, step));
        }

        if (context_.cancelled.load()) return cancel();
    }
    flushReads();
    appendObservation();
    return AgentToolRunResult::Completed;
}

}  // namespace app
