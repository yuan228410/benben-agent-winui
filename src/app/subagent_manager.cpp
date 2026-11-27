#include "app/subagent_manager.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <utility>

#include "agent/image_input.hpp"
#include "agent/subagent_tools.hpp"
#include "agent/tool_packs.hpp"
#include "agent/tools.hpp"
#include "api/chat_client.hpp"
#include "app/agent_service.hpp"
#include "app/approval.hpp"
#include "core/utf8.hpp"

namespace app {
namespace {

constexpr char kVisionProfileId[] = "vision";

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

bool contains(const std::vector<std::string>& values, const std::string& value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

domain::SubagentProfile selectProfile(const domain::SubagentConfig& config,
                                      domain::SubagentKind kind) {
    const std::string id = domain::subagentKindName(kind);
    for (const auto& profile : config.profiles) {
        if (profile.enabled && profile.id == id) return profile;
    }
    for (const auto& profile : config.profiles) {
        if (profile.enabled && profile.id != kVisionProfileId) return profile;
    }
    return {};
}

bool hasEnabledProfile(const domain::SubagentConfig& config, const char* id) {
    return std::any_of(config.profiles.begin(), config.profiles.end(),
                       [id](const domain::SubagentProfile& profile) {
                           return profile.enabled && profile.id == id;
                       });
}

std::string truncateUtf8(const std::string& text, size_t limit) {
    if (text.size() <= limit) return text;
    size_t end = limit;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u) {
        --end;
    }
    return text.substr(0, end) + "...";
}

domain::PersonaToolPolicy readOnlyChildPolicy(
    const domain::SubagentConfig& config,
    const domain::SubagentProfile& profile,
    const domain::PersonaToolPolicy& parentPolicy) {
    const std::vector<std::string> hard =
        profile.allowedTools.empty() ? domain::defaultSubagentTools()
                                     : profile.allowedTools;
    const std::vector<std::string> safe = domain::defaultSubagentTools();
    std::vector<std::string> selected;
    for (const auto& name : hard) {
        if (!contains(safe, name)) continue;
        if (name == "http_fetch" && !config.settings.allowHttp) continue;
        if ((name == "ssh_list_hosts" || name == "ssh_inspect" ||
             name.rfind("sftp_", 0) == 0) &&
            !config.settings.allowSshRead) {
            continue;
        }
        const auto tool = agent::ToolRegistry::instance().find(name);
        if (!tool || tool->source == "mcp" || tool->source == "subagent") continue;
        if (config.settings.inheritPersonaTools &&
            !agent::toolEnabledByPolicy(*tool, parentPolicy)) {
            continue;
        }
        if (!contains(selected, name)) selected.push_back(name);
    }
    domain::PersonaToolPolicy child;
    child.allowedTools = selected;
    child.planModeTools = selected;
    child.blockedTools = parentPolicy.blockedTools;
    for (const auto& tool : agent::ToolRegistry::instance().tools()) {
        if (!contains(selected, tool.name) && !contains(child.blockedTools, tool.name)) {
            child.blockedTools.push_back(tool.name);
        }
    }
    return child;
}

std::string childSystemPrompt(const domain::SubagentProfile& profile,
                              const std::string& parentPrompt) {
    std::string prompt = profile.systemPrompt;
    if (!parentPrompt.empty()) {
        prompt += "\n\n父人设规则（仅用于风格和边界，不覆盖子代理只读限制）：\n" +
                  parentPrompt;
    }
    prompt +=
        "\n\n你不能联系其他子代理，也不能修改父会话 todo、长期记忆或工作区。"
        "如果缺少信息，将问题写入 Open Questions 返回父代理。";
    return prompt;
}

}  // namespace

struct SubagentManager::Task {
    domain::SubagentSnapshot snapshot;
    domain::SubagentProfile profile;
    domain::SubagentParentContext parent;
    std::string context;
    std::thread thread;
    std::unique_ptr<api::HttpTransport> transport;
    std::unique_ptr<ApprovalBroker> approval;
    std::unique_ptr<AgentService> agent;
    std::atomic<bool> cancelRequested{false};
    bool terminal = false;
    bool consumed = false;
};

SubagentManager::SubagentManager(std::wstring settingsDirectory,
                                 agent::SshManager* ssh,
                                 api::HttpTransportFactory& transportFactory,
                                 UpdateCallback callback)
    : store_(std::move(settingsDirectory)), ssh_(ssh),
      transportFactory_(transportFactory), callback_(std::move(callback)) {
    std::string error;
    if (!loadConfig(error) && !error.empty()) {
        config_ = domain::defaultSubagentConfig();
    }
    refreshTools();
}

SubagentManager::~SubagentManager() { shutdown(); }

std::string SubagentManager::configPath() const {
    return core::toUtf8(store_.path());
}

std::string SubagentManager::configJson() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return store_.json(config_);
}

bool SubagentManager::loadConfig(std::string& error) {
    domain::SubagentConfig loaded;
    if (!store_.load(loaded, error)) {
        config_ = domain::defaultSubagentConfig();
        return false;
    }
    config_ = std::move(loaded);
    return true;
}

bool SubagentManager::setConfig(const domain::SubagentConfig& config,
                                std::string& error) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        reconfiguring_ = true;
    }
    cancelAllAndJoin();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        config_ = config;
        reconfiguring_ = false;
    }
    if (!store_.save(config_, error)) return false;
    refreshTools();
    return true;
}

bool SubagentManager::applyConfigJson(const std::string& text, std::string& error) {
    domain::SubagentConfig config;
    if (!store_.parse(text, config, error)) return false;
    return setConfig(config, error);
}

bool SubagentManager::enableRecommended(std::string& error) {
    domain::SubagentConfig config;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        config = config_;
    }
    if (config.profiles.empty()) config = domain::defaultSubagentConfig();
    bool hasExplore = false;
    bool hasReview = false;
    for (auto& profile : config.profiles) {
        if (profile.id == "explore") {
            profile.enabled = true;
            hasExplore = true;
        } else if (profile.id == "review") {
            profile.enabled = true;
            hasReview = true;
        }
    }
    if (!hasExplore || !hasReview) {
        const auto defaults = domain::defaultSubagentConfig().profiles;
        for (const auto& profile : defaults) {
            if ((!hasExplore && profile.id == "explore") ||
                (!hasReview && profile.id == "review")) {
                auto copy = profile;
                copy.enabled = true;
                config.profiles.push_back(std::move(copy));
            }
        }
    }
    return setConfig(config, error);
}

bool SubagentManager::reload(std::string& error) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        reconfiguring_ = true;
    }
    cancelAllAndJoin();
    domain::SubagentConfig loaded;
    if (!store_.load(loaded, error)) {
        std::lock_guard<std::mutex> lock(mutex_);
        reconfiguring_ = false;
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        config_ = std::move(loaded);
        reconfiguring_ = false;
    }
    refreshTools();
    return true;
}

bool SubagentManager::available() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return domain::subagentAvailable(config_);
}

bool SubagentManager::delegateAvailable() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::any_of(config_.profiles.begin(), config_.profiles.end(),
                       [](const domain::SubagentProfile& profile) {
                           return profile.enabled && profile.id != kVisionProfileId;
                       });
}

bool SubagentManager::visionAvailable() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return hasEnabledProfile(config_, kVisionProfileId);
}

bool SubagentManager::inspectImage(const domain::ImageInspectRequest& request,
                                   const domain::SubagentParentContext& parent,
                                   std::atomic<bool>* cancelled, std::string& report,
                                   std::string& error) {
    report.clear();
    error.clear();
    if (!parent.remoteHostId.empty()) {
        error = "inspect_image currently supports local workspaces only";
        return false;
    }
    domain::SubagentProfile profile;
    domain::SubagentSettings settings;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shuttingDown_ || reconfiguring_) {
            error = "subagents are restarting";
            return false;
        }
        for (const auto& item : config_.profiles) {
            if (item.id == kVisionProfileId && item.enabled) {
                profile = item;
                break;
            }
        }
        settings = config_.settings;
    }
    if (profile.id.empty()) {
        error = "vision subagent profile is not enabled";
        return false;
    }
    if (request.question.empty()) {
        error = "question is required";
        return false;
    }
    if (profile.systemPrompt.empty()) {
        profile.systemPrompt = domain::defaultVisionProfile().systemPrompt;
    }
    if (cancelled != nullptr && cancelled->load()) {
        error = "cancelled";
        return false;
    }
    std::vector<std::string> images;
    if (!agent::loadImageInputs(request.paths, parent.workspacePath,
                                request.scratchPath, images, error)) {
        return false;
    }
    domain::Connection connection = parent.connection;
    if (!profile.model.empty()) connection.model = profile.model;
    auto transport = transportFactory_.create();
    auto client = api::makeChatClient(*transport, std::move(connection));
    client->setCancellation(cancelled);
    client->setMaxRetries(1);
    client->setTimeoutSeconds(std::max(30, profile.timeoutSeconds));
    domain::Message system;
    system.role = "system";
    system.content = profile.systemPrompt;
    domain::Message user;
    user.role = "user";
    user.content = request.question;
    user.images = std::move(images);
    std::vector<domain::Message> messages;
    messages.push_back(std::move(system));
    messages.push_back(std::move(user));
    domain::ChatReply reply;
    if (!client->chat(messages, false, {}, reply, error)) return false;
    if (reply.message.content.empty()) {
        error = "vision model returned no report";
        return false;
    }
    report = truncateUtf8(reply.message.content,
                          static_cast<size_t>(std::max(1000, settings.reportMaxChars)));
    return true;
}

void SubagentManager::refreshTools() {
    bool enabled = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        enabled = domain::subagentAvailable(config_);
    }
    agent::ToolRegistry::instance().removeSource("subagent");
    if (enabled) {
        agent::registerSubagentTools(agent::ToolRegistry::instance(), this);
    }
}

std::string SubagentManager::delegate(const domain::SubagentRequest& request,
                                      const domain::SubagentParentContext& parent,
                                      std::string& error) {
    const auto delegateTool = agent::ToolRegistry::instance().find("delegate");
    if (!delegateTool ||
        !agent::toolEnabledByPolicy(*delegateTool, parent.toolPolicy)) {
        error = "delegate is not allowed for the active persona";
        return {};
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (shuttingDown_ || reconfiguring_) {
        error = "subagents are restarting";
        return {};
    }
    if (!std::any_of(config_.profiles.begin(), config_.profiles.end(),
                     [](const domain::SubagentProfile& profile) {
                         return profile.enabled && profile.id != kVisionProfileId;
                     })) {
        error = "subagents are not enabled";
        return {};
    }
    const auto profile = selectProfile(config_, request.kind);
    if (profile.id.empty() || !profile.enabled) {
        error = "no enabled subagent profile is available";
        return {};
    }
    int pending = 0;
    for (const auto& task : tasks_) {
        if (!task->terminal) ++pending;
    }
    if (pending >= config_.settings.queueLimit) {
        error = "subagent queue is full";
        return {};
    }
    auto task = std::make_shared<Task>();
    task->profile = profile;
    task->parent = parent;
    task->context = request.context;
    task->snapshot.id = "sa_" + std::to_string(nextId_++);
    task->snapshot.sessionId = parent.sessionId;
    task->snapshot.profileId = profile.id;
    task->snapshot.kind = request.kind;
    task->snapshot.name = request.name.empty()
                              ? profile.name + " · " + request.task.substr(0, 40)
                              : request.name;
    task->snapshot.task = request.task;
    task->snapshot.createdAt = nowMs();
    task->snapshot.status = domain::SubagentStatus::Queued;
    tasks_.push_back(task);
    startQueuedLocked();
    return task->snapshot.id;
}

void SubagentManager::startQueuedLocked() {
    if (shuttingDown_) return;
    const int maxConcurrent = std::max(1, config_.settings.maxConcurrent);
    for (const auto& task : tasks_) {
        if (active_ >= maxConcurrent) break;
        if (task->terminal || task->thread.joinable()) continue;
        task->snapshot.status = domain::SubagentStatus::Running;
        task->snapshot.startedAt = nowMs();
        ++active_;
        task->thread = std::thread([this, task] { worker(task); });
    }
}

void SubagentManager::worker(TaskPtr task) {
    publish(task);
    if (task->cancelRequested.load()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            finishLocked(task, domain::SubagentStatus::Cancelled, "cancelled");
            --active_;
            startQueuedLocked();
        }
        publish(task);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        task->transport = transportFactory_.create();
        task->approval = std::make_unique<ApprovalBroker>(
            [](const ApprovalRequest&) {});
        auto weak = std::weak_ptr<Task>(task);
        task->agent = std::make_unique<AgentService>(
            *task->transport, transportFactory_, *task->approval,
            [this, weak](const ChatEvent& event) {
                auto current = weak.lock();
                if (!current) return;
                bool changed = false;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (current->terminal) return;
                    if (event.type == ChatEvent::Type::ToolStarted &&
                        !event.toolName.empty()) {
                        current->snapshot.currentTool = event.toolName;
                        changed = true;
                    } else if (event.type == ChatEvent::Type::AssistantMessage &&
                               !event.message.content.empty()) {
                        current->snapshot.report = event.message.content;
                        changed = true;
                    } else if (event.type == ChatEvent::Type::Done) {
                        current->snapshot.promptTokens = event.usage.promptTokens;
                        current->snapshot.completionTokens = event.usage.completionTokens;
                        if (current->snapshot.report.empty()) {
                            finishLocked(current, domain::SubagentStatus::Failed,
                                         "subagent returned no report");
                        } else {
                            finishLocked(current, domain::SubagentStatus::Completed, {});
                        }
                        changed = true;
                        condition_.notify_all();
                    } else if (event.type == ChatEvent::Type::Error) {
                        finishLocked(current, domain::SubagentStatus::Failed,
                                     event.error.empty() ? "subagent failed" : event.error);
                        changed = true;
                        condition_.notify_all();
                    } else if (event.type == ChatEvent::Type::Cancelled) {
                        finishLocked(current, domain::SubagentStatus::Cancelled,
                                     "cancelled");
                        changed = true;
                        condition_.notify_all();
                    }
                }
                if (changed) publish(current);
            },
            ssh_);
    }

    const auto profile = task->profile;
    const auto parent = task->parent;
    domain::SubagentConfig config;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        config = config_;
    }
    const auto policy = readOnlyChildPolicy(config, profile, parent.toolPolicy);
    domain::Connection connection = parent.connection;
    if (!profile.model.empty()) connection.model = profile.model;
    std::string prompt = childSystemPrompt(profile, parent.personaPrompt);
    std::string content = task->snapshot.task;
    if (!task->context.empty()) {
        content += "\n\n父代理提供的上下文：\n" + task->context;
    }
    std::vector<domain::Message> messages;
    domain::Message user;
    user.role = "user";
    user.content = content;
    messages.push_back(std::move(user));
    std::string startError;
    if (!task->agent->start(connection, messages, false, parent.workspacePath,
                            std::max(1, profile.maxSteps), prompt, policy,
                            domain::ApprovalMode::FullAccess,
                            domain::ChatMode::Plan, domain::TodoList{}, {},
                            {}, nullptr, startError, parent.remoteHostId,
                            parent.remoteRoot)) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            finishLocked(task, domain::SubagentStatus::Failed,
                         startError.empty() ? "cannot start subagent" : startError);
            --active_;
            startQueuedLocked();
        }
        publish(task);
        return;
    }
    {
        std::unique_lock<std::mutex> lock(mutex_);
        const int timeout = std::max(30, profile.timeoutSeconds);
        if (!condition_.wait_for(lock, std::chrono::seconds(timeout), [&] {
                return task->terminal || shuttingDown_;
            })) {
            if (task->agent) task->agent->cancel();
            if (!task->terminal) {
                finishLocked(task, domain::SubagentStatus::Failed, "timed out");
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!task->terminal) {
            finishLocked(task, domain::SubagentStatus::Failed, "subagent stopped");
        }
        --active_;
        startQueuedLocked();
    }
    if (task->agent) task->agent->shutdown();
    publish(task);
}

void SubagentManager::finishLocked(const TaskPtr& task, domain::SubagentStatus status,
                                   const std::string& error) {
    if (task->terminal) return;
    task->snapshot.status = status;
    task->snapshot.error = error;
    task->snapshot.currentTool.clear();
    task->snapshot.finishedAt = nowMs();
    task->terminal = true;
    condition_.notify_all();
}

void SubagentManager::publish(const TaskPtr& task) {
    domain::SubagentSnapshot snapshot;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot = task->snapshot;
    }
    if (callback_) callback_(snapshot);
    condition_.notify_all();
}

bool SubagentManager::wait(const std::string& sessionId,
                           const std::vector<std::string>& ids, int timeoutSeconds,
                           std::vector<domain::SubagentSnapshot>& snapshots,
                           std::string& error) {
    std::unique_lock<std::mutex> lock(mutex_);
    const auto selected = [&] {
        std::vector<TaskPtr> result;
        for (const auto& task : tasks_) {
            if (task->snapshot.sessionId != sessionId) continue;
            if (!ids.empty() && !contains(ids, task->snapshot.id)) continue;
            result.push_back(task);
        }
        return result;
    }();
    if (selected.empty()) return true;
    const int timeout = std::max(1, timeoutSeconds);
    condition_.wait_for(lock, std::chrono::seconds(timeout), [&] {
        return shuttingDown_ ||
               std::all_of(selected.begin(), selected.end(),
                           [](const TaskPtr& task) { return task->terminal; });
    });
    for (const auto& task : selected) {
        snapshots.push_back(task->snapshot);
        if (task->terminal) task->consumed = true;
    }
    trimConsumedLocked();
    return true;
}

std::vector<domain::SubagentSnapshot> SubagentManager::list(
    const std::string& sessionId) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<domain::SubagentSnapshot> result;
    for (const auto& task : tasks_) {
        if (sessionId.empty() || task->snapshot.sessionId == sessionId) {
            result.push_back(task->snapshot);
        }
    }
    std::sort(result.begin(), result.end(),
              [](const domain::SubagentSnapshot& a,
                 const domain::SubagentSnapshot& b) {
                  return a.createdAt < b.createdAt;
              });
    return result;
}

bool SubagentManager::hasUnconsumed(const std::string& sessionId) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::any_of(tasks_.begin(), tasks_.end(),
                       [&](const TaskPtr& task) {
                           return task->snapshot.sessionId == sessionId &&
                                  (!task->terminal || !task->consumed);
                       });
}

bool SubagentManager::cancel(const std::string& id, std::string& error) {
    TaskPtr target;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& task : tasks_) {
            if (task->snapshot.id == id) {
                target = task;
                break;
            }
        }
        if (!target) {
            error = "subagent not found";
            return false;
        }
        target->cancelRequested = true;
        if (target->agent) target->agent->cancel();
        if (!target->terminal) {
            finishLocked(target, domain::SubagentStatus::Cancelled, "cancelled");
        }
        target->consumed = true;
    }
    publish(target);
    return true;
}

void SubagentManager::cancelSession(const std::string& sessionId) {
    std::vector<TaskPtr> cancelled;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& task : tasks_) {
            if (task->snapshot.sessionId != sessionId) continue;
            task->cancelRequested = true;
            if (task->agent) task->agent->cancel();
            if (!task->terminal) {
                finishLocked(task, domain::SubagentStatus::Cancelled, "session closed");
            }
            task->consumed = true;
            cancelled.push_back(task);
        }
    }
    for (const auto& task : cancelled) publish(task);
    condition_.notify_all();
}

bool SubagentManager::clearCompleted(const std::string& sessionId) {
    std::vector<TaskPtr> removed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = tasks_.begin(); it != tasks_.end();) {
            if ((*it)->snapshot.sessionId == sessionId && (*it)->terminal) {
                removed.push_back(*it);
                it = tasks_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (const auto& task : removed) {
        if (task->thread.joinable()) task->thread.join();
    }
    return true;
}

void SubagentManager::trimConsumedLocked() {
    constexpr size_t kKeepConsumed = 32;
    size_t consumedCount = 0;
    for (const auto& task : tasks_) {
        if (task->terminal && task->consumed) ++consumedCount;
    }
    if (consumedCount <= kKeepConsumed) return;
    size_t trim = consumedCount - kKeepConsumed;
    for (auto& task : tasks_) {
        if (!task->terminal || !task->consumed || trim == 0) continue;
        task->snapshot.report.clear();
        task->snapshot.task.clear();
        task->context.clear();
        --trim;
    }
}

void SubagentManager::cancelAllAndJoin() {
    std::vector<TaskPtr> all;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        all = tasks_;
        for (const auto& task : all) {
            task->cancelRequested = true;
            if (task->agent) task->agent->cancel();
            if (!task->terminal) {
                finishLocked(task, domain::SubagentStatus::Cancelled, "cancelled");
            }
        }
    }
    for (const auto& task : all) {
        if (task->thread.joinable()) task->thread.join();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    tasks_.clear();
    active_ = 0;
}

void SubagentManager::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shuttingDown_) return;
        shuttingDown_ = true;
    }
    cancelAllAndJoin();
    agent::ToolRegistry::instance().removeSource("subagent");
}

}  // namespace app
