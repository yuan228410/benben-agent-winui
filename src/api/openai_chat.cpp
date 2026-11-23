#include "api/openai_chat.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <map>
#include <sstream>
#include <thread>

#include "api/sse.hpp"
#include "api/http_util.hpp"
#include "core/json.hpp"
#include "core/utf8.hpp"

namespace api {
namespace {

using detail::kMaxErrorBody;
using detail::kMaxJsonBody;
using detail::kMaxErrorSnippet;
using detail::kMaxDebugSnippet;
using detail::trimTrailingSlash;
using detail::statusRetryable;
using detail::statusNoStream;
using detail::delayFor;
using detail::sleepMs;
using detail::httpError;
using detail::readStream;

std::string extractText(const core::Json* content) {
    if (content == nullptr) return {};
    if (content->isString()) return content->string();
    if (content->isArray()) {
        std::string out;
        for (const auto& part : content->array()) {
            if (!part.isObject()) continue;
            const core::Json* type = part.find("type");
            if (type != nullptr && type->isString() && type->string() != "text") continue;
            const core::Json* text = part.find("text");
            if (text != nullptr && text->isString()) {
                if (!out.empty()) out.push_back('\n');
                out += text->string();
            }
        }
        return out;
    }
    return {};
}

domain::Usage parseUsage(const core::Json& usage) {
    domain::Usage out;
    if (const auto* value = usage.find("prompt_tokens")) {
        out.promptTokens = value->integer();
    }
    if (const auto* value = usage.find("completion_tokens")) {
        out.completionTokens = value->integer();
    }
    if (const auto* value = usage.find("total_tokens")) {
        out.totalTokens = value->integer();
    }
    if (const auto* details = usage.find("prompt_tokens_details");
        details != nullptr && details->isObject()) {
        if (const auto* cached = details->find("cached_tokens")) {
            out.cachedTokens = cached->integer();
        }
    }
    if (out.cachedTokens == 0) {
        if (const auto* cached = usage.find("cache_read_input_tokens")) {
            out.cachedTokens = cached->integer();
        }
    }
    return out;
}

std::string mergeToolArguments(const std::string& existing, const std::string& fragment) {
    if (fragment.empty()) return existing;
    if (existing.empty() || fragment == existing) return fragment;
    const size_t first = fragment.find_first_not_of(" \t\r\n");
    if (first != std::string::npos && fragment[first] == '{' && fragment.size() >= existing.size()) {
        return fragment;
    }
    return existing + fragment;
}

core::Json buildMessage(const domain::Message& message) {
    core::Json item = core::Json::makeObject();
    item.set("role", core::Json(message.role));
    if (!message.images.empty()) {
        core::Json content = core::Json::makeArray();
        if (!message.content.empty()) {
            core::Json text = core::Json::makeObject();
            text.set("type", core::Json("text"));
            text.set("text", core::Json(message.content));
            content.push(std::move(text));
        }
        for (const auto& image : message.images) {
            core::Json part = core::Json::makeObject();
            part.set("type", core::Json("image_url"));
            core::Json url = core::Json::makeObject();
            url.set("url", core::Json(image));
            part.set("image_url", std::move(url));
            content.push(std::move(part));
        }
        item.set("content", std::move(content));
    } else {
        item.set("content", core::Json(message.content));
    }
    if (message.role == "tool" && !message.toolCallId.empty()) {
        item.set("tool_call_id", core::Json(message.toolCallId));
    }
    if (!message.toolCalls.empty()) {
        core::Json calls = core::Json::makeArray();
        for (const auto& call : message.toolCalls) {
            core::Json entry = core::Json::makeObject();
            entry.set("id", core::Json(call.id));
            entry.set("type", core::Json("function"));
            core::Json function = core::Json::makeObject();
            function.set("name", core::Json(call.name));
            function.set("arguments", core::Json(call.arguments));
            entry.set("function", std::move(function));
            calls.push(std::move(entry));
        }
        item.set("tool_calls", std::move(calls));
    }
    return item;
}

}  // namespace

OpenAIChatClient::OpenAIChatClient(HttpTransport& transport, domain::Connection connection)
    : ChatClient(transport, std::move(connection)) {}

std::string OpenAIChatClient::chatUrl() const {
    const std::string base = trimTrailingSlash(connection_.baseUrl);
    return base.empty() ? std::string() : base + "/chat/completions";
}

std::string OpenAIChatClient::modelsUrl() const {
    const std::string base = trimTrailingSlash(connection_.baseUrl);
    return base.empty() ? std::string() : base + "/models";
}

HttpRequest OpenAIChatClient::buildChatRequest(
    const std::vector<domain::Message>& messages,
    const std::vector<domain::ToolSpec>& tools, bool stream, bool includeUsage) const {
    HttpRequest request;
    request.url = core::toWide(chatUrl());
    request.method = "POST";
    request.headers.emplace_back("Content-Type", "application/json");
    request.headers.emplace_back("Accept", stream ? "text/event-stream" : "application/json");
    if (!connection_.apiKey.empty()) {
        request.headers.emplace_back("Authorization", "Bearer " + connection_.apiKey);
    }

    core::Json root = core::Json::makeObject();
    root.set("model", core::Json(connection_.model));
    core::Json encoded = core::Json::makeArray();
    for (const auto& message : messages) {
        encoded.push(buildMessage(message));
    }
    root.set("messages", std::move(encoded));

    if (temperature_ >= 0.0) root.set("temperature", core::Json(temperature_));
    if (maxTokens_ > 0) root.set("max_tokens", core::Json(maxTokens_));
    if (!reasoning_.empty() && reasoning_.provider != "anthropic") {
        const std::string level = reasoning_.level;
        if (level == "off") {
            if (reasoning_.provider == "deepseek" || reasoning_.provider == "kimi") {
                core::Json thinking = core::Json::makeObject();
                thinking.set("type", core::Json("disabled"));
                root.set("thinking", std::move(thinking));
            }
        } else {
            std::string effort = "medium";
            if (level == "minimal" || level == "low") effort = "low";
            if (level == "high") effort = "high";
            if (level == "max") {
                effort = reasoning_.provider == "minimax" ? "max" : "high";
            }
            root.set("reasoning_effort", core::Json(effort));
            if (reasoning_.provider == "deepseek" || reasoning_.provider == "kimi" ||
                reasoning_.provider == "minimax") {
                core::Json thinking = core::Json::makeObject();
                thinking.set("type", core::Json("enabled"));
                root.set("thinking", std::move(thinking));
            }
        }
    }
    if (!tools.empty()) {
        core::Json encodedTools = core::Json::makeArray();
        for (const auto& tool : tools) {
            core::Json entry = core::Json::makeObject();
            entry.set("type", core::Json("function"));
            core::Json function = core::Json::makeObject();
            function.set("name", core::Json(tool.name));
            function.set("description", core::Json(tool.description));
            function.set("parameters", tool.parameters);
            entry.set("function", std::move(function));
            encodedTools.push(std::move(entry));
        }
        root.set("tools", std::move(encodedTools));
        root.set("tool_choice", core::Json("auto"));
    }
    if (stream) {
        root.set("stream", core::Json(true));
        if (includeUsage) {
            core::Json options = core::Json::makeObject();
            options.set("include_usage", core::Json(true));
            root.set("stream_options", std::move(options));
        }
    }

    request.body = root.dump();
    request.idleTimeoutMs = stream ? streamIdleSeconds_ * 1000 : timeoutSeconds_ * 1000;
    request.timeoutMs = timeoutSeconds_ * 1000;
    request.streamTotalTimeoutMs = stream ? streamTotalTimeoutSeconds_ * 1000 : 0;
    return request;
}

HttpRequest OpenAIChatClient::buildModelsRequest() const {
    HttpRequest request;
    request.url = core::toWide(modelsUrl());
    request.method = "GET";
    request.headers.emplace_back("Accept", "application/json");
    if (!connection_.apiKey.empty()) {
        request.headers.emplace_back("Authorization", "Bearer " + connection_.apiKey);
    }
    request.idleTimeoutMs = std::min(timeoutSeconds_, 30) * 1000;
    request.timeoutMs = request.idleTimeoutMs;
    return request;
}

bool OpenAIChatClient::parseReply(const core::Json& root, domain::ChatReply& reply,
                                  std::string& error) const {
    const core::Json* choices = root.find("choices");
    if (choices == nullptr || !choices->isArray() || choices->array().empty()) {
        error = "Unexpected API response: " + root.dump().substr(0, kMaxErrorSnippet);
        return false;
    }
    const core::Json& choice = choices->array().front();
    if (!choice.isObject()) {
        error = "Unexpected API response: " + root.dump().substr(0, kMaxErrorSnippet);
        return false;
    }
    const core::Json* message = choice.find("message");
    if (message == nullptr || !message->isObject()) {
        error = "Unexpected API response: " + root.dump().substr(0, kMaxErrorSnippet);
        return false;
    }

    reply = {};
    reply.message.role = "assistant";
    reply.message.content = extractText(message->find("content"));

    const core::Json* reasoning = message->find("reasoning_content");
    if (reasoning == nullptr || !reasoning->isString()) reasoning = message->find("reasoning");
    if (reasoning != nullptr && reasoning->isString()) {
        reply.message.reasoning = reasoning->string();
    }

    if (const core::Json* calls = message->find("tool_calls");
        calls != nullptr && calls->isArray()) {
        for (const auto& call : calls->array()) {
            if (!call.isObject()) continue;
            domain::ToolCall parsed;
            if (const auto* id = call.find("id"); id != nullptr && id->isString()) {
                parsed.id = id->string();
            }
            if (const auto* function = call.find("function");
                function != nullptr && function->isObject()) {
                if (const auto* name = function->find("name"); name != nullptr && name->isString()) {
                    parsed.name = name->string();
                }
                if (const auto* args = function->find("arguments")) {
                    if (args->isString()) {
                        parsed.arguments = args->string();
                    } else if (!args->isNull()) {
                        parsed.arguments = args->dump();
                    }
                }
            }
            if (parsed.arguments.empty()) parsed.arguments = "{}";
            reply.message.toolCalls.push_back(std::move(parsed));
        }
    }

    if (const core::Json* usage = root.find("usage"); usage != nullptr && usage->isObject()) {
        reply.usage = parseUsage(*usage);
    }
    if (const core::Json* finish = choice.find("finish_reason");
        finish != nullptr && finish->isString()) {
        reply.finishReason = finish->string();
    }
    return true;
}

bool OpenAIChatClient::chat(const std::vector<domain::Message>& messages, bool stream,
                            const domain::DeltaCallback& onDelta, domain::ChatReply& reply,
                            std::string& error,
                            const std::vector<domain::ToolSpec>& tools) {
    error.clear();
    if (chatUrl().empty()) {
        error = "base URL is empty";
        return false;
    }
    if (connection_.model.empty()) {
        error = "model is empty";
        return false;
    }
    if (!stream) return chatNonStream(messages, tools, reply, error);
    return chatStream(messages, tools, onDelta, reply, error);
}

bool OpenAIChatClient::chatNonStream(const std::vector<domain::Message>& messages,
                                     const std::vector<domain::ToolSpec>& tools,
                                     domain::ChatReply& reply, std::string& error) {
    int attempt = 0;
    for (;;) {
        if (cancelled()) { error = "cancelled"; return false; }
        HttpResponse response;
        std::string requestError;
        const HttpRequest request = buildChatRequest(messages, tools, false, false);
        if (!transport_.send(request, response, requestError)) {
            if (attempt >= maxRetries_) {
                error = requestError;
                return false;
            }
            if (!retrySleep(delayFor("", attempt++), error)) return false;
            continue;
        }
        if (response.status >= 200 && response.status < 300) {
            std::string parseError;
            const core::Json root = core::Json::parse(response.body, &parseError);
            if (!parseError.empty()) {
                error = "API returned invalid JSON: " + response.body.substr(0, kMaxDebugSnippet);
                return false;
            }
            return parseReply(root, reply, error);
        }
        error = httpError(response.status, response.body);
        if (statusRetryable(response.status) && attempt < maxRetries_) {
            if (!retrySleep(delayFor(response.retryAfter, attempt++), error)) return false;
            continue;
        }
        return false;
    }
}

bool OpenAIChatClient::chatStream(const std::vector<domain::Message>& messages,
                                  const std::vector<domain::ToolSpec>& tools,
                                  const domain::DeltaCallback& onDelta, domain::ChatReply& reply,
                                  std::string& error) {
    bool includeUsage = includeUsage_;
    int attempt = 0;

    for (;;) {
        if (cancelled()) { error = "cancelled"; return false; }
        HttpResponse meta;
        std::string requestError;
        const HttpRequest request = buildChatRequest(messages, tools, true, includeUsage);
        auto stream = transport_.open(request, meta, requestError);
        if (!stream) {
            if (attempt >= maxRetries_) {
                error = requestError;
                return false;
            }
            if (!retrySleep(delayFor("", attempt++), error)) return false;
            continue;
        }

        if (meta.status < 200 || meta.status >= 300) {
            std::string body;
            std::string readError;
            readStream(*stream, body, kMaxErrorBody, readError);
            stream.reset();

            if (statusNoStream(meta.status)) {
                if (includeUsage) {
                    includeUsage = false;
                    continue;
                }
                return chatNonStream(messages, tools, reply, error);
            }
            error = httpError(meta.status, body);
            if (statusRetryable(meta.status) && attempt < maxRetries_) {
                if (!retrySleep(delayFor(meta.retryAfter, attempt++), error)) return false;
                continue;
            }
            return false;
        }

        if (meta.contentType.find("application/json") != std::string::npos) {
            std::string body;
            std::string readError;
            if (!readStream(*stream, body, 0, readError)) {
                error = readError;
                return false;
            }
            stream.reset();
            std::string parseError;
            const core::Json root = core::Json::parse(body, &parseError);
            if (!parseError.empty()) {
                error = "API returned invalid JSON: " + body.substr(0, kMaxDebugSnippet);
                return false;
            }
            return parseReply(root, reply, error);
        }

        std::string content;
        std::string reasoning;
        std::string finishReason;
        std::string streamError;
        domain::Usage usage;
        std::map<int, domain::ToolCall> toolCalls;
        bool sawEvent = false;
        bool sawDone = false;

        SseParser parser([&](const SseEvent& event) {
            if (event.data == "[DONE]") {
                sawDone = true;
                return;
            }
            std::string parseError;
            const core::Json root = core::Json::parse(event.data, &parseError);
            if (!parseError.empty() || !root.isObject()) return;
            sawEvent = true;

            if (const core::Json* err = root.find("error")) {
                std::string detail;
                if (err->isObject()) {
                    if (const auto* message = err->find("message");
                        message != nullptr && message->isString()) {
                        detail = message->string();
                    }
                }
                if (detail.empty()) detail = err->dump().substr(0, kMaxDebugSnippet);
                if (streamError.empty()) streamError = "stream error: " + detail;
                return;
            }

            if (const core::Json* choices = root.find("choices");
                choices != nullptr && choices->isArray() && !choices->array().empty()) {
                const core::Json& choice = choices->array().front();
                if (choice.isObject()) {
                    if (const core::Json* delta = choice.find("delta");
                        delta != nullptr && delta->isObject()) {
                        if (const core::Json* text = delta->find("content")) {
                            const std::string piece = extractText(text);
                            if (!piece.empty()) {
                                content += piece;
                                if (onDelta) onDelta(domain::StreamDelta{piece, {}});
                            }
                        }
                        const core::Json* think = delta->find("reasoning_content");
                        if (think == nullptr || !think->isString()) {
                            think = delta->find("reasoning");
                        }
                        if (think != nullptr && think->isString() && !think->string().empty()) {
                            reasoning += think->string();
                            if (onDelta) onDelta(domain::StreamDelta{{}, think->string()});
                        }
                        if (const core::Json* calls = delta->find("tool_calls");
                            calls != nullptr && calls->isArray()) {
                            for (size_t i = 0; i < calls->array().size(); ++i) {
                                const core::Json& raw = calls->array()[i];
                                if (!raw.isObject()) continue;
                                int index = static_cast<int>(i);
                                if (const auto* value = raw.find("index");
                                    value != nullptr && value->isNumber()) {
                                    index = static_cast<int>(value->integer());
                                }
                                domain::ToolCall& slot = toolCalls[index];
                                if (const auto* id = raw.find("id");
                                    id != nullptr && id->isString() && !id->string().empty()) {
                                    slot.id = id->string();
                                }
                                if (const auto* function = raw.find("function");
                                    function != nullptr && function->isObject()) {
                                    if (const auto* name = function->find("name");
                                        name != nullptr && name->isString() &&
                                        !name->string().empty() && slot.name.empty()) {
                                        slot.name = name->string();
                                    }
                                    if (const auto* args = function->find("arguments");
                                        args != nullptr && args->isString()) {
                                        slot.arguments =
                                            mergeToolArguments(slot.arguments, args->string());
                                    }
                                }
                            }
                        }
                    }
                    if (const core::Json* finish = choice.find("finish_reason");
                        finish != nullptr && finish->isString()) {
                        finishReason = finish->string();
                    }
                }
            }

            if (const core::Json* eventUsage = root.find("usage");
                eventUsage != nullptr && eventUsage->isObject()) {
                usage = parseUsage(*eventUsage);
            }
        });

        char buffer[8192];
        while (!sawDone && streamError.empty()) {
            std::string readError;
            const int read = stream->read(buffer, sizeof(buffer), &readError);
            if (read < 0) {
                error = readError.empty() ? "stream read failed" : readError;
                return false;
            }
            if (read == 0) break;
            std::string parseError;
            if (!parser.feed(buffer, static_cast<size_t>(read), &parseError)) {
                error = parseError;
                return false;
            }
        }
        if (streamError.empty() && !sawDone) {
            std::string parseError;
            if (!parser.finish(&parseError)) {
                error = parseError;
                return false;
            }
        }
        stream.reset();
        if (!streamError.empty()) {
            error = streamError;
            return false;
        }
        if (!sawEvent && content.empty() && reasoning.empty() && toolCalls.empty()) {
            error = "stream ended without any response data";
            return false;
        }
        if ((!content.empty() || !reasoning.empty() || !toolCalls.empty()) &&
            finishReason.empty() && !sawDone) {
            error = "stream ended before finish_reason";
            return false;
        }

        reply = {};
        reply.message.role = "assistant";
        reply.message.content = content;
        reply.message.reasoning = reasoning;
        for (auto& entry : toolCalls) {
            domain::ToolCall& call = entry.second;
            if (call.id.empty()) call.id = "call_" + std::to_string(entry.first);
            if (call.name.empty()) call.name = "unknown";
            if (call.arguments.empty()) call.arguments = "{}";
            reply.message.toolCalls.push_back(std::move(call));
        }
        reply.usage = usage;
        reply.finishReason = finishReason;
        return true;
    }
}

bool OpenAIChatClient::listModels(std::vector<std::string>& models, std::string& error) {
    error.clear();
    models.clear();
    if (modelsUrl().empty()) {
        error = "base URL is empty";
        return false;
    }
    int attempt = 0;
    for (;;) {
        if (cancelled()) { error = "cancelled"; return false; }
        HttpResponse response;
        std::string requestError;
        if (!transport_.send(buildModelsRequest(), response, requestError)) {
            if (attempt >= maxRetries_) {
                error = requestError;
                return false;
            }
            if (!retrySleep(delayFor("", attempt++), error)) return false;
            continue;
        }
        if (response.status < 200 || response.status >= 300) {
            error = httpError(response.status, response.body);
            if (statusRetryable(response.status) && attempt < maxRetries_) {
                if (!retrySleep(delayFor(response.retryAfter, attempt++), error)) return false;
                continue;
            }
            return false;
        }
        std::string parseError;
        const core::Json root = core::Json::parse(response.body, &parseError);
        if (!parseError.empty()) {
            error = "API returned invalid JSON: " + response.body.substr(0, kMaxDebugSnippet);
            return false;
        }

        const auto append = [&models](const core::Json& item) {
            if (item.isString()) {
                if (!item.string().empty()) models.push_back(item.string());
            } else if (item.isObject()) {
                if (const auto* id = item.find("id"); id != nullptr && id->isString() &&
                    !id->string().empty()) {
                    models.push_back(id->string());
                }
            }
        };

        if (root.isArray()) {
            for (const auto& item : root.array()) append(item);
            return true;
        }
        if (root.isObject()) {
            const core::Json* list = root.find("data");
            if (list == nullptr || !list->isArray()) list = root.find("models");
            if (list == nullptr || !list->isArray()) list = root.find("model_list");
            if (list == nullptr || !list->isArray()) list = root.find("items");
            if (list != nullptr && list->isArray()) {
                for (const auto& item : list->array()) append(item);
                return true;
            }
        }
        error = "Unexpected models response: " + response.body.substr(0, kMaxDebugSnippet);
        return false;
    }
}

}  // namespace api
