#include "app/scheduler.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>

#include "core/log.hpp"

namespace app {
namespace {

std::string localIsoNow() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02d",
                  local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour,
                  local.tm_min, local.tm_sec);
    return buffer;
}

bool parseIso(const std::string& text, std::tm& out) {
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    char sep1 = 0, sep2 = 0;
    if (std::sscanf(text.c_str(), "%d-%d-%d%c%d:%d%c%d", &year, &month, &day, &sep1,
                    &hour, &minute, &sep2, &second) < 7) {
        return false;
    }
    out = {};
    out.tm_year = year - 1900;
    out.tm_mon = month - 1;
    out.tm_mday = day;
    out.tm_hour = hour;
    out.tm_min = minute;
    out.tm_sec = second;
    out.tm_isdst = -1;
    return true;
}

bool parseClock(const std::string& text, int& hour, int& minute) {
    return std::sscanf(text.c_str(), "%d:%d", &hour, &minute) == 2;
}

bool sameDate(const std::tm& a, const std::tm& b) {
    return a.tm_year == b.tm_year && a.tm_mon == b.tm_mon && a.tm_mday == b.tm_mday;
}

}  // namespace

Scheduler::Scheduler(Callback callback, std::wstring directory)
    : store_(std::move(directory)), callback_(std::move(callback)) {}

Scheduler::~Scheduler() { stop(); }

bool Scheduler::start(std::string& error) {
    stop();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!store_.load(tasks_, error)) return false;
    }
    running_ = true;
    worker_ = std::thread([this] { loop(); });
    return true;
}

void Scheduler::stop() {
    running_ = false;
    if (worker_.joinable()) worker_.join();
}

bool Scheduler::reload(std::string& error) {
    std::vector<storage::ScheduleTask> loaded;
    if (!store_.load(loaded, error)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    tasks_ = std::move(loaded);
    return true;
}

std::vector<storage::ScheduleTask> Scheduler::tasks() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return tasks_;
}

void Scheduler::saveLocked() {
    std::string error;
    if (!store_.save(tasks_, error)) {
        core::logWarn("schedule save failed: " + error);
    }
}

bool Scheduler::saveTasks(std::vector<storage::ScheduleTask> tasks,
                          std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& task : tasks) {
        for (const auto& current : tasks_) {
            if (current.id != task.id) continue;
            task.lastRun = current.lastRun;
            task.lastResult = current.lastResult;
            task.lastUsedTools = current.lastUsedTools;
            break;
        }
    }
    tasks_ = std::move(tasks);
    return store_.save(tasks_, error);
}

bool Scheduler::saveText(const std::string& text, std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!store_.saveText(text, error)) return false;
    std::vector<storage::ScheduleTask> loaded;
    if (!store_.load(loaded, error)) return false;
    tasks_ = std::move(loaded);
    return true;
}

bool Scheduler::setEnabled(const std::string& id, bool enabled, std::string& error) {
    error.clear();
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& task : tasks_) {
        if (task.id == id) {
            task.enabled = enabled;
            saveLocked();
            return true;
        }
    }
    error = "unknown schedule: " + id;
    return false;
}

void Scheduler::setResult(const std::string& id, const std::string& result,
                          const std::vector<std::string>& usedTools) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& task : tasks_) {
        if (task.id == id) {
            task.lastResult = result;
            task.lastUsedTools = usedTools;
            saveLocked();
            return;
        }
    }
}

bool Scheduler::due(const storage::ScheduleTask& task) const {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);

    if (task.type == "every") {
        if (task.lastRun.empty()) return true;
        std::tm last{};
        if (!parseIso(task.lastRun, last)) return true;
        const std::time_t lastTime = std::mktime(&last);
        return now >= lastTime + static_cast<std::time_t>(task.intervalMinutes) * 60;
    }
    if (task.type == "daily") {
        if (!task.lastRun.empty()) {
            std::tm last{};
            if (parseIso(task.lastRun, last) && sameDate(last, local)) return false;
        }
        int hour = 0, minute = 0;
        if (!parseClock(task.time, hour, minute)) return false;
        return local.tm_hour * 60 + local.tm_min >= hour * 60 + minute;
    }
    if (task.type == "once") {
        if (!task.lastRun.empty() || task.at.empty()) return false;
        std::tm at{};
        if (!parseIso(task.at, at)) return false;
        return now >= std::mktime(&at);
    }
    return false;
}

void Scheduler::loop() {
    while (running_.load()) {
        std::vector<storage::ScheduleTask> copies;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            copies = tasks_;
        }
        bool changed = false;
        for (const auto& task : copies) {
            if (!task.enabled || !due(task)) continue;
            storage::ScheduleTask fired;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                for (const auto& current : tasks_) {
                    if (current.id == task.id) {
                        fired = current;
                        break;
                    }
                }
            }
            if (fired.id.empty()) continue;
            const bool accepted = callback_ && callback_(fired);
            if (!accepted) continue;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                for (auto& current : tasks_) {
                    if (current.id == fired.id) {
                        current.lastRun = localIsoNow();
                        current.lastResult = "running";
                        changed = true;
                        break;
                    }
                }
            }
        }
        if (changed) {
            std::lock_guard<std::mutex> lock(mutex_);
            saveLocked();
        }
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }
}

}  // namespace app
