#include "storage/schedule_store.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "core/json.hpp"
#include "core/path.hpp"
#include "core/utf8.hpp"

namespace storage {
namespace {

constexpr int kVersion = 1;

std::string readString(const core::Json& object, const char* key,
                       const std::string& fallback = {}) {
    if (const auto* value = object.find(key); value != nullptr && value->isString()) {
        return value->string();
    }
    return fallback;
}

int readInt(const core::Json& object, const char* key, int fallback) {
    if (const auto* value = object.find(key); value != nullptr && value->isNumber()) {
        return static_cast<int>(value->integer(fallback));
    }
    return fallback;
}

std::vector<std::string> readStringArray(const core::Json& object, const char* key) {
    std::vector<std::string> result;
    const core::Json* value = object.find(key);
    if (value == nullptr || !value->isArray()) return result;
    for (const auto& item : value->array()) {
        if (item.isString() && !item.string().empty()) {
            result.push_back(item.string());
        }
    }
    return result;
}

core::Json stringArray(const std::vector<std::string>& values) {
    core::Json list = core::Json::makeArray();
    for (const auto& value : values) {
        if (!value.empty()) list.push(core::Json(value));
    }
    return list;
}

core::Json toJson(const ScheduleTask& task) {
    core::Json item = core::Json::makeObject();
    item.set("id", core::Json(task.id));
    item.set("title", core::Json(task.title));
    item.set("prompt", core::Json(task.prompt));
    item.set("persona_id", core::Json(task.personaId));
    item.set("workspace_id", core::Json(task.workspaceId));
    item.set("workspace", core::Json(task.workspace));
    item.set("type", core::Json(task.type));
    item.set("interval_minutes", core::Json(task.intervalMinutes));
    item.set("time", core::Json(task.time));
    item.set("at", core::Json(task.at));
    item.set("enabled", core::Json(task.enabled));
    item.set("allowed_tools", stringArray(task.allowedTools));
    item.set("approval_mode", core::Json(domain::taskApprovalModeName(task.approvalMode)));
    item.set("last_used_tools", stringArray(task.lastUsedTools));
    item.set("last_run", core::Json(task.lastRun));
    item.set("last_result", core::Json(task.lastResult));
    return item;
}

}  // namespace

void removeTasksFor(std::vector<ScheduleTask>& tasks, const std::string& personaId,
                    const std::string& workspaceId) {
    if (personaId.empty()) return;
    tasks.erase(
        std::remove_if(tasks.begin(), tasks.end(),
                       [&](const ScheduleTask& task) {
                           if (task.personaId != personaId) return false;
                           return workspaceId.empty() || task.workspaceId == workspaceId;
                       }),
        tasks.end());
}

ScheduleStore::ScheduleStore(std::wstring directory) {
    directory_ = directory.empty() ? core::joinPath(core::appDataDir(), L"schedules")
                                   : std::move(directory);
    path_ = core::joinPath(directory_, L"tasks.json");
}

bool ScheduleStore::load(std::vector<ScheduleTask>& tasks, std::string& error) const {
    tasks.clear();
    error.clear();
    std::ifstream input(std::filesystem::path(path_), std::ios::binary);
    if (!input) return true;
    std::ostringstream buffer;
    buffer << input.rdbuf();
    const std::string text = buffer.str();
    if (text.empty()) return true;
    const core::Json root = core::Json::parse(text, &error);
    if (!error.empty()) return false;
    const core::Json* list = root.find("tasks");
    if (list == nullptr || !list->isArray()) {
        error = "tasks.json must contain a tasks array";
        return false;
    }
    for (const auto& raw : list->array()) {
        if (!raw.isObject()) continue;
        ScheduleTask task;
        task.id = readString(raw, "id");
        task.title = readString(raw, "title");
        task.prompt = readString(raw, "prompt");
        task.personaId = readString(raw, "persona_id");
        task.workspaceId = readString(raw, "workspace_id");
        task.workspace = readString(raw, "workspace");
        task.type = readString(raw, "type", "daily");
        task.intervalMinutes = readInt(raw, "interval_minutes", 60);
        task.time = readString(raw, "time", "09:00");
        task.at = readString(raw, "at");
        task.allowedTools = readStringArray(raw, "allowed_tools");
        task.approvalMode =
            domain::parseTaskApprovalMode(readString(raw, "approval_mode", "inherit"));
        task.lastUsedTools = readStringArray(raw, "last_used_tools");
        task.lastRun = readString(raw, "last_run");
        task.lastResult = readString(raw, "last_result");
        if (const auto* enabled = raw.find("enabled"); enabled != nullptr && enabled->isBool()) {
            task.enabled = enabled->boolean(true);
        }
        if (task.id.empty()) {
            task.id = "task-" + std::to_string(tasks.size() + 1);
        }
        if (task.title.empty()) task.title = task.prompt.substr(0, 60);
        if (task.type != "every" && task.type != "daily" && task.type != "once") {
            task.type = "daily";
        }
        if (task.intervalMinutes < 1) task.intervalMinutes = 1;
        tasks.push_back(std::move(task));
    }
    return true;
}

bool ScheduleStore::save(const std::vector<ScheduleTask>& tasks, std::string& error) const {
    core::Json root = core::Json::makeObject();
    root.set("version", core::Json(kVersion));
    core::Json list = core::Json::makeArray();
    for (const auto& task : tasks) list.push(toJson(task));
    root.set("tasks", std::move(list));
    return saveText(root.dump(2), error);
}

bool ScheduleStore::saveText(const std::string& text, std::string& error) const {
    error.clear();
    core::ensureDir(directory_);
    static std::atomic<unsigned> temporaryId{0};
    const std::wstring temp = path_ + L".tmp." +
                              std::to_wstring(::GetCurrentProcessId()) + L"." +
                              std::to_wstring(temporaryId.fetch_add(1));
    {
        std::ofstream out(std::filesystem::path(temp), std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "cannot write schedules/tasks.json";
            return false;
        }
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out) {
            error = "cannot write schedules/tasks.json";
            return false;
        }
    }
    if (!::MoveFileExW(temp.c_str(), path_.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ::DeleteFileW(temp.c_str());
        error = "cannot replace schedules/tasks.json";
        return false;
    }
    return true;
}

}  // namespace storage
