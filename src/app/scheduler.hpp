#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "storage/schedule_store.hpp"

namespace app {

class Scheduler {
public:
    using Callback = std::function<bool(const storage::ScheduleTask&)>;

    explicit Scheduler(Callback callback, std::wstring directory = {});
    ~Scheduler();
    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;

    bool start(std::string& error);
    void stop();
    bool reload(std::string& error);
    bool saveTasks(std::vector<storage::ScheduleTask> tasks, std::string& error);
    bool saveText(const std::string& text, std::string& error);
    std::vector<storage::ScheduleTask> tasks() const;
    bool setEnabled(const std::string& id, bool enabled, std::string& error);
    void setResult(const std::string& id, const std::string& result,
                   const std::vector<std::string>& usedTools = {});
    const std::wstring& path() const { return store_.path(); }

private:
    bool due(const storage::ScheduleTask& task) const;
    void loop();
    void saveLocked();

    storage::ScheduleStore store_;
    Callback callback_;
    mutable std::mutex mutex_;
    std::vector<storage::ScheduleTask> tasks_;
    std::thread worker_;
    std::atomic<bool> running_{false};
};

}  // namespace app
