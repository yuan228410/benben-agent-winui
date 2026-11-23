#include "storage/mcp_store.hpp"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

#include "core/json.hpp"
#include "core/path.hpp"
#include "core/utf8.hpp"

namespace storage {
namespace {

std::string readString(const core::Json& object, const char* key) {
    if (const core::Json* value = object.find(key);
        value != nullptr && value->isString()) {
        return value->string();
    }
    return {};
}

}  // namespace

McpStore::McpStore(std::wstring directory) {
    directory_ = directory.empty() ? core::appDataDir() : std::move(directory);
    path_ = core::joinPath(directory_, L"mcp.json");
}

bool McpStore::load(std::vector<McpServerConfig>& servers, std::string& error) const {
    servers.clear();
    error.clear();
    std::ifstream input(std::filesystem::path(path_), std::ios::binary);
    if (!input) return true;
    std::ostringstream buffer;
    buffer << input.rdbuf();
    const std::string text = buffer.str();
    if (text.empty()) return true;
    const core::Json root = core::Json::parse(text, &error);
    if (!error.empty() || !root.isObject()) {
        if (error.empty()) error = "mcp.json must be an object";
        return false;
    }
    const core::Json* list = root.find("mcpServers");
    if (list == nullptr) list = root.find("servers");
    if (list == nullptr) return true;
    if (list->isObject()) {
        for (const auto& [name, entry] : list->object()) {
            if (!entry.isObject()) continue;
            McpServerConfig server;
            server.name = name;
            if (const core::Json* value = entry.find("name");
                value != nullptr && value->isString()) {
                server.name = value->string();
            }
            server.transport = readString(entry, "transport");
            if (server.transport.empty()) {
                server.transport =
                    readString(entry, "url").empty() ? "stdio" : "http";
            }
            server.url = readString(entry, "url");
            server.command = readString(entry, "command");
            server.cwd = readString(entry, "cwd");
            if (const core::Json* headers = entry.find("headers");
                headers != nullptr && headers->isObject()) {
                for (const auto& item : headers->object()) {
                    if (item.second.isString()) {
                        server.headers.emplace_back(item.first, item.second.string());
                    }
                }
            }
            if (const core::Json* enabled = entry.find("enabled");
                enabled != nullptr && enabled->isBool()) {
                server.enabled = enabled->boolean(true);
            }
            if (const core::Json* args = entry.find("args");
                args != nullptr && args->isArray()) {
                for (const auto& arg : args->array()) {
                    if (arg.isString()) server.args.push_back(arg.string());
                }
            }
            if (const core::Json* env = entry.find("env");
                env != nullptr && env->isObject()) {
                for (const auto& item : env->object()) {
                    if (item.second.isString()) {
                        server.env.emplace_back(item.first, item.second.string());
                    }
                }
            }
            if (!server.name.empty()) servers.push_back(std::move(server));
        }
    }
    return true;
}

bool McpStore::save(const std::vector<McpServerConfig>& servers,
                    std::string& error) const {
    error.clear();
    core::ensureDir(directory_);
    core::Json root = core::Json::makeObject();
    core::Json list = core::Json::makeObject();
    for (const auto& server : servers) {
        if (server.name.empty()) continue;
        core::Json entry = core::Json::makeObject();
        entry.set("transport", core::Json(server.transport));
        if (!server.url.empty()) entry.set("url", core::Json(server.url));
        entry.set("command", core::Json(server.command));
        entry.set("enabled", core::Json(server.enabled));
        core::Json headers = core::Json::makeObject();
        for (const auto& [key, value] : server.headers) {
            if (!key.empty()) headers.set(key, core::Json(value));
        }
        entry.set("headers", std::move(headers));
        if (!server.cwd.empty()) entry.set("cwd", core::Json(server.cwd));
        core::Json args = core::Json::makeArray();
        for (const auto& arg : server.args) args.push(core::Json(arg));
        entry.set("args", std::move(args));
        core::Json env = core::Json::makeObject();
        for (const auto& [key, value] : server.env) {
            if (!key.empty()) env.set(key, core::Json(value));
        }
        entry.set("env", std::move(env));
        list.set(server.name, std::move(entry));
    }
    root.set("mcpServers", std::move(list));
    const std::string text = root.dump(2);
    const std::wstring temp = path_ + L".tmp";
    {
        std::ofstream out(std::filesystem::path(temp),
                          std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "cannot write mcp.json";
            return false;
        }
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out) {
            error = "cannot write mcp.json";
            return false;
        }
    }
    if (!::MoveFileExW(temp.c_str(), path_.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ::DeleteFileW(temp.c_str());
        error = "cannot replace mcp.json";
        return false;
    }
    return true;
}

}  // namespace storage
