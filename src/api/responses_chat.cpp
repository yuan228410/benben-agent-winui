#include "api/responses_chat.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <map>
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
using detail::endsWith;
using detail::v1RootFrom;
using detail::statusRetryable;
using detail::statusNoStream;
using detail::delayFor;
using detail::sleepMs;
using detail::httpError;
using detail::readStream;

std::pair<std::string, core::Json> convertInput(
    const std::vector<domain::Message>& messages) {
    std::string instructions;
    core::Json input = core::Json::makeArray();
    for (const auto& message : messages) {
        if (message.role == "system") {
            if (!message.content.empty()) {
                if (!instructions.empty()) instructions += "\n\n";
                instructions += message.content;
            }
            continue;
        }
        if (message.role == "user") {
            if (message.content.empty() && message.images.empty()) continue;
            core::Json item = core::Json::makeObject();
            item.set("role", core::Json("user"));
            if (message.images.empty()) {
                item.set("content", core::Json(message.content));
            } else {
                core::Json content = core::Json::makeArray();
                if (!message.content.empty()) {
                    core::Json text = core::Json::makeObject();
                    text.set("type", core::Json("input_text"));
                    text.set("text", core::Json(message.content));
                    content.push(std::move(text));
                }
                for (const auto& image : message.images) {
                    core::Json part = core::Json::makeObject();
                    part.set("type", core::Json("input_image"));
                    part.set("image_url", core::Json(image));
                    content.push(std::move(part));
                }
                item.set("content", std::move(content));
            }
            input.push(std::move(item));
            continue;
        }
        if (message.role == "assistant") {
            if (!message.content.empty()) {
                core::Json item = core::Json::makeObject();
                item.set("role", core::Json("assistant"));
                item.set("content", core::Json(message.content));
                input.push(std::move(item));
            }
            int index = 0;
            for (const auto& call : message.toolCalls) {
                core::Json item = core::Json::makeObject();
                item.set("type", core::Json("function_call"));
                item.set("call_id", core::Json(call.id.empty()
                                                   ? "call_" + std::to_string(index)
                                                   : call.id));
                item.set("name", core::Json(call.name.empty() ? "unknown" : call.name));
                item.set("arguments", core::Json(call.arguments.empty() ? "{}" : call.arguments));
                input.push(std::move(item));
                ++index;
            }
            continue;
        }
        if (message.role == "tool") {
            core::Json item = core::Json::makeObject();
            item.set("type", core::Json("function_call_output"));
            item.set("call_id", core::Json(message.toolCallId));
            item.set("output", core::Json(message.content));
            input.push(std::move(item));
        }
    }
    return {instructions, input};
}

bool finalizeReply(const core::Json& root, domain::ChatReply& reply, std::string& error) {
    const core::Json* output = root.find("output");
    if (output == nullptr || (!output->isArray() && !output->isString())) {
        if (const auto* text = root.find("output_text");
            text != nullptr && text->isString()) {
            reply = {};
            reply.message.role = "assistant";
            reply.message.content = text->string();
            reply.finishReason = "stop";
            return true;
        }
        error = "Unexpected Responses response: " + root.dump().substr(0, kMaxErrorSnippet);
        return false;
    }

    reply = {};
    reply.message.role = "assistant";

    const auto appendText = [](std::string& target, const std::string& text) {
        if (text.empty()) return;
        if (!target.empty()) target.push_back('\n');
        target += text;
    };

    const auto consumeItem = [&](const core::Json& item) {
        if (!item.isObject()) return;
        const core::Json* type = item.find("type");
        const std::string kind = type != nullptr && type->isString() ? type->string() : "";
        if (kind == "message") {
            if (const auto* content = item.find("content");
                content != nullptr && content->isArray()) {
                for (const auto& block : content->array()) {
                    if (!block.isObject()) continue;
                    const auto* blockType = block.find("type");
                    const std::string blockKind =
                        blockType != nullptr && blockType->isString() ? blockType->string() : "";
                    if (blockKind == "output_text") {
                        if (const auto* text = block.find("text");
                            text != nullptr && text->isString()) {
                            appendText(reply.message.content, text->string());
                        }
                    } else if (blockKind == "refusal") {
                        if (const auto* refusal = block.find("refusal");
                            refusal != nullptr && refusal->isString()) {
                            appendText(reply.message.content, refusal->string());
                        }
                    }
                }
            }
        } else if (kind == "function_call") {
            domain::ToolCall call;
            if (const auto* id = item.find("call_id"); id != nullptr && id->isString()) {
                call.id = id->string();
            }
            if (call.id.empty()) {
                if (const auto* id = item.find("id"); id != nullptr && id->isString()) {
                    call.id = id->string();
                }
            }
            if (const auto* name = item.find("name"); name != nullptr && name->isString()) {
                call.name = name->string();
            }
            if (const auto* args = item.find("arguments")) {
                call.arguments = args->isString() ? args->string() : args->dump();
            }
            if (call.id.empty()) {
                call.id = "call_" + std::to_string(reply.message.toolCalls.size());
            }
            if (call.name.empty()) call.name = "unknown";
            if (call.arguments.empty()) call.arguments = "{}";
            reply.message.toolCalls.push_back(std::move(call));
        } else if (kind == "reasoning") {
            if (const auto* content = item.find("content");
                content != nullptr && content->isArray()) {
                for (const auto& block : content->array()) {
                    if (!block.isObject()) continue;
                    const auto* blockType = block.find("type");
                    if (blockType != nullptr && blockType->isString() &&
                        blockType->string() == "reasoning_text") {
                        if (const auto* text = block.find("text");
                            text != nullptr && text->isString()) {
                            appendText(reply.message.reasoning, text->string());
                        }
                    }
                }
            } else if (const auto* summary = item.find("summary");
                       summary != nullptr && summary->isArray()) {
                for (const auto& block : summary->array()) {
                    if (!block.isObject()) continue;
                    if (const auto* text = block.find("text");
                        text != nullptr && text->isString()) {
                        appendText(reply.message.reasoning, text->string());
                    }
                }
            }
        }
    };

    if (output->isString()) {
        reply.message.content = output->string();
    } else {
        for (const auto& item : output->array()) consumeItem(item);
    }

    bool incompleteMax = false;
    if (const auto* incomplete = root.find("incomplete_details");
        incomplete != nullptr && incomplete->isObject()) {
        if (const auto* reason = incomplete->find("reason");
            reason != nullptr && reason->isString()) {
            incompleteMax = reason->string() == "max_output_tokens";
        }
    }
    if (incompleteMax) {
        reply.finishReason = "length";
    } else if (!reply.message.toolCalls.empty()) {
        reply.finishReason = "tool_calls";
    } else {
        reply.finishReason = "stop";
    }

    if (const core::Json* usage = root.find("usage"); usage != nullptr && usage->isObject()) {
        if (const auto* value = usage->find("input_tokens")) {
            reply.usage.promptTokens = value->integer();
        }
        if (const auto* value = usage->find("output_tokens")) {
            reply.usage.completionTokens = value->integer();
        }
        if (const auto* value = usage->find("total_tokens")) {
            reply.usage.totalTokens = value->integer();
        }
        if (reply.usage.totalTokens == 0) {
            reply.usage.totalTokens =
                reply.usage.promptTokens + reply.usage.completionTokens;
        }
        if (const auto* details = usage->find("input_tokens_details");
            details != nullptr && details->isObject()) {
            if (const auto* cached = details->find("cached_tokens")) {
                reply.usage.cachedTokens = cached->integer();
            }
        }
    }
    return true;
}

}  // namespace

ResponsesChatClient::ResponsesChatClient(HttpTransport& transport,
                                         domain::Connection connection)
    : ChatClient(transport, std::move(connection)) {}

std::string ResponsesChatClient::v1Root() const {
    return v1RootFrom(connection_.baseUrl);
}

std::string ResponsesChatClient::responsesUrl() const {
    const std::string root = v1Root();
    return root.empty() ? std::string() : root + "/responses";
}

std::string ResponsesChatClient::modelsUrl() const {
    const std::string root = v1Root();
    return root.empty() ? std::string() : root + "/models";
}

HttpRequest ResponsesChatClient::buildChatRequest(
    const std::vector<domain::Message>& messages,
    const std::vector<domain::ToolSpec>& tools, bool stream) const {
    HttpRequest request;
    request.url = core::toWide(responsesUrl());
    request.method = "POST";
    request.headers.emplace_back("Content-Type", "application/json");
    request.headers.emplace_back("Accept", stream ? "text/event-stream" : "application/json");
    if (!connection_.apiKey.empty()) {
        request.headers.emplace_back("Authorization", "Bearer " + connection_.apiKey);
    }

    const auto converted = convertInput(messages);
    core::Json root = core::Json::makeObject();
    root.set("model", core::Json(connection_.model));
    root.set("input", converted.second);
    root.set("max_output_tokens", core::Json(maxTokens_ > 0 ? maxTokens_ : 8192));
    root.set("store", core::Json(false));
    if (!converted.first.empty()) root.set("instructions", core::Json(converted.first));
    if (temperature_ >= 0.0) root.set("temperature", core::Json(temperature_));
    if (!tools.empty()) {
        core::Json encoded = core::Json::makeArray();
        for (const auto& tool : tools) {
            core::Json entry = core::Json::makeObject();
            entry.set("type", core::Json("function"));
            entry.set("name", core::Json(tool.name));
            entry.set("description", core::Json(tool.description));
            entry.set("parameters", tool.parameters);
            encoded.push(std::move(entry));
        }
        root.set("tools", std::move(encoded));
        root.set("tool_choice", core::Json("auto"));
    }
    if (!reasoning_.empty() && reasoning_.provider == "openai" &&
        reasoning_.level != "off") {
        std::string effort = "medium";
        if (reasoning_.level == "minimal" || reasoning_.level == "low") effort = "low";
        if (reasoning_.level == "high" || reasoning_.level == "max") effort = "high";
        core::Json reasoning = core::Json::makeObject();
        reasoning.set("effort", core::Json(effort));
        root.set("reasoning", std::move(reasoning));
    }
    if (stream) root.set("stream", core::Json(true));

    request.body = root.dump();
    request.idleTimeoutMs = stream ? streamIdleSeconds_ * 1000 : timeoutSeconds_ * 1000;
    request.timeoutMs = timeoutSeconds_ * 1000;
    request.streamTotalTimeoutMs = stream ? streamTotalTimeoutSeconds_ * 1000 : 0;
    return request;
}

HttpRequest ResponsesChatClient::buildModelsRequest() const {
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

bool ResponsesChatClient::chat(const std::vector<domain::Message>& messages, bool stream,
                               const domain::DeltaCallback& onDelta, domain::ChatReply& reply,
                               std::string& error,
                               const std::vector<domain::ToolSpec>& tools) {
    error.clear();
    if (responsesUrl().empty()) {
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

bool ResponsesChatClient::chatNonStream(const std::vector<domain::Message>& messages,
                                        const std::vector<domain::ToolSpec>& tools,
                                        domain::ChatReply& reply, std::string& error) {
    int attempt = 0;
    for (;;) {
        if (cancelled()) { error = "cancelled"; return false; }
        HttpResponse response;
        std::string requestError;
        if (!transport_.send(buildChatRequest(messages, tools, false), response,
                             requestError)) {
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
                error = "API returned invalid JSON: " +
                        response.body.substr(0, kMaxDebugSnippet);
                return false;
            }
            return finalizeReply(root, reply, error);
        }
        error = httpError(response.status, response.body);
        if (statusRetryable(response.status) && attempt < maxRetries_) {
            if (!retrySleep(delayFor(response.retryAfter, attempt++), error)) return false;
            continue;
        }
        return false;
    }
}

bool ResponsesChatClient::chatStream(const std::vector<domain::Message>& messages,
                                     const std::vector<domain::ToolSpec>& tools,
                                     const domain::DeltaCallback& onDelta,
                                     domain::ChatReply& reply, std::string& error) {
    int attempt = 0;
    for (;;) {
        if (cancelled()) { error = "cancelled"; return false; }
        HttpResponse meta;
        std::string requestError;
        auto stream = transport_.open(buildChatRequest(messages, tools, true), meta,
                                      requestError);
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
                error = "API returned invalid JSON: " +
                        body.substr(0, kMaxDebugSnippet);
                return false;
            }
            return finalizeReply(root, reply, error);
        }

        std::string text;
        std::string reasoning;
        core::Json items = core::Json::makeArray();
        std::map<int, core::Json> itemSlots;
        std::string finalBody;
        std::string streamError;
        bool sawEvent = false;
        bool sawFinal = false;

        SseParser parser([&](const SseEvent& event) {
            if (event.data.empty() || event.data == "[DONE]") return;
            std::string parseError;
            const core::Json root = core::Json::parse(event.data, &parseError);
            if (!parseError.empty() || !root.isObject()) return;
            sawEvent = true;
            const core::Json* type = root.find("type");
            if (type == nullptr || !type->isString()) return;
            const std::string kind = type->string();
            if (kind == "response.completed" || kind == "response.done" ||
                kind == "response.incomplete") {
                if (const auto* response = root.find("response");
                    response != nullptr && response->isObject()) {
                    finalBody = response->dump();
                }
                sawFinal = true;
                return;
            }
            if (kind == "response.failed" || kind == "error") {
                std::string detail;
                if (const auto* response = root.find("response");
                    response != nullptr && response->isObject()) {
                    if (const auto* error = response->find("error");
                        error != nullptr && error->isObject()) {
                        if (const auto* message = error->find("message");
                            message != nullptr && message->isString()) {
                            detail = message->string();
                        }
                    }
                }
                if (detail.empty()) {
                    if (const auto* error = root.find("error"); error != nullptr) {
                        if (error->isObject()) {
                            if (const auto* message = error->find("message");
                                message != nullptr && message->isString()) {
                                detail = message->string();
                            }
                        }
                        if (detail.empty()) detail = error->dump().substr(0, kMaxDebugSnippet);
                    }
                }
                if (streamError.empty()) streamError = "stream error: " + detail;
                return;
            }
            if (kind == "response.output_item.added" || kind == "response.output_item.done") {
                const auto* index = root.find("output_index");
                const auto* item = root.find("item");
                if (index != nullptr && index->isNumber() && item != nullptr &&
                    item->isObject()) {
                    const auto* itemType = item->find("type");
                    if (itemType != nullptr && itemType->isString() &&
                        itemType->string() == "function_call") {
                        itemSlots[static_cast<int>(index->integer())] = *item;
                    }
                }
                return;
            }
            if (kind == "response.function_call_arguments.delta") {
                const auto* index = root.find("output_index");
                const auto* delta = root.find("delta");
                if (index == nullptr || !index->isNumber() || delta == nullptr ||
                    !delta->isString()) {
                    return;
                }
                const int slot = static_cast<int>(index->integer());
                core::Json& item = itemSlots[slot];
                if (!item.isObject()) {
                    item = core::Json::makeObject();
                    item.set("type", core::Json("function_call"));
                    if (const auto* id = root.find("item_id");
                        id != nullptr && id->isString()) {
                        item.set("call_id", core::Json(id->string()));
                    }
                    item.set("name", core::Json(""));
                    item.set("arguments", core::Json(""));
                }
                std::string args;
                if (const auto* old = item.find("arguments");
                    old != nullptr && old->isString()) {
                    args = old->string();
                }
                args += delta->string();
                item.set("arguments", core::Json(args));
                return;
            }
            if (kind == "response.function_call_arguments.done") {
                const auto* index = root.find("output_index");
                const auto* args = root.find("arguments");
                if (index != nullptr && index->isNumber() && args != nullptr &&
                    args->isString()) {
                    core::Json& item = itemSlots[static_cast<int>(index->integer())];
                    if (!item.isObject()) {
                        item = core::Json::makeObject();
                        item.set("type", core::Json("function_call"));
                    }
                    item.set("arguments", core::Json(args->string()));
                }
                return;
            }
            if (kind == "response.output_text.delta") {
                if (const auto* delta = root.find("delta");
                    delta != nullptr && delta->isString() && !delta->string().empty()) {
                    text += delta->string();
                    if (onDelta) onDelta(domain::StreamDelta{delta->string(), {}});
                }
                return;
            }
            if (kind == "response.reasoning_text.delta" ||
                kind == "response.reasoning_summary_text.delta") {
                if (const auto* delta = root.find("delta");
                    delta != nullptr && delta->isString() && !delta->string().empty()) {
                    reasoning += delta->string();
                    if (onDelta) onDelta(domain::StreamDelta{{}, delta->string()});
                }
            }
        });

        char buffer[8192];
        while (streamError.empty() && !sawFinal) {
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
        if (streamError.empty() && !sawFinal) {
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
        if (finalBody.empty() && !sawEvent && text.empty() && itemSlots.empty()) {
            error = "stream ended without a Responses payload";
            return false;
        }

        core::Json root = core::Json::makeObject();
        if (!finalBody.empty()) {
            std::string parseError;
            root = core::Json::parse(finalBody, &parseError);
            if (!parseError.empty() || !root.isObject()) {
                error = "API returned invalid JSON: " +
                        finalBody.substr(0, kMaxDebugSnippet);
                return false;
            }
        } else {
            core::Json output = core::Json::makeArray();
            if (!text.empty() || reasoning.empty()) {
                if (!text.empty()) {
                    core::Json message = core::Json::makeObject();
                    message.set("type", core::Json("message"));
                    core::Json content = core::Json::makeArray();
                    core::Json block = core::Json::makeObject();
                    block.set("type", core::Json("output_text"));
                    block.set("text", core::Json(text));
                    content.push(std::move(block));
                    message.set("content", std::move(content));
                    output.push(std::move(message));
                }
            }
            for (auto& entry : itemSlots) output.push(std::move(entry.second));
            if (!reasoning.empty()) {
                core::Json item = core::Json::makeObject();
                item.set("type", core::Json("reasoning"));
                core::Json content = core::Json::makeArray();
                core::Json block = core::Json::makeObject();
                block.set("type", core::Json("reasoning_text"));
                block.set("text", core::Json(reasoning));
                content.push(std::move(block));
                item.set("content", std::move(content));
                output.push(std::move(item));
            }
            root.set("output", std::move(output));
        }
        return finalizeReply(root, reply, error);
    }
}

bool ResponsesChatClient::listModels(std::vector<std::string>& models, std::string& error) {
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
            error = "API returned invalid JSON: " +
                    response.body.substr(0, kMaxDebugSnippet);
            return false;
        }
        if (root.isArray()) {
            for (const auto& item : root.array()) {
                if (!item.isObject()) continue;
                if (const auto* id = item.find("id"); id != nullptr && id->isString()) {
                    models.push_back(id->string());
                }
            }
            return true;
        }
        const core::Json* list = root.find("data");
        if (list == nullptr) list = root.find("models");
        if (list != nullptr && list->isArray()) {
            for (const auto& item : list->array()) {
                if (!item.isObject()) continue;
                if (const auto* id = item.find("id"); id != nullptr && id->isString()) {
                    models.push_back(id->string());
                }
            }
            return true;
        }
        error = "Unexpected models response: " +
                response.body.substr(0, kMaxDebugSnippet);
        return false;
    }
}

}  // namespace api
