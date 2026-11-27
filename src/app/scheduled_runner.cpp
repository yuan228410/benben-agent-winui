#include "app/scheduled_runner.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <utility>
#include <vector>

#include "app/agent_service.hpp"
#include "app/approval.hpp"
#include "app/scratch_store.hpp"
#include "core/log.hpp"
#include "core/utf8.hpp"
#include "storage/session_store.hpp"

namespace app {

ScheduledRunner::ScheduledRunner(api::HttpTransportFactory& transportFactory,
                                 Callback callback)
    : transportFactory_(transportFactory),
      transport_(transportFactory.create()),
      callback_(std::move(callback)), worker_([this] { workerLoop(); }) {}

ScheduledRunner::~ScheduledRunner() { shutdown(); }

bool ScheduledRunner::start(const std::string& taskId, const std::string& title,
                            const std::string& prompt, domain::Connection connection,
                            std::string workspace, bool stream,
                            std::string systemPrompt, domain::PersonaToolPolicy toolPolicy,
                            domain::ApprovalMode approvalMode, std::string personaId,
                            std::string workspaceId, std::string& error) {
    Job job;
    job.taskId = taskId;
    job.title = title;
    job.prompt = prompt;
    job.connection = std::move(connection);
    job.workspace = std::move(workspace);
    job.stream = stream;
    job.systemPrompt = std::move(systemPrompt);
    job.toolPolicy = std::move(toolPolicy);
    job.approvalMode = approvalMode;
    job.personaId = std::move(personaId);
    job.workspaceId = std::move(workspaceId);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) {
            error = "scheduled runner is shutting down";
            return false;
        }
        queue_.push_back(std::move(job));
    }
    error.clear();
    condition_.notify_one();
    return true;
}

void ScheduledRunner::cancel() {
    cancelled_ = true;
    transport_->cancel();
    condition_.notify_all();
}

void ScheduledRunner::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ && !worker_.joinable()) return;
        stopping_ = true;
        queue_.clear();
        cancelled_ = true;
    }
    transport_->cancel();
    condition_.notify_all();
    if (worker_.joinable()) worker_.join();
    running_ = false;
}

void ScheduledRunner::workerLoop() {
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            condition_.wait(lock, [&] { return stopping_ || !queue_.empty(); });
            if (stopping_ && queue_.empty()) return;
            job = std::move(queue_.front());
            queue_.pop_front();
        }
        running_ = true;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cancelled_ = stopping_;
        }
        run(std::move(job));
        running_ = false;
    }
}

void ScheduledRunner::run(Job job) {
    std::string taskId = std::move(job.taskId);
    std::string title = std::move(job.title);
    std::string prompt = std::move(job.prompt);
    domain::Connection connection = std::move(job.connection);
    std::string workspace = std::move(job.workspace);
    const bool stream = job.stream;
    std::string systemPrompt = std::move(job.systemPrompt);
    domain::PersonaToolPolicy toolPolicy = std::move(job.toolPolicy);
    const domain::ApprovalMode approvalMode = job.approvalMode;
    std::string personaId = std::move(job.personaId);
    std::string workspaceId = std::move(job.workspaceId);

    ScheduledResult result;
    result.taskId = taskId;
    result.title = title;

    storage::SessionStore sessions;
    storage::SessionMeta meta;
    std::string sessionError;
    if (!sessions.create(connection.model,
                         personaId.empty() ? "default" : personaId,
                         workspaceId.empty() ? "scheduled" : workspaceId, workspace,
                         meta, sessionError)) {
        result.error = "cannot create session: " + sessionError;
        running_ = false;
        if (callback_) callback_(result);
        return;
    }
    result.sessionUuid = meta.uuid;
    if (!title.empty()) {
        sessions.setTitle(meta, title, sessionError);
    }

    domain::Message user;
    user.role = "user";
    user.content = prompt;
    sessions.appendMessage(meta, user, sessionError);

    std::mutex mutex;
    std::condition_variable condition;
    bool finished = false;
    bool ok = false;
    bool cancelled = false;
    std::string error;
    std::vector<domain::Message> produced;
    std::vector<std::string> usedTools;

    ApprovalBroker* brokerPtr = nullptr;
    ApprovalBroker approval([&brokerPtr](const ApprovalRequest& request) {
        if (brokerPtr != nullptr) {
            brokerPtr->respond(request.id, ApprovalDecision::Deny);
        }
    });
    brokerPtr = &approval;

    AgentService agent(*transport_, transportFactory_, approval,
                       [&](const ChatEvent& event) {
        std::lock_guard<std::mutex> lock(mutex);
        switch (event.type) {
            case ChatEvent::Type::AssistantMessage:
                produced.push_back(event.message);
                break;
            case ChatEvent::Type::ToolResult:
                produced.push_back(event.message);
                if (!event.message.toolName.empty() &&
                    std::find(usedTools.begin(), usedTools.end(),
                              event.message.toolName) == usedTools.end()) {
                    usedTools.push_back(event.message.toolName);
                }
                break;
            case ChatEvent::Type::Done:
                finished = true;
                ok = true;
                condition.notify_all();
                break;
            case ChatEvent::Type::Error:
                finished = true;
                ok = false;
                error = event.error;
                condition.notify_all();
                break;
            case ChatEvent::Type::Cancelled:
                finished = true;
                ok = false;
                cancelled = true;
                condition.notify_all();
                break;
            default:
                break;
        }
    });

    std::vector<domain::Message> messages{user};
    const std::string scratchDir = app::ScratchStore().scheduledDir(taskId);
    if (!agent.start(connection, messages, stream, workspace, 25,
                     std::move(systemPrompt), std::move(toolPolicy), approvalMode,
                     domain::ChatMode::Execute, domain::TodoList{}, scratchDir,
                     {}, nullptr, error)) {
        result.error = error;
        running_ = false;
        if (callback_) callback_(result);
        return;
    }

    {
        std::unique_lock<std::mutex> lock(mutex);
        condition.wait_for(lock, std::chrono::minutes(30),
                           [&] { return finished || cancelled_.load(); });
        if (!finished) {
            cancelled = cancelled_.load();
            ok = false;
            if (!cancelled) error = "scheduled task timed out";
        }
    }
    if (cancelled_.load()) {
        cancelled = true;
        ok = false;
    }
    agent.cancel();
    agent.shutdown();

    for (const auto& message : produced) {
        sessions.appendMessage(meta, message, sessionError);
    }

    result.ok = ok;
    result.error = cancelled ? "cancelled" : error;
    result.usedTools = usedTools;
    for (auto it = produced.rbegin(); it != produced.rend(); ++it) {
        if (it->role == "assistant" && !it->content.empty()) {
            result.summary = it->content;
            break;
        }
    }
    if (result.summary.size() > 2000) result.summary.resize(2000);

    running_ = false;
    if (callback_) callback_(result);
}

}  // namespace app
