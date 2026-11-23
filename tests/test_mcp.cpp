#include <windows.h>

#include <fcntl.h>
#include <io.h>

#include <atomic>
#include <cstdlib>
#include <iterator>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "agent/mcp.hpp"
#include "agent/shell.hpp"
#include "agent/tools.hpp"
#include "agent/workspace.hpp"
#include "core/json.hpp"
#include "core/utf8.hpp"

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at line " << __LINE__ << ": "           \
                      << #condition << "\n";                                   \
            return 1;                                                          \
        }                                                                      \
    } while (false)

std::wstring tempDir(const wchar_t* prefix) {
    wchar_t buffer[MAX_PATH];
    ::GetTempPathW(MAX_PATH, buffer);
    const std::wstring path =
        std::wstring(buffer) + prefix + std::to_wstring(::GetCurrentProcessId());
    std::filesystem::remove_all(std::filesystem::path(path));
    std::filesystem::create_directories(std::filesystem::path(path));
    return path;
}

std::string executablePath() {
    wchar_t buffer[32768];
    const DWORD length = ::GetModuleFileNameW(nullptr, buffer,
                                              static_cast<DWORD>(std::size(buffer)));
    return core::toUtf8(std::wstring(buffer, length));
}

int runServer() {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    std::string line;
    while (std::getline(std::cin, line)) {
        std::string parseError;
        const core::Json request = core::Json::parse(line, &parseError);
        if (!parseError.empty() || !request.isObject()) continue;
        const core::Json* method = request.find("method");
        if (method == nullptr || !method->isString()) continue;
        const std::string name = method->string();
        if (name == "notifications/initialized") continue;

        core::Json reply = core::Json::makeObject();
        reply.set("jsonrpc", core::Json("2.0"));
        const core::Json* id = request.find("id");
        if (id != nullptr) reply.set("id", *id);
        core::Json result = core::Json::makeObject();

        if (name == "initialize") {
            result.set("protocolVersion", core::Json("2024-11-05"));
            result.set("capabilities", core::Json::makeObject());
            core::Json info = core::Json::makeObject();
            info.set("name", core::Json("benben-test-server"));
            info.set("version", core::Json("1.0"));
            result.set("serverInfo", std::move(info));
        } else if (name == "tools/list") {
            core::Json tools = core::Json::makeArray();
            for (const char* toolName : {"echo", "env"}) {
                core::Json tool = core::Json::makeObject();
                tool.set("name", core::Json(toolName));
                tool.set("description", core::Json("Test tool"));
                core::Json schema = core::Json::makeObject();
                schema.set("type", core::Json("object"));
                core::Json properties = core::Json::makeObject();
                core::Json text = core::Json::makeObject();
                text.set("type", core::Json("string"));
                properties.set("text", std::move(text));
                schema.set("properties", std::move(properties));
                tool.set("inputSchema", std::move(schema));
                tools.push(std::move(tool));
            }
            result.set("tools", std::move(tools));
        } else if (name == "tools/call") {
            const core::Json* params = request.find("params");
            std::string tool = "echo";
            std::string text;
            if (params != nullptr) {
                if (const core::Json* value = params->find("name");
                    value != nullptr && value->isString()) {
                    tool = value->string();
                }
                if (const core::Json* args = params->find("arguments");
                    args != nullptr && args->isObject()) {
                    if (const core::Json* value = args->find("text");
                        value != nullptr && value->isString()) {
                        text = value->string();
                    }
                }
            }
            std::string output = tool == "env" ? "BENBEN_MCP_TEST=" +
                                                    std::string(
                                                        std::getenv("BENBEN_MCP_TEST") !=
                                                                nullptr
                                                            ? std::getenv("BENBEN_MCP_TEST")
                                                            : "")
                                              : "echo:" + text;
            core::Json content = core::Json::makeArray();
            core::Json item = core::Json::makeObject();
            item.set("type", core::Json("text"));
            item.set("text", core::Json(output));
            content.push(std::move(item));
            result.set("content", std::move(content));
        } else {
            core::Json error = core::Json::makeObject();
            error.set("code", core::Json(-32601));
            error.set("message", core::Json("method not found"));
            reply.set("error", std::move(error));
            std::cout << reply.dump() << "\n" << std::flush;
            continue;
        }

        reply.set("result", std::move(result));
        std::cout << reply.dump() << "\n" << std::flush;
    }
    return 0;
}

void writeConfig(const std::filesystem::path& path, const std::string& exe,
                 bool objectFormat, const std::string& name) {
    core::Json server = core::Json::makeObject();
    server.set("command", core::Json(exe));
    core::Json args = core::Json::makeArray();
    args.push(core::Json("--server"));
    server.set("args", std::move(args));
    core::Json environment = core::Json::makeObject();
    environment.set("BENBEN_MCP_TEST", core::Json("ok"));
    server.set("env", std::move(environment));

    core::Json root = core::Json::makeObject();
    if (objectFormat) {
        core::Json servers = core::Json::makeObject();
        servers.set(name, std::move(server));
        root.set("mcpServers", std::move(servers));
    } else {
        server.set("name", core::Json(name));
        core::Json servers = core::Json::makeArray();
        servers.push(std::move(server));
        root.set("servers", std::move(servers));
    }
    std::ofstream output(path, std::ios::binary);
    output << root.dump(2);
}

int testMcp() {
    const std::wstring root = tempDir(L"benben-mcp-test-");
    const std::filesystem::path config = std::filesystem::path(root) / "mcp.json";
    const std::string exe = executablePath();

    writeConfig(config, exe, true, "self");
    auto errors = agent::McpManager::instance().load(config.wstring());
    for (const auto& error : errors) std::cerr << "MCP: " << error << "\n";
    CHECK(errors.empty());
    auto statuses = agent::McpManager::instance().statuses();
    CHECK(statuses.size() == 1);
    CHECK(statuses[0].name == "self");
    CHECK(statuses[0].connected);
    CHECK(statuses[0].toolCount == 2);
    CHECK(statuses[0].toolInfos.size() == 2);
    CHECK(statuses[0].toolInfos[0].name == "echo");
    CHECK(statuses[0].toolInfos[0].description == "Test tool");
    CHECK(statuses[0].toolInfos[0].inputSchema.find("properties") != nullptr);
    CHECK(agent::McpManager::instance().connectedCount() == 1);
    CHECK(agent::McpManager::instance().toolCount() == 2);
    CHECK(agent::ToolRegistry::instance().find("echo").has_value());
    CHECK(agent::ToolRegistry::instance().find("env").has_value());

    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{workspace, shell, cancelled};
    const agent::ToolResult echo =
        agent::ToolRegistry::instance().execute("echo", R"({"text":"hello"})", context);
    CHECK(echo.ok);
    CHECK(echo.content == "echo:hello");
    const agent::ToolResult env =
        agent::ToolRegistry::instance().execute("env", R"({"text":""})", context);
    CHECK(env.ok);
    CHECK(env.content == "BENBEN_MCP_TEST=ok");

    writeConfig(config, exe, false, "array");
    errors = agent::McpManager::instance().load(config.wstring());
    CHECK(errors.empty());
    statuses = agent::McpManager::instance().statuses();
    CHECK(statuses.size() == 1);
    CHECK(statuses[0].name == "array");
    CHECK(statuses[0].connected);
    CHECK(agent::ToolRegistry::instance().find("echo").has_value());

    agent::McpManager::instance().shutdown();
    std::filesystem::remove_all(std::filesystem::path(root));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--server") return runServer();
    return testMcp();
}
