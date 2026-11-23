#include <windows.h>

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "api/chat_client.hpp"
#include "core/json.hpp"
#include "platform/win/winhttp_transport.hpp"

namespace {

std::string env(const char* name, const std::string& fallback = {}) {
    const char* value = std::getenv(name);
    return value != nullptr && *value != '\0' ? std::string(value) : fallback;
}

void printUtf8(const std::string& text) {
    std::cout << text;
    std::cout.flush();
}

domain::ToolSpec echoTool() {
    domain::ToolSpec tool;
    tool.name = "echo_text";
    tool.description = "Echo the given text";
    tool.parameters = core::Json::makeObject();
    tool.parameters.set("type", core::Json("object"));
    core::Json properties = core::Json::makeObject();
    core::Json text = core::Json::makeObject();
    text.set("type", core::Json("string"));
    properties.set("text", std::move(text));
    tool.parameters.set("properties", std::move(properties));
    core::Json required = core::Json::makeArray();
    required.push(core::Json("text"));
    tool.parameters.set("required", std::move(required));
    return tool;
}

int testProtocol(const std::string& name, const std::string& base, const std::string& format,
                 const std::string& key, const std::string& model) {
    platform::WinHttpTransport transport;
    domain::Connection connection;
    connection.baseUrl = base;
    connection.apiKey = key;
    connection.model = model;
    connection.apiFormat = format;
    connection.anthropicAuth = "bearer";
    auto client = api::makeChatClient(transport, connection);
    client->setMaxRetries(1);
    client->setTimeoutSeconds(90);
    client->setStreamIdleSeconds(180);
    client->setMaxTokens(256);
    std::vector<std::string> models;
    std::string listError;
    if (client->listModels(models, listError)) {
        printUtf8(name + " models=" + std::to_string(models.size()) + "\n");
    } else {
        printUtf8(name + " models unavailable: " + listError + "\n");
    }

    std::vector<domain::Message> messages;
    domain::Message user;
    user.role = "user";
    user.content = "只回复两个字：OK";
    messages.push_back(user);

    domain::ChatReply reply;
    std::string error;
    if (!client->chat(messages, false, {}, reply, error)) {
        printUtf8(name + " non-stream FAILED: " + error + "\n");
        return 1;
    }
    printUtf8(name + " non-stream content=" + reply.message.content +
              " tokens=" + std::to_string(reply.usage.totalTokens) +
              " finish=" + reply.finishReason + "\n");

    std::string streamed;
    std::string thinking;
    domain::ChatReply streamReply;
    const auto onDelta = [&](const domain::StreamDelta& delta) {
        streamed += delta.content;
        thinking += delta.thinking;
    };
    if (!client->chat(messages, true, onDelta, streamReply, error)) {
        printUtf8(name + " stream FAILED: " + error + "\n");
        return 1;
    }
    if (streamed.empty() && streamReply.message.content.empty()) {
        printUtf8(name + " stream FAILED: empty content\n");
        return 1;
    }
    printUtf8(name + " stream content=" +
              (streamed.empty() ? streamReply.message.content : streamed) +
              " thinking=" + std::to_string(thinking.size()) +
              " tokens=" + std::to_string(streamReply.usage.totalTokens) + "\n");

    messages.clear();
    domain::Message toolUser;
    toolUser.role = "user";
    toolUser.content = "请调用 echo_text 工具，参数 text 设为 hello，不要直接回答。";
    messages.push_back(toolUser);
    domain::ChatReply toolReply;
    if (!client->chat(messages, false, {}, toolReply, error, {echoTool()})) {
        printUtf8(name + " tool FAILED: " + error + "\n");
        return 1;
    }
    if (toolReply.message.toolCalls.empty()) {
        printUtf8(name + " tool FAILED: model did not call echo_text\n");
        return 1;
    }
    printUtf8(name + " tool name=" + toolReply.message.toolCalls.front().name +
              " args=" + toolReply.message.toolCalls.front().arguments + "\n");
    return 0;
}

}  // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    const std::string key = env("BENBEN_LIVE_KEY");
    if (key.empty()) {
        printUtf8("skipped: set BENBEN_LIVE_KEY\n");
        return 0;
    }
    const std::string base = env("BENBEN_LIVE_BASE", "http://api.minimax.cn");
    const std::string model = env("BENBEN_LIVE_MODEL", "MiniMax-M3.1-Flash");
    const std::string openaiBase = env("BENBEN_LIVE_OPENAI_BASE", base + "/v1");
    const std::string responsesBase = env("BENBEN_LIVE_RESPONSES_BASE", base + "/v1");
    const std::string anthropicBase = env("BENBEN_LIVE_ANTHROPIC_BASE",
                                          base + "/anthropic");
    const std::string only = env("BENBEN_LIVE_ONLY");
    printUtf8("base=" + base + "\nmodel=" + model + "\n");

    int failures = 0;
    const auto run = [&](const char* name, const std::string& url,
                         const char* format) {
        if (!only.empty() && std::string(name).find(only) == std::string::npos) return;
        failures += testProtocol(name, url, format, key, model);
    };
    run("openai-chat-completions", openaiBase, "openai-chat-completions");
    run("openai-responses", responsesBase, "openai-responses");
    run("anthropic-messages", anthropicBase, "anthropic-messages");
    if (failures != 0) {
        printUtf8("FAILED protocols=" + std::to_string(failures) + "\n");
        return 1;
    }
    printUtf8("all live protocol tests passed\n");
    return 0;
}
