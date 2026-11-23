#include <windows.h>

#include <iostream>
#include <string>
#include <vector>

#include "api/openai_chat.hpp"
#include "api/sse.hpp"
#include "core/json.hpp"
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

domain::Connection makeConnection(int port) {
    domain::Connection connection;
    connection.baseUrl = "http://127.0.0.1:" + std::to_string(port) + "/v1";
    connection.apiKey = "test-key";
    connection.model = "test-model";
    return connection;
}

MockHttpServer::Response jsonResponse(const std::string& body) {
    MockHttpServer::Response response;
    response.status = 200;
    response.contentType = "application/json";
    response.chunks = {body};
    return response;
}

int testSseParser() {
    std::vector<api::SseEvent> events;
    api::SseParser parser([&events](const api::SseEvent& event) { events.push_back(event); });
    const std::vector<std::string> pieces = {
        ": keepalive\r\n\r\n", "event: foo\r\n", "data: hel", "lo\r\n",
        "data: world\r\n\r\n", "data: [DONE]\r\n\r\n"};
    for (const auto& piece : pieces) {
        std::string error;
        CHECK(parser.feed(piece.data(), piece.size(), &error));
        CHECK(error.empty());
    }
    std::string error;
    CHECK(parser.finish(&error));
    CHECK(events.size() == 2);
    CHECK(events[0].event == "foo");
    CHECK(events[0].data == "hello\nworld");
    CHECK(events[1].data == "[DONE]");
    return 0;
}

int testTransport() {
    MockHttpServer server;
    std::string error;
    CHECK(server.start(error));
    server.enqueue(jsonResponse(R"({"ok":true})"));

    platform::WinHttpTransport transport;
    api::HttpRequest request;
    request.url = core::toWide("http://127.0.0.1:" + std::to_string(server.port()) + "/ping");
    request.method = "GET";
    request.idleTimeoutMs = 5000;
    api::HttpResponse response;
    CHECK(transport.send(request, response, error));
    CHECK(response.status == 200);
    CHECK(response.body == R"({"ok":true})");
    CHECK(response.contentType.find("application/json") != std::string::npos);
    server.stop();
    return 0;
}

int testNonStreamChat() {
    MockHttpServer server;
    std::string error;
    CHECK(server.start(error));
    server.enqueue(jsonResponse(
        R"({"choices":[{"message":{"role":"assistant","content":"你好",)"
        R"("reasoning_content":"想一下"},"finish_reason":"stop"}],)"
        R"("usage":{"prompt_tokens":10,"completion_tokens":5,"total_tokens":15,)"
        R"("prompt_tokens_details":{"cached_tokens":4}}})"));

    platform::WinHttpTransport transport;
    api::OpenAIChatClient client(transport, makeConnection(server.port()));
    std::vector<domain::Message> messages;
    messages.push_back(domain::Message{"user", "hi", {}, {}, {}, {}, false, {}, {}});
    domain::ChatReply reply;
    CHECK(client.chat(messages, false, {}, reply, error));
    CHECK(error.empty());
    CHECK(reply.message.content == "你好");
    CHECK(reply.message.reasoning == "想一下");
    CHECK(reply.finishReason == "stop");
    CHECK(reply.usage.promptTokens == 10);
    CHECK(reply.usage.completionTokens == 5);
    CHECK(reply.usage.totalTokens == 15);
    CHECK(reply.usage.cachedTokens == 4);

    CHECK(server.lastMethod() == "POST");
    CHECK(server.lastPath() == "/v1/chat/completions");
    const std::string body = server.lastBody();
    CHECK(body.find("\"model\":\"test-model\"") != std::string::npos);
    CHECK(body.find("\"stream\"") == std::string::npos);
    const std::string headers = server.lastHeaders();
    CHECK(headers.find("Authorization: Bearer test-key") != std::string::npos);
    server.stop();
    return 0;
}

int testStreamChat() {
    MockHttpServer server;
    std::string error;
    CHECK(server.start(error));
    MockHttpServer::Response response;
    response.status = 200;
    response.contentType = "text/event-stream";
    response.chunks = {
        "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"想\"}}]}\n\n",
        "data: {\"choices\":[{\"delta\":{\"content\":\"你\"}}]}\n\n",
        "data: {\"choices\":[{\"delta\":{\"content\":\"好\"}}]}\n\n",
        "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n",
        "data: {\"usage\":{\"prompt_tokens\":3,\"completion_tokens\":2,\"total_tokens\":5}}\n\n",
        "data: [DONE]\n\n"};
    server.enqueue(response);

    platform::WinHttpTransport transport;
    api::OpenAIChatClient client(transport, makeConnection(server.port()));
    client.setReasoning({"deepseek", "low"});
    std::vector<domain::Message> messages;
    messages.push_back(domain::Message{"user", "hi", {}, {}, {}, {}, false, {}, {}});
    std::string streamed;
    std::string thinking;
    domain::ChatReply reply;
    const auto onDelta = [&](const domain::StreamDelta& delta) {
        streamed += delta.content;
        thinking += delta.thinking;
    };
    CHECK(client.chat(messages, true, onDelta, reply, error));
    CHECK(error.empty());
    CHECK(streamed == "你好");
    CHECK(thinking == "想");
    CHECK(reply.message.content == "你好");
    CHECK(reply.finishReason == "stop");
    CHECK(reply.usage.totalTokens == 5);
    CHECK(server.lastBody().find("\"stream\":true") != std::string::npos);
    CHECK(server.lastBody().find("\"include_usage\":true") != std::string::npos);
    CHECK(server.lastBody().find("\"reasoning_effort\":\"low\"") != std::string::npos);
    CHECK(server.lastBody().find("\"thinking\":{\"type\":\"enabled\"}") !=
          std::string::npos);
    server.stop();
    return 0;
}

int testRetry() {
    MockHttpServer server;
    std::string error;
    CHECK(server.start(error));
    MockHttpServer::Response limited;
    limited.status = 429;
    limited.contentType = "application/json";
    limited.chunks = {R"({"error":"rate limited"})"};
    limited.retryAfter = "0";
    server.enqueue(limited);
    server.enqueue(jsonResponse(
        R"({"choices":[{"message":{"role":"assistant","content":"ok"},"finish_reason":"stop"}]})"));

    platform::WinHttpTransport transport;
    api::OpenAIChatClient client(transport, makeConnection(server.port()));
    std::vector<domain::Message> messages;
    messages.push_back(domain::Message{"user", "hi", {}, {}, {}, {}, false, {}, {}});
    domain::ChatReply reply;
    CHECK(client.chat(messages, false, {}, reply, error));
    CHECK(reply.message.content == "ok");
    CHECK(server.requestCount() == 2);
    server.stop();
    return 0;
}

int testStreamFallback() {
    MockHttpServer server;
    std::string error;
    CHECK(server.start(error));
    MockHttpServer::Response unsupported;
    unsupported.status = 400;
    unsupported.contentType = "application/json";
    unsupported.chunks = {R"({"error":"stream not supported"})"};
    server.enqueue(unsupported);
    server.enqueue(unsupported);
    server.enqueue(jsonResponse(
        R"({"choices":[{"message":{"role":"assistant","content":"fallback"},)"
        R"("finish_reason":"stop"}]})"));

    platform::WinHttpTransport transport;
    api::OpenAIChatClient client(transport, makeConnection(server.port()));
    std::vector<domain::Message> messages;
    messages.push_back(domain::Message{"user", "hi", {}, {}, {}, {}, false, {}, {}});
    domain::ChatReply reply;
    CHECK(client.chat(messages, true, [](const domain::StreamDelta&) {}, reply, error));
    CHECK(reply.message.content == "fallback");
    CHECK(server.requestCount() == 3);
    server.stop();
    return 0;
}

int testListModels() {
    MockHttpServer server;
    std::string error;
    CHECK(server.start(error));
    server.enqueue(jsonResponse(R"({"data":[{"id":"m1"},{"id":"m2"}]})"));

    platform::WinHttpTransport transport;
    api::OpenAIChatClient client(transport, makeConnection(server.port()));
    std::vector<std::string> models;
    CHECK(client.listModels(models, error));
    CHECK(models.size() == 2);
    CHECK(models[0] == "m1");
    CHECK(models[1] == "m2");
    CHECK(server.lastPath() == "/v1/models");
    server.stop();
    return 0;
}

int testHttpError() {
    MockHttpServer server;
    std::string error;
    CHECK(server.start(error));
    MockHttpServer::Response unauthorized;
    unauthorized.status = 401;
    unauthorized.contentType = "application/json";
    unauthorized.chunks = {R"({"error":{"message":"bad key"}})"};
    server.enqueue(unauthorized);

    platform::WinHttpTransport transport;
    api::OpenAIChatClient client(transport, makeConnection(server.port()));
    std::vector<domain::Message> messages;
    messages.push_back(domain::Message{"user", "hi", {}, {}, {}, {}, false, {}, {}});
    domain::ChatReply reply;
    CHECK(!client.chat(messages, false, {}, reply, error));
    CHECK(error.find("HTTP 401") != std::string::npos);
    CHECK(error.find("bad key") != std::string::npos);
    CHECK(server.requestCount() == 1);
    server.stop();
    return 0;
}

}  // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    if (testSseParser() != 0) return 1;
    if (testTransport() != 0) return 1;
    if (testNonStreamChat() != 0) return 1;
    if (testStreamChat() != 0) return 1;
    if (testRetry() != 0) return 1;
    if (testStreamFallback() != 0) return 1;
    if (testListModels() != 0) return 1;
    if (testHttpError() != 0) return 1;
    std::cout << "openai tests passed\n";
    return 0;
}
