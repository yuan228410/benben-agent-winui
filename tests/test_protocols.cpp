#include <windows.h>

#include <atomic>
#include <iostream>
#include <string>
#include <vector>

#include "api/anthropic_chat.hpp"
#include "api/chat_client.hpp"
#include "api/responses_chat.hpp"
#include "core/utf8.hpp"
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

domain::Connection makeConnection(int port, const std::string& format) {
    domain::Connection connection;
    connection.baseUrl = "http://127.0.0.1:" + std::to_string(port) + "/v1";
    connection.apiKey = "test-key";
    connection.model = "test-model";
    connection.apiFormat = format;
    return connection;
}

MockHttpServer::Response jsonResponse(const std::string& body) {
    MockHttpServer::Response response;
    response.status = 200;
    response.contentType = "application/json";
    response.chunks = {body};
    return response;
}

MockHttpServer::Response sseResponse(std::vector<std::string> chunks) {
    MockHttpServer::Response response;
    response.status = 200;
    response.contentType = "text/event-stream";
    response.chunks = std::move(chunks);
    return response;
}

int testAnthropicNonStream() {
    MockHttpServer server;
    std::string error;
    CHECK(server.start(error));
    server.enqueue(jsonResponse(
        R"({"content":[{"type":"thinking","thinking":"想一下","signature":"sig-1"},)"
        R"({"type":"text","text":"你好"},)"
        R"({"type":"tool_use","id":"toolu_1","name":"read_file","input":{"path":"a.txt"}}],)"
        R"("stop_reason":"tool_use",)"
        R"("usage":{"input_tokens":10,"cache_read_input_tokens":4,"output_tokens":5}})"));
    server.enqueue(jsonResponse(R"({"data":[{"id":"claude-test"}]})"));

    platform::WinHttpTransport transport;
    api::AnthropicChatClient client(transport, makeConnection(server.port(),
                                                              "anthropic-messages"));
    client.setReasoning({"anthropic", "medium"});
    std::vector<domain::Message> messages;
    domain::Message system;
    system.role = "system";
    system.content = "be nice";
    messages.push_back(system);
    domain::Message user;
    user.role = "user";
    user.content = "hi";
    messages.push_back(user);
    domain::Message tool;
    tool.role = "tool";
    tool.toolCallId = "toolu_0";
    tool.content = "file body";
    messages.push_back(tool);

    domain::ToolSpec spec;
    spec.name = "read_file";
    spec.description = "read a file";
    spec.parameters = core::Json::makeObject();
    domain::ChatReply reply;
    CHECK(client.chat(messages, false, {}, reply, error, {spec}));
    CHECK(error.empty());
    CHECK(reply.message.content == "你好");
    CHECK(reply.message.reasoning == "想一下");
    CHECK(reply.message.reasoningSignature == "sig-1");
    CHECK(reply.message.toolCalls.size() == 1);
    CHECK(reply.message.toolCalls[0].id == "toolu_1");
    CHECK(reply.message.toolCalls[0].name == "read_file");
    CHECK(reply.message.toolCalls[0].arguments.find("a.txt") != std::string::npos);
    CHECK(reply.finishReason == "tool_calls");
    CHECK(reply.usage.promptTokens == 14);
    CHECK(reply.usage.completionTokens == 5);
    CHECK(reply.usage.totalTokens == 19);
    CHECK(reply.usage.cachedTokens == 4);

    CHECK(server.lastPath() == "/v1/messages");
    const std::string body = server.lastBody();
    CHECK(body.find("\"system\":\"be nice\"") != std::string::npos);
    CHECK(body.find("\"max_tokens\":8192") != std::string::npos);
    CHECK(body.find("\"thinking\":{\"type\":\"enabled\",\"budget_tokens\":4096}") !=
          std::string::npos);
    CHECK(body.find("\"input_schema\"") != std::string::npos);
    CHECK(body.find("\"tool_result\"") != std::string::npos);
    const std::string headers = server.lastHeaders();
    CHECK(headers.find("x-api-key: test-key") != std::string::npos);
    CHECK(headers.find("anthropic-version: 2023-06-01") != std::string::npos);

    std::vector<std::string> models;
    CHECK(client.listModels(models, error));
    CHECK(models.size() == 1 && models[0] == "claude-test");
    CHECK(server.lastPath() == "/v1/models");
    server.stop();
    return 0;
}

int testAnthropicStream() {
    MockHttpServer server;
    std::string error;
    CHECK(server.start(error));
    server.enqueue(sseResponse({
        "event: message_start\ndata: {\"type\":\"message_start\",\"message\":"
        "{\"usage\":{\"input_tokens\":7,\"cache_read_input_tokens\":2}}}\n\n",
        "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":"
        "{\"type\":\"text\",\"text\":\"\"}}\n\n",
        "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":"
        "{\"type\":\"text_delta\",\"text\":\"你\"}}\n\n",
        "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":"
        "{\"type\":\"text_delta\",\"text\":\"好\"}}\n\n",
        "data: {\"type\":\"content_block_start\",\"index\":2,\"content_block\":"
        "{\"type\":\"thinking\",\"thinking\":\"\"}}\n\n",
        "data: {\"type\":\"content_block_delta\",\"index\":2,\"delta\":"
        "{\"type\":\"thinking_delta\",\"thinking\":\"想\"}}\n\n",
        "data: {\"type\":\"content_block_delta\",\"index\":2,\"delta\":"
        "{\"type\":\"thinking_delta\",\"thinking\":\"法\"}}\n\n",
        "data: {\"type\":\"content_block_delta\",\"index\":2,\"delta\":"
        "{\"type\":\"signature_delta\",\"signature\":\"sig-2\"}}\n\n",
        "data: {\"type\":\"content_block_stop\",\"index\":2}\n\n",
        "data: {\"type\":\"content_block_start\",\"index\":1,\"content_block\":"
        "{\"type\":\"tool_use\",\"id\":\"toolu_9\",\"name\":\"list_dir\"}}\n\n",
        "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":"
        "{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"path\\\":\\\"b\\\"}\"}}\n\n",
        "data: {\"type\":\"content_block_stop\",\"index\":1}\n\n",
        "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"tool_use\"},"
        "\"usage\":{\"output_tokens\":6}}\n\n",
        "data: {\"type\":\"message_stop\"}\n\n"}));

    platform::WinHttpTransport transport;
    api::AnthropicChatClient client(transport, makeConnection(server.port(),
                                                              "anthropic-messages"));
    std::vector<domain::Message> messages;
    domain::Message user;
    user.role = "user";
    user.content = "hi";
    messages.push_back(user);
    std::string streamed;
    std::string thinking;
    domain::ChatReply reply;
    CHECK(client.chat(messages, true,
                      [&](const domain::StreamDelta& delta) {
                          streamed += delta.content;
                          thinking += delta.thinking;
                      },
                      reply, error));
    CHECK(streamed == "你好");
    CHECK(thinking == "想法");
    CHECK(reply.message.content == "你好");
    CHECK(reply.message.reasoning == "想法");
    CHECK(reply.message.reasoningSignature == "sig-2");
    CHECK(reply.message.toolCalls.size() == 1);
    CHECK(reply.message.toolCalls[0].arguments.find("\"b\"") != std::string::npos);
    CHECK(reply.finishReason == "tool_calls");
    CHECK(reply.usage.promptTokens == 9);
    CHECK(reply.usage.completionTokens == 6);
    CHECK(server.lastBody().find("\"stream\":true") != std::string::npos);
    server.stop();
    return 0;
}

int testResponsesNonStream() {
    MockHttpServer server;
    std::string error;
    CHECK(server.start(error));
    server.enqueue(jsonResponse(
        R"({"output":[)"
        R"({"type":"reasoning","content":[{"type":"reasoning_text","text":"思考"}]},)"
        R"({"type":"message","content":[{"type":"output_text","text":"结果"}]},)"
        R"({"type":"function_call","call_id":"call_7","name":"list_dir","arguments":"{}"}],)"
        R"("usage":{"input_tokens":12,"output_tokens":4,"total_tokens":16,)"
        R"("input_tokens_details":{"cached_tokens":3}}})"));
    server.enqueue(jsonResponse(R"({"data":[{"id":"gpt-test"}]})"));

    platform::WinHttpTransport transport;
    api::ResponsesChatClient client(transport, makeConnection(server.port(),
                                                              "openai-responses"));
    client.setReasoning({"openai", "high"});
    std::vector<domain::Message> messages;
    domain::Message system;
    system.role = "system";
    system.content = "sys";
    messages.push_back(system);
    domain::Message user;
    user.role = "user";
    user.content = "hi";
    messages.push_back(user);

    domain::ToolSpec spec;
    spec.name = "list_dir";
    spec.description = "list";
    spec.parameters = core::Json::makeObject();
    domain::ChatReply reply;
    CHECK(client.chat(messages, false, {}, reply, error, {spec}));
    CHECK(reply.message.content == "结果");
    CHECK(reply.message.reasoning == "思考");
    CHECK(reply.message.toolCalls.size() == 1);
    CHECK(reply.message.toolCalls[0].id == "call_7");
    CHECK(reply.finishReason == "tool_calls");
    CHECK(reply.usage.promptTokens == 12);
    CHECK(reply.usage.completionTokens == 4);
    CHECK(reply.usage.totalTokens == 16);
    CHECK(reply.usage.cachedTokens == 3);
    CHECK(server.lastPath() == "/v1/responses");
    const std::string body = server.lastBody();
    CHECK(body.find("\"instructions\":\"sys\"") != std::string::npos);
    CHECK(body.find("\"max_output_tokens\":8192") != std::string::npos);
    CHECK(body.find("\"store\":false") != std::string::npos);
    CHECK(body.find("\"reasoning\":{\"effort\":\"high\"}") != std::string::npos);

    std::vector<std::string> models;
    CHECK(client.listModels(models, error));
    CHECK(models.size() == 1 && models[0] == "gpt-test");
    server.stop();
    return 0;
}

int testResponsesStream() {
    MockHttpServer server;
    std::string error;
    CHECK(server.start(error));
    server.enqueue(sseResponse({
        "data: {\"type\":\"response.output_item.added\",\"output_index\":0,"
        "\"item\":{\"type\":\"function_call\",\"call_id\":\"call_2\","
        "\"name\":\"list_dir\",\"arguments\":\"\"}}\n\n",
        "data: {\"type\":\"response.function_call_arguments.delta\","
        "\"output_index\":0,\"delta\":\"{\\\"path\\\":\\\"c\\\"}\"}\n\n",
        "data: {\"type\":\"response.reasoning_text.delta\",\"delta\":\"想\"}\n\n",
        "data: {\"type\":\"response.output_text.delta\",\"delta\":\"好\"}\n\n",
        "data: {\"type\":\"response.completed\",\"response\":{"
        "\"output\":[{\"type\":\"message\",\"content\":[{\"type\":\"output_text\","
        "\"text\":\"好\"}]},{\"type\":\"function_call\",\"call_id\":\"call_2\","
        "\"name\":\"list_dir\",\"arguments\":\"{\\\"path\\\":\\\"c\\\"}\"}],"
        "\"usage\":{\"input_tokens\":5,\"output_tokens\":2,\"total_tokens\":7}}}\n\n"}));

    platform::WinHttpTransport transport;
    api::ResponsesChatClient client(transport, makeConnection(server.port(),
                                                              "openai-responses"));
    std::vector<domain::Message> messages;
    domain::Message user;
    user.role = "user";
    user.content = "hi";
    messages.push_back(user);
    std::string streamed;
    std::string thinking;
    domain::ChatReply reply;
    CHECK(client.chat(messages, true,
                      [&](const domain::StreamDelta& delta) {
                          streamed += delta.content;
                          thinking += delta.thinking;
                      },
                      reply, error));
    CHECK(streamed == "好");
    CHECK(thinking == "想");
    CHECK(reply.message.content == "好");
    CHECK(reply.message.toolCalls.size() == 1);
    CHECK(reply.message.toolCalls[0].id == "call_2");
    CHECK(reply.message.toolCalls[0].arguments.find("\"c\"") != std::string::npos);
    CHECK(reply.finishReason == "tool_calls");
    CHECK(reply.usage.totalTokens == 7);
    server.stop();
    return 0;
}

int testVisionSerialization() {
    const std::string image = "data:image/png;base64,AAAA";
    std::vector<domain::Message> messages;
    domain::Message user;
    user.role = "user";
    user.content = "look";
    user.images.push_back(image);
    messages.push_back(user);

    {
        MockHttpServer server;
        std::string error;
        CHECK(server.start(error));
        server.enqueue(jsonResponse(
            R"({"choices":[{"message":{"content":"ok"},"finish_reason":"stop"}]})"));
        platform::WinHttpTransport transport;
        auto client = api::makeChatClient(
            transport, makeConnection(server.port(), "openai-chat-completions"));
        domain::ChatReply reply;
        CHECK(client->chat(messages, false, {}, reply, error));
        const std::string body = server.lastBody();
        CHECK(body.find("\"type\":\"image_url\"") != std::string::npos);
        CHECK(body.find(image) != std::string::npos);
        server.stop();
    }
    {
        MockHttpServer server;
        std::string error;
        CHECK(server.start(error));
        server.enqueue(jsonResponse(
            R"({"output":[{"type":"message","content":[{"type":"output_text","text":"ok"}]}]})"));
        platform::WinHttpTransport transport;
        auto client = api::makeChatClient(
            transport, makeConnection(server.port(), "openai-responses"));
        domain::ChatReply reply;
        CHECK(client->chat(messages, false, {}, reply, error));
        const std::string body = server.lastBody();
        CHECK(body.find("\"type\":\"input_image\"") != std::string::npos);
        CHECK(body.find("\"image_url\":\"" + image + "\"") != std::string::npos);
        server.stop();
    }
    {
        MockHttpServer server;
        std::string error;
        CHECK(server.start(error));
        server.enqueue(jsonResponse(
            R"({"content":[{"type":"text","text":"ok"}],"stop_reason":"end_turn"})"));
        platform::WinHttpTransport transport;
        auto client = api::makeChatClient(
            transport, makeConnection(server.port(), "anthropic-messages"));
        domain::ChatReply reply;
        CHECK(client->chat(messages, false, {}, reply, error));
        const std::string body = server.lastBody();
        CHECK(body.find("\"type\":\"image\"") != std::string::npos);
        CHECK(body.find("\"media_type\":\"image/png\"") != std::string::npos);
        CHECK(body.find("\"data\":\"AAAA\"") != std::string::npos);
        server.stop();
    }
    return 0;
}

int testFactory() {
    CHECK(api::normalizeApiFormat("Anthropic") == "anthropic-messages");
    CHECK(api::normalizeApiFormat("responses") == "openai-responses");
    CHECK(api::normalizeApiFormat("") == "openai-chat-completions");
    CHECK(api::apiFormatLabel("anthropic-messages") == L"Anthropic Messages");
    CHECK(api::apiFormatLabel("openai-responses") == L"OpenAI Responses");
    CHECK(api::apiFormatLabel("openai-chat-completions") == L"OpenAI Chat Completions");

    MockHttpServer server;
    std::string error;
    CHECK(server.start(error));
    server.enqueue(jsonResponse(R"({"choices":[{"message":{"content":"ok"},)"
                                R"("finish_reason":"stop"}]})"));
    platform::WinHttpTransport transport;
    auto client = api::makeChatClient(transport, makeConnection(server.port(), "openai"));
    CHECK(client != nullptr);
    std::vector<domain::Message> messages;
    domain::Message user;
    user.role = "user";
    user.content = "hi";
    messages.push_back(user);
    domain::ChatReply reply;
    CHECK(client->chat(messages, false, {}, reply, error));
    CHECK(reply.message.content == "ok");
    CHECK(server.lastPath() == "/v1/chat/completions");
    server.stop();
    return 0;
}

}  // namespace


int testCancellation() {
    platform::WinHttpTransport transport;
    auto client = api::makeChatClient(transport, makeConnection(1, "openai"));
    std::atomic<bool> cancelled{true};
    client->setCancellation(&cancelled);
    std::vector<domain::Message> messages;
    domain::Message user;
    user.role = "user";
    user.content = "hi";
    messages.push_back(user);
    domain::ChatReply reply;
    std::string error;
    CHECK(!client->chat(messages, false, {}, reply, error));
    CHECK(error == "cancelled");
    return 0;
}
int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    if (testAnthropicNonStream() != 0) return 1;
    if (testAnthropicStream() != 0) return 1;
    if (testResponsesNonStream() != 0) return 1;
    if (testResponsesStream() != 0) return 1;
    if (testVisionSerialization() != 0) return 1;
    if (testFactory() != 0) return 1;
    if (testCancellation() != 0) return 1;
    std::cout << "protocol tests passed\n";
    return 0;
}
