#include <windows.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "agent/mcp.hpp"
#include "agent/shell.hpp"
#include "agent/tools.hpp"
#include "agent/workspace.hpp"
#include "core/json.hpp"
#include "core/path.hpp"
#include "mock_http_server.hpp"
#include "platform/win/winhttp_transport.hpp"

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at line " << __LINE__ << ": "           \
                      << #condition << "\n";                                   \
            return 1;                                                          \
        }                                                                      \
    } while (false)

std::wstring tempDir() {
    wchar_t buffer[MAX_PATH];
    ::GetTempPathW(MAX_PATH, buffer);
    const std::wstring path = std::wstring(buffer) + L"benben-mcp-http-test-" +
                              std::to_wstring(::GetCurrentProcessId());
    std::filesystem::remove_all(std::filesystem::path(path));
    std::filesystem::create_directories(std::filesystem::path(path));
    return path;
}

MockHttpServer::Response jsonResponse(const std::string& body) {
    MockHttpServer::Response response;
    response.status = 200;
    response.contentType = "application/json";
    response.chunks = {body};
    return response;
}

int testHttpMcp() {
    platform::WinHttpTransportFactory transportFactory;
    agent::McpManager::instance().setTransportFactory(&transportFactory);
    MockHttpServer server;
    std::string error;
    CHECK(server.start(error));

    server.enqueue(jsonResponse(
        R"({"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18","capabilities":{"tools":{}},"serverInfo":{"name":"mock","version":"1"}}})"));
    MockHttpServer::Response notification;
    notification.status = 200;
    notification.contentType = "application/json";
    notification.chunks = {""};
    server.enqueue(notification);
    server.enqueue(jsonResponse(
        R"({"jsonrpc":"2.0","id":2,"result":{"tools":[{"name":"echo","description":"Echo","inputSchema":{"type":"object","properties":{"text":{"type":"string"}}}}]}})"));
    server.enqueue(jsonResponse(
        R"({"jsonrpc":"2.0","id":3,"result":{"content":[{"type":"text","text":"http:hello"}]}})"));

    const std::wstring root = tempDir();
    const std::filesystem::path config =
        std::filesystem::path(root) / "mcp.json";
    {
        std::ofstream out(config, std::ios::binary);
        core::Json rootJson = core::Json::makeObject();
        core::Json servers = core::Json::makeObject();
        core::Json serverJson = core::Json::makeObject();
        serverJson.set("transport", core::Json("http"));
        serverJson.set("url",
                       core::Json("http://127.0.0.1:" +
                                  std::to_string(server.port()) + "/mcp"));
        serverJson.set("enabled", core::Json(true));
        servers.set("mock", std::move(serverJson));
        rootJson.set("mcpServers", std::move(servers));
        out << rootJson.dump(2);
    }

    auto errors = agent::McpManager::instance().load(config.wstring());
    for (const auto& item : errors) std::cerr << item << "\n";
    CHECK(errors.empty());
    const auto statuses = agent::McpManager::instance().statuses();
    CHECK(statuses.size() == 1);
    CHECK(statuses[0].connected);
    CHECK(statuses[0].toolCount == 1);
    CHECK(statuses[0].toolInfos.size() == 1);
    CHECK(statuses[0].toolInfos[0].name == "echo");
    CHECK(statuses[0].toolInfos[0].description == "Echo");
    CHECK(statuses[0].toolInfos[0].inputSchema.find("properties") != nullptr);
    CHECK(agent::ToolRegistry::instance().find("echo").has_value());

    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{workspace, shell, cancelled};
    const agent::ToolResult result = agent::ToolRegistry::instance().execute(
        "echo", R"({"text":"hello"})", context);
    CHECK(result.ok);
    CHECK(result.content == "http:hello");

    agent::McpManager::instance().shutdown();
    server.stop();
    std::filesystem::remove_all(std::filesystem::path(root));
    return 0;
}

}  // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    if (testHttpMcp() != 0) return 1;
    std::cout << "mcp http tests passed\n";
    return 0;
}
