#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "api/openai_chat.hpp"
#include "core/json.hpp"
#include "core/utf8.hpp"
#include "platform/win/winhttp_transport.hpp"

namespace {

std::wstring environment(const wchar_t* name) {
    wchar_t buffer[32768];
    const DWORD length =
        ::GetEnvironmentVariableW(name, buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer)) return {};
    return std::wstring(buffer, length);
}

bool loadConnection(const std::wstring& path, domain::Connection& connection,
                    std::string& error) {
    std::ifstream input(std::filesystem::path(path), std::ios::binary);
    if (!input) {
        error = "cannot open config file";
        return false;
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    std::string parseError;
    const core::Json root = core::Json::parse(buffer.str(), &parseError);
    if (!parseError.empty()) {
        error = "config parse failed: " + parseError;
        return false;
    }
    const core::Json* connections = root.find("connections");
    if (connections == nullptr || !connections->isObject() ||
        connections->object().empty()) {
        error = "config has no connections";
        return false;
    }
    std::string active;
    if (const core::Json* value = root.find("active"); value != nullptr && value->isString()) {
        active = value->string();
    }
    if (active.empty()) active = connections->object().front().first;
    const core::Json* profile = connections->find(active);
    if (profile == nullptr || !profile->isObject()) {
        error = "active connection not found: " + active;
        return false;
    }
    if (const core::Json* value = profile->find("base_url"); value != nullptr && value->isString()) {
        connection.baseUrl = value->string();
    }
    if (const core::Json* value = profile->find("model"); value != nullptr && value->isString()) {
        connection.model = value->string();
    }
    if (const core::Json* value = profile->find("api_key"); value != nullptr && value->isString()) {
        connection.apiKey = value->string();
    }
    if (const core::Json* value = profile->find("api_format");
        value != nullptr && value->isString()) {
        connection.apiFormat = value->string();
    }
    if (connection.baseUrl.empty() || connection.model.empty()) {
        error = "connection is missing base_url or model";
        return false;
    }
    return true;
}

void printUtf8(const std::string& text) {
    std::cout << text;
    std::cout.flush();
}

}  // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    const std::wstring path = environment(L"BENBEN_LIVE_CONFIG");
    if (path.empty()) {
        printUtf8("skipped: set BENBEN_LIVE_CONFIG to a benben-agent config.json\n");
        return 0;
    }

    domain::Connection connection;
    std::string error;
    if (!loadConnection(path, connection, error)) {
        printUtf8("config error: " + error + "\n");
        return 1;
    }
    printUtf8("base_url=" + connection.baseUrl + "\n");
    printUtf8("model=" + connection.model + "\n");
    printUtf8("key_length=" + std::to_string(connection.apiKey.size()) + "\n");

    platform::WinHttpTransport transport;
    api::OpenAIChatClient client(transport, connection);
    client.setMaxRetries(1);
    client.setTimeoutSeconds(60);

    std::vector<domain::Message> messages;
    messages.push_back(domain::Message{"user", "只回复两个字：OK", {}, {}, {}, {}, false, {}, {}});

    domain::ChatReply reply;
    if (!client.chat(messages, false, {}, reply, error)) {
        printUtf8("non-stream failed: " + error + "\n");
        return 1;
    }
    printUtf8("non-stream content=" + reply.message.content + "\n");
    printUtf8("non-stream tokens=" + std::to_string(reply.usage.totalTokens) + "\n");

    std::string streamed;
    domain::ChatReply streamReply;
    const auto onDelta = [&streamed](const domain::StreamDelta& delta) {
        streamed += delta.content;
    };
    messages.clear();
    messages.push_back(domain::Message{"user", "再回复两个字：OK", {}, {}, {}, {}, false, {}, {}});
    if (!client.chat(messages, true, onDelta, streamReply, error)) {
        printUtf8("stream failed: " + error + "\n");
        return 1;
    }
    printUtf8("stream content=" + streamed + "\n");
    printUtf8("stream tokens=" + std::to_string(streamReply.usage.totalTokens) + "\n");
    return 0;
}
