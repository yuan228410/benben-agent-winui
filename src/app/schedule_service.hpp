#pragma once

#include <memory>
#include <string>
#include <vector>

#include "app/scheduled_runner.hpp"
#include "app/scheduler.hpp"
#include "domain/approval.hpp"
#include "domain/persona.hpp"
#include "storage/schedule_store.hpp"

namespace app {

class ScheduleService {
public:
    using DueCallback = Scheduler::Callback;
    using DoneCallback = ScheduledRunner::Callback;

    ScheduleService(api::HttpTransportFactory& transportFactory,
                    DueCallback due, DoneCallback done);
    ~ScheduleService();
    ScheduleService(const ScheduleService&) = delete;
    ScheduleService& operator=(const ScheduleService&) = delete;

    bool start(std::string& error);
    void shutdown();
    bool reload(std::string& error);

    std::vector<storage::ScheduleTask> tasks() const;
    bool save(const std::vector<storage::ScheduleTask>& tasks, std::string& error);
    bool saveText(const std::string& text, std::string& error);
    bool setEnabled(const std::string& id, bool enabled, std::string& error);
    void setResult(const std::string& id, const std::string& result,
                   const std::vector<std::string>& usedTools = {});
    const std::wstring& path() const;

    bool startRun(const std::string& taskId, const std::string& title,
                  const std::string& prompt, domain::Connection connection,
                  std::string workspace, bool stream, std::string systemPrompt,
                  domain::PersonaToolPolicy toolPolicy,
                  domain::ApprovalMode approvalMode, std::string personaId,
                  std::string workspaceId, std::string& error);
    void cancelRun();
    bool running() const;

private:
    std::unique_ptr<Scheduler> scheduler_;
    std::unique_ptr<ScheduledRunner> runner_;
};

}  // namespace app
