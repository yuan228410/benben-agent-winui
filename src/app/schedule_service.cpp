#include "app/schedule_service.hpp"

#include <utility>

namespace app {

ScheduleService::ScheduleService(api::HttpTransportFactory& transportFactory,
                                 DueCallback due, DoneCallback done)
    : scheduler_(std::make_unique<Scheduler>(std::move(due))),
      runner_(std::make_unique<ScheduledRunner>(transportFactory,
                                                std::move(done))) {}

ScheduleService::~ScheduleService() { shutdown(); }

bool ScheduleService::start(std::string& error) { return scheduler_->start(error); }

void ScheduleService::shutdown() {
    if (scheduler_) scheduler_->stop();
    if (runner_) runner_->shutdown();
}

bool ScheduleService::reload(std::string& error) {
    return scheduler_->reload(error);
}

std::vector<storage::ScheduleTask> ScheduleService::tasks() const {
    return scheduler_->tasks();
}

bool ScheduleService::save(const std::vector<storage::ScheduleTask>& tasks,
                           std::string& error) {
    return scheduler_->saveTasks(tasks, error);
}

bool ScheduleService::saveText(const std::string& text, std::string& error) {
    return scheduler_->saveText(text, error);
}

bool ScheduleService::setEnabled(const std::string& id, bool enabled,
                                 std::string& error) {
    return scheduler_->setEnabled(id, enabled, error);
}

void ScheduleService::setResult(const std::string& id,
                                const std::string& result,
                                const std::vector<std::string>& usedTools) {
    scheduler_->setResult(id, result, usedTools);
}

const std::wstring& ScheduleService::path() const { return scheduler_->path(); }

bool ScheduleService::startRun(
    const std::string& taskId, const std::string& title,
    const std::string& prompt, domain::Connection connection,
    std::string workspace, bool stream, std::string systemPrompt,
    domain::PersonaToolPolicy toolPolicy, domain::ApprovalMode approvalMode,
    std::string personaId, std::string workspaceId, std::string& error) {
    return runner_->start(taskId, title, prompt, std::move(connection),
                          std::move(workspace), stream, std::move(systemPrompt),
                          std::move(toolPolicy), approvalMode,
                          std::move(personaId), std::move(workspaceId), error);
}

void ScheduleService::cancelRun() {
    if (runner_) runner_->cancel();
}

bool ScheduleService::running() const {
    return runner_ != nullptr && runner_->running();
}

}  // namespace app
