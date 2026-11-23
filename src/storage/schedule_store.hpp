#pragma once

#include <string>
#include <vector>

#include "domain/approval.hpp"

namespace storage {

struct ScheduleTask {
    std::string id;
    std::string title;
    std::string prompt;
    std::string personaId;
    std::string workspaceId;
    std::string workspace;
    std::string type = "daily";
    int intervalMinutes = 60;
    std::string time = "09:00";
    std::string at;
    bool enabled = true;
    std::vector<std::string> allowedTools;
    domain::TaskApprovalMode approvalMode = domain::TaskApprovalMode::Inherit;
    std::vector<std::string> lastUsedTools;
    std::string lastRun;
    std::string lastResult;
};

void removeTasksFor(std::vector<ScheduleTask>& tasks, const std::string& personaId,
                    const std::string& workspaceId);

class ScheduleStore {
public:
    explicit ScheduleStore(std::wstring directory = {});

    const std::wstring& path() const { return path_; }
    bool load(std::vector<ScheduleTask>& tasks, std::string& error) const;
    bool save(const std::vector<ScheduleTask>& tasks, std::string& error) const;
    bool saveText(const std::string& text, std::string& error) const;

private:
    std::wstring directory_;
    std::wstring path_;
};

}  // namespace storage
