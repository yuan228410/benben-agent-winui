#include <windows.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

#include "app/scheduler.hpp"
#include "storage/schedule_store.hpp"

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at line " << __LINE__ << ": "           \
                      << #condition << "\n";                                   \
            return 1;                                                          \
        }                                                                      \
    } while (false)

std::wstring tempDirectory() {
    wchar_t buffer[MAX_PATH];
    ::GetTempPathW(MAX_PATH, buffer);
    const std::wstring path =
        std::wstring(buffer) + L"benben-schedule-test-" +
        std::to_wstring(::GetCurrentProcessId());
    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::path(path), ec);
    std::filesystem::create_directories(std::filesystem::path(path));
    return path;
}

int testStore() {
    const std::wstring dir = tempDirectory();
    storage::ScheduleStore store(dir);
    std::string error;
    std::vector<storage::ScheduleTask> empty;
    CHECK(store.load(empty, error));
    CHECK(empty.empty());

    storage::ScheduleTask task;
    task.id = "daily-review";
    task.title = "Review";
    task.prompt = "Review the project";
    task.personaId = "default";
    task.workspaceId = "w1";
    task.type = "daily";
    task.time = "09:30";
    task.enabled = false;
    task.allowedTools = {"read_file", "search"};
    task.approvalMode = domain::TaskApprovalMode::FullAccess;
    task.lastUsedTools = {"read_file"};
    std::vector<storage::ScheduleTask> tasks{task};
    CHECK(store.save(tasks, error));
    CHECK(error.empty());

    std::vector<storage::ScheduleTask> loaded;
    CHECK(store.load(loaded, error));
    CHECK(loaded.size() == 1);
    CHECK(loaded[0].id == "daily-review");
    CHECK(loaded[0].type == "daily");
    CHECK(loaded[0].personaId == "default");
    CHECK(loaded[0].workspaceId == "w1");
    CHECK(loaded[0].time == "09:30");
    CHECK(!loaded[0].enabled);
    CHECK(loaded[0].allowedTools.size() == 2);
    CHECK(loaded[0].allowedTools[1] == "search");
    CHECK(loaded[0].approvalMode == domain::TaskApprovalMode::FullAccess);
    CHECK(loaded[0].lastUsedTools.size() == 1);
    CHECK(loaded[0].lastUsedTools[0] == "read_file");

    std::vector<storage::ScheduleTask> cascade = loaded;
    storage::removeTasksFor(cascade, "default", "w1");
    CHECK(cascade.empty());

    CHECK(store.saveText(
        R"({"version":1,"tasks":[{"id":"old","title":"Old","prompt":"Run"}]})",
        error));
    CHECK(store.load(loaded, error));
    CHECK(loaded.size() == 1);
    CHECK(loaded[0].allowedTools.empty());
    CHECK(loaded[0].approvalMode == domain::TaskApprovalMode::Inherit);
    CHECK(loaded[0].lastUsedTools.empty());

    CHECK(store.saveText("not json", error));
    CHECK(!store.load(loaded, error));
    CHECK(!error.empty());

    std::error_code cleanup;
    std::filesystem::remove_all(std::filesystem::path(dir), cleanup);
    return 0;
}

int testSchedulerRetriesRejectedRun() {
    const std::wstring dir = tempDirectory();
    storage::ScheduleStore store(dir);
    std::string error;
    storage::ScheduleTask task;
    task.id = "retry-task";
    task.title = "Retry";
    task.prompt = "run";
    task.type = "every";
    task.intervalMinutes = 0;
    CHECK(store.save({task}, error));

    std::atomic<int> calls{0};
    std::atomic<bool> firstRunStayedUnmarked{false};
    app::Scheduler* schedulerPtr = nullptr;
    app::Scheduler scheduler(
        [&](const storage::ScheduleTask&) {
            const int count = ++calls;
            if (count == 1) {
                if (schedulerPtr != nullptr) {
                    const auto tasks = schedulerPtr->tasks();
                    firstRunStayedUnmarked =
                        !tasks.empty() && tasks.front().lastRun.empty();
                }
                return false;
            }
            return true;
        },
        dir);
    schedulerPtr = &scheduler;
    CHECK(scheduler.start(error));

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    while (calls.load() < 2 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    scheduler.stop();
    CHECK(calls.load() >= 2);
    CHECK(firstRunStayedUnmarked.load());
    const auto tasks = scheduler.tasks();
    CHECK(tasks.size() == 1);
    CHECK(!tasks.front().lastRun.empty());

    std::error_code cleanup;
    std::filesystem::remove_all(std::filesystem::path(dir), cleanup);
    return 0;
}

}  // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    if (testStore() != 0) return 1;
    if (testSchedulerRetriesRejectedRun() != 0) return 1;
    std::cout << "schedule tests passed\n";
    return 0;
}
