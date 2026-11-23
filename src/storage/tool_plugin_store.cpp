#include "storage/tool_plugin_store.hpp"

#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

#include "core/path.hpp"
#include "core/utf8.hpp"

namespace storage {
namespace {

std::string readString(const core::Json& object, const char* key,
                       const std::string& fallback = {}) {
    if (const core::Json* value = object.find(key);
        value != nullptr && value->isString()) {
        return value->string();
    }
    return fallback;
}

int readInt(const core::Json& object, const char* key, int fallback) {
    if (const core::Json* value = object.find(key);
        value != nullptr && value->isNumber()) {
        return static_cast<int>(value->integer(fallback));
    }
    return fallback;
}

}  // namespace

ToolPluginStore::ToolPluginStore(std::wstring directory) {
    directory_ = directory.empty() ? core::appDataDir() : std::move(directory);
    path_ = core::joinPath(directory_, L"tools.json");
}

bool ToolPluginStore::load(std::vector<PluginToolConfig>& tools,
                           std::string& error) const {
    tools.clear();
    error.clear();
    std::ifstream input(std::filesystem::path(path_), std::ios::binary);
    if (!input) return true;
    std::ostringstream buffer;
    buffer << input.rdbuf();
    const std::string text = buffer.str();
    if (text.empty()) return true;
    const core::Json root = core::Json::parse(text, &error);
    if (!error.empty() || !root.isObject()) {
        if (error.empty()) error = "tools.json must be an object";
        return false;
    }
    const core::Json* list = root.find("tools");
    if (list == nullptr || !list->isArray()) {
        error = "tools.json must contain a tools array";
        return false;
    }
    for (const auto& entry : list->array()) {
        if (!entry.isObject()) continue;
        PluginToolConfig tool;
        tool.name = readString(entry, "name");
        if (tool.name.empty()) continue;
        tool.description = readString(entry, "description", "Plugin tool: " + tool.name);
        tool.workingDirectory = readString(entry, "working_directory", ".");
        tool.timeoutSeconds = std::max(1, std::min(readInt(entry, "timeout_seconds", 60), 600));
        if (const core::Json* exec = entry.find("exec");
            exec != nullptr && exec->isArray()) {
            tool.useExec = true;
            for (const auto& item : exec->array()) {
                if (item.isString()) tool.execArgs.push_back(item.string());
            }
        } else if (const core::Json* command = entry.find("command");
                   command != nullptr && command->isString()) {
            tool.useExec = false;
            tool.command = command->string();
        }
        if (const core::Json* parameters = entry.find("parameters");
            parameters != nullptr && parameters->isObject()) {
            tool.parameters = *parameters;
        } else {
            tool.parameters = core::Json::makeObject();
            tool.parameters.set("type", core::Json("object"));
            tool.parameters.set("properties", core::Json::makeObject());
        }
        tools.push_back(std::move(tool));
    }
    return true;
}

core::Json ToolPluginStore::toJson(const std::vector<PluginToolConfig>& tools) const {
    core::Json root = core::Json::makeObject();
    root.set("version", core::Json(1));
    core::Json list = core::Json::makeArray();
    for (const auto& tool : tools) {
        if (tool.name.empty()) continue;
        core::Json entry = core::Json::makeObject();
        entry.set("name", core::Json(tool.name));
        entry.set("description", core::Json(tool.description));
        if (tool.useExec) {
            core::Json exec = core::Json::makeArray();
            for (const auto& arg : tool.execArgs) exec.push(core::Json(arg));
            entry.set("exec", std::move(exec));
        } else {
            entry.set("command", core::Json(tool.command));
        }
        entry.set("parameters",
                  tool.parameters.isObject() ? tool.parameters : core::Json::makeObject());
        entry.set("working_directory", core::Json(tool.workingDirectory));
        entry.set("timeout_seconds", core::Json(tool.timeoutSeconds));
        list.push(std::move(entry));
    }
    root.set("tools", std::move(list));
    return root;
}

bool ToolPluginStore::save(const std::vector<PluginToolConfig>& tools,
                           std::string& error) const {
    error.clear();
    core::ensureDir(directory_);
    const std::string text = toJson(tools).dump(2);
    const std::wstring temp = path_ + L".tmp";
    {
        std::ofstream out(std::filesystem::path(temp),
                          std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "cannot write tools.json";
            return false;
        }
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out) {
            error = "cannot write tools.json";
            return false;
        }
    }
    if (!::MoveFileExW(temp.c_str(), path_.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ::DeleteFileW(temp.c_str());
        error = "cannot replace tools.json";
        return false;
    }
    return true;
}

}  // namespace storage
