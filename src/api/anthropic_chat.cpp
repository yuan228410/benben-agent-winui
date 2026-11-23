#include "api/anthropic_chat.hpp"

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

core::Json textBlock(const std::string& text) {
    core::Json block = core::Json::makeObject();
    block.set("type", core::Json("text"));
    block.set("text", core::Json(text));
    return block;
}

void appendMessage(core::Json& converted, const char* role, core::Json blocks) {
    if (!blocks.isArray() || blocks.array().empty()) return;
    if (!converted.array().empty()) {
        core::Json& last = converted.array().back();
        const core::Json* lastRole = last.find("role");
        if (lastRole != nullptr && lastRole->isString() && lastRole->string() == role) {
            core::Json* content = last.find("content");
            if (content != nullptr && content->isArray()) {
                for (auto& block : blocks.array()) content->push(std::move(block));
                return;
            }
        }
    }
    core::Json entry = core::Json::makeObject();
    entry.set("role", core::Json(role));
    entry.set("content", std::move(blocks));
    converted.push(std::move(entry));
}

core::Json toolResultBlock(const domain::Message& message) {
    core::Json block = core::Json::makeObject();
    block.set("type", core::Json("tool_result"));
    block.set("tool_use_id", core::Json(message.toolCallId));
    block.set("content", core::Json(message.content));
    if (message.content.rfind("error:", 0) == 0) block.set("is_error", core::Json(true));
    return block;
}

std::pair<std::string, core::Json> convertMessages(
    const std::vector<domain::Message>& messages) {
    std::string system;
    core::Json converted = core::Json::makeArray();
    for (const auto& message : messages) {
        if (message.role == "system") {
            if (!message.content.empty()) {
                if (!system.empty()) system += "\n\n";
                system += message.content;
            }
            continue;
        }
        if (message.role == "user") {
            core::Json blocks = core::Json::makeArray();
            if (!message.content.empty()) blocks.push(textBlock(message.content));
            for (const auto& image : message.images) {
                const size_t comma = image.find(',');
                const size_t semi = image.find(";base64");
                if (comma == std::string::npos || semi == std::string::npos) continue;
                std::string media = image.substr(5, semi - 5);
                core::Json block = core::Json::makeObject();
                block.set("type", core::Json("image"));
                core::Json source = core::Json::makeObject();
                source.set("type", core::Json("base64"));
                source.set("media_type", core::Json(media));
                source.set("data", core::Json(image.substr(comma + 1)));
                block.set("source", std::move(source));
                blocks.push(std::move(block));
            }
            appendMessage(converted, "user", std::move(blocks));
            continue;
        }
        if (message.role == "assistant") {
            core::Json blocks = core::Json::makeArray();
            if (!message.reasoning.empty() && !message.reasoningSignature.empty()) {
                core::Json thinking = core::Json::makeObject();
                thinking.set("type", core::Json("thinking"));
                thinking.set("thinking", core::Json(message.reasoning));
                thinking.set("signature", core::Json(message.reasoningSignature));
                blocks.push(std::move(thinking));
            }
            if (!message.content.empty()) blocks.push(textBlock(message.content));
            int index = 0;
            for (const auto& call : message.toolCalls) {
                core::Json block = core::Json::makeObject();
                block.set("type", core::Json("tool_use"));
                block.set("id", core::Json(call.id.empty()
                                               ? "call_" + std::to_string(index)
                                               : call.id));
                block.set("name", core::Json(call.name.empty() ? "unknown" : call.name));
                std::string parseError;
                core::Json input = core::Json::parse(call.arguments, &parseError);
                if (!parseError.empty() || !input.isObject()) input = core::Json::makeObject();
                block.set("input", std::move(input));
                blocks.push(std::move(block));
                ++index;
            }
            appendMessage(converted, "assistant", std::move(blocks));
            continue;
        }
        if (message.role == "tool") {
            core::Json blocks = core::Json::makeArray();
            blocks.push(toolResultBlock(message));
            appendMessage(converted, "user", std::move(blocks));
        }
    }
    return {system, converted};
}

const char* stopReasonName(const std::string& value) {
    if (value == "tool_use") return "tool_calls";
    if (value == "max_tokens") return "length";
    if (value == "end_turn" || value == "stop_sequence" || value == "pause_turn" ||
        value == "refusal") {
        return "stop";
    }
    return nullptr;
}

bool finalizeReply(const core::Json& root, domain::ChatReply& reply, std::string& error) {
    const core::Json* content = root.find("content");
    if (content == nullptr) {
        error = "Unexpected Anthropic response: " +
                root.dump().substr(0, kMaxErrorSnippet);
        return false;
    }
    reply = {};
    reply.message.role = "assistant";

    const auto appendText = [](std::string& target, const std::string& text) {
        if (text.empty()) return;
        if (!target.empty()) target.push_back('\n');
        target += text;
    };

    if (content->isString()) {
        reply.message.content = content->string();
    } else if (content->isArray()) {
        for (const auto& block : content->array()) {
            if (!block.isObject()) continue;
            const core::Json* type = block.find("type");
            const std::string kind = type != nullptr && type->isString() ? type->string() : "";
            if (kind == "text") {
                const core::Json* text = block.find("text");
                if (text != nullptr && text->isString()) {
                    appendText(reply.message.content, text->string());
                }
            } else if (kind == "thinking") {
                const core::Json* thinking = block.find("thinking");
                if (thinking != nullptr && thinking->isString()) {
                    appendText(reply.message.reasoning, thinking->string());
                }
                if (const auto* signature = block.find("signature");
                    signature != nullptr && signature->isString()) {
                    reply.message.reasoningSignature = signature->string();
                }
            } else if (kind == "tool_use") {
                domain::ToolCall call;
                if (const auto* id = block.find("id"); id != nullptr && id->isString()) {
                    call.id = id->string();
                }
                if (const auto* name = block.find("name"); name != nullptr && name->isString()) {
                    call.name = name->string();
                }
                if (const auto* input = block.find("input")) {
                    call.arguments = input->isNull() ? "{}" : input->dump();
                }
                if (call.id.empty()) call.id = "call_" + std::to_string(reply.message.toolCalls.size());
                if (call.name.empty()) call.name = "unknown";
                if (call.arguments.empty()) call.arguments = "{}";
                reply.message.toolCalls.push_back(std::move(call));
            }
        }
    } else {
        error = "Unexpected Anthropic response: " +
                root.dump().substr(0, kMaxErrorSnippet);
        return false;
    }

    if (const core::Json* stop = root.find("stop_reason");
        stop != nullptr && stop->isString()) {
        const char* mapped = stopReasonName(stop->string());
        reply.finishReason = mapped != nullptr ? mapped : "stop";
    }
    if (reply.finishReason.empty()) {
        reply.finishReason = reply.message.toolCalls.empty() ? "stop" : "tool_calls";
    }

    if (const core::Json* usage = root.find("usage"); usage != nullptr && usage->isObject()) {
        int64_t input = 0;
        int64_t output = 0;
        int64_t cacheRead = 0;
        int64_t cacheCreate = 0;
        if (const auto* value = usage->find("input_tokens")) input = value->integer();
        if (const auto* value = usage->find("output_tokens")) output = value->integer();
        if (const auto* value = usage->find("cache_read_input_tokens")) {
            cacheRead = value->integer();
        }
        if (const auto* value = usage->find("cache_creation_input_tokens")) {
            cacheCreate = value->integer();
        }
        reply.usage.promptTokens = input + cacheRead + cacheCreate;
        reply.usage.completionTokens = output;
        reply.usage.totalTokens = reply.usage.promptTokens + output;
        reply.usage.cachedTokens = cacheRead;
    }
    return true;
}

}  // namespace

AnthropicChatClient::AnthropicChatClient(HttpTransport& transport,
                                         domain::Connection connection)
    : ChatClient(transport, std::move(connection)) {}

std::string AnthropicChatClient::v1Root() const {
    return v1RootFrom(connection_.baseUrl);
}

std::string AnthropicChatClient::messagesUrl() const {
    const std::string root = v1Root();
    return root.empty() ? std::string() : root + "/messages";
}

std::string AnthropicChatClient::modelsUrl() const {
    const std::string root = v1Root();
    return root.empty() ? std::string() : root + "/models";
}

HttpRequest AnthropicChatClient::buildChatRequest(
    const std::vector<domain::Message>& messages,
    const std::vector<domain::ToolSpec>& tools, bool stream) const {
    HttpRequest request;
    request.url = core::toWide(messagesUrl());
    request.method = "POST";
    request.headers.emplace_back("Content-Type", "application/json");
    request.headers.emplace_back("Accept", stream ? "text/event-stream" : "application/json");
    request.headers.emplace_back("anthropic-version", anthropicVersion_);
    if (!connection_.apiKey.empty()) {
        if (anthropicAuth_ == "bearer") {
            request.headers.emplace_back("Authorization", "Bearer " + connection_.apiKey);
        } else {
            request.headers.emplace_back("x-api-key", connection_.apiKey);
        }
    }

    const auto converted = convertMessages(messages);
    core::Json root = core::Json::makeObject();
    root.set("model", core::Json(connection_.model));
    int maxTokens = maxTokens_ > 0 ? maxTokens_ : 8192;
    if (!reasoning_.empty() && reasoning_.provider == "anthropic" &&
        reasoning_.level != "off") {
        int budget = 4096;
        if (reasoning_.level == "minimal") budget = 1024;
        if (reasoning_.level == "low") budget = 2048;
        if (reasoning_.level == "high") budget = 6144;
        if (reasoning_.level == "max") budget = 7168;
        budget = std::min(budget, maxTokens - 1024);
        if (budget >= 1024) {
            core::Json thinking = core::Json::makeObject();
            thinking.set("type", core::Json("enabled"));
            thinking.set("budget_tokens", core::Json(budget));
            root.set("thinking", std::move(thinking));
        }
    }
    root.set("max_tokens", core::Json(maxTokens));
    root.set("messages", converted.second);
    if (!converted.first.empty()) root.set("system", core::Json(converted.first));
    if (temperature_ >= 0.0) root.set("temperature", core::Json(temperature_));
    if (!tools.empty()) {
        core::Json encoded = core::Json::makeArray();
        for (const auto& tool : tools) {
            core::Json entry = core::Json::makeObject();
            entry.set("name", core::Json(tool.name));
            entry.set("description", core::Json(tool.description));
            entry.set("input_schema", tool.parameters);
            encoded.push(std::move(entry));
        }
        root.set("tools", std::move(encoded));
        core::Json choice = core::Json::makeObject();
        choice.set("type", core::Json("auto"));
        root.set("tool_choice", std::move(choice));
    }
    if (stream) root.set("stream", core::Json(true));

    request.body = root.dump();
    request.idleTimeoutMs = stream ? streamIdleSeconds_ * 1000 : timeoutSeconds_ * 1000;
    request.timeoutMs = timeoutSeconds_ * 1000;
    request.streamTotalTimeoutMs = stream ? streamTotalTimeoutSeconds_ * 1000 : 0;
    return request;
}

HttpRequest AnthropicChatClient::buildModelsRequest() const {
    HttpRequest request;
    request.url = core::toWide(modelsUrl());
    request.method = "GET";
    request.headers.emplace_back("Accept", "application/json");
    request.headers.emplace_back("anthropic-version", anthropicVersion_);
    if (!connection_.apiKey.empty()) {
        if (anthropicAuth_ == "bearer") {
            request.headers.emplace_back("Authorization", "Bearer " + connection_.apiKey);
        } else {
            request.headers.emplace_back("x-api-key", connection_.apiKey);
        }
    }
    request.idleTimeoutMs = std::min(timeoutSeconds_, 30) * 1000;
    request.timeoutMs = request.idleTimeoutMs;
    return request;
}

bool AnthropicChatClient::chat(const std::vector<domain::Message>& messages, bool stream,
                               const domain::DeltaCallback& onDelta, domain::ChatReply& reply,
                               std::string& error,
                               const std::vector<domain::ToolSpec>& tools) {
    error.clear();
    if (messagesUrl().empty()) {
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

bool AnthropicChatClient::chatNonStream(const std::vector<domain::Message>& messages,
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

bool AnthropicChatClient::chatStream(const std::vector<domain::Message>& messages,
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

        std::map<int, core::Json> blocks;
        std::map<int, std::string> partialJson;
        std::map<int, std::string> partialText;
        std::map<int, std::string> partialThinking;
        std::map<int, std::string> partialSignature;
        const auto flushBlock = [&](int slot) {
            const auto block = blocks.find(slot);
            if (block == blocks.end()) return;
            if (const auto text = partialText.find(slot); text != partialText.end()) {
                block->second.set("text", core::Json(text->second));
                partialText.erase(text);
            }
            if (const auto thinking = partialThinking.find(slot);
                thinking != partialThinking.end()) {
                block->second.set("thinking", core::Json(thinking->second));
                partialThinking.erase(thinking);
            }
            if (const auto signature = partialSignature.find(slot);
                signature != partialSignature.end()) {
                block->second.set("signature", core::Json(signature->second));
                partialSignature.erase(signature);
            }
            if (const auto json = partialJson.find(slot); json != partialJson.end()) {
                if (!json->second.empty()) {
                    std::string parseError;
                    core::Json input = core::Json::parse(json->second, &parseError);
                    if (!parseError.empty()) {
                        input = core::Json::makeObject();
                        input.set("_raw", core::Json(json->second));
                    }
                    block->second.set("input", std::move(input));
                }
                partialJson.erase(json);
            }
        };
        int64_t inputTokens = 0;
        int64_t outputTokens = 0;
        int64_t cacheRead = 0;
        int64_t cacheCreate = 0;
        std::string stopReason;
        std::string streamError;
        bool sawEvent = false;
        bool sawStop = false;

        SseParser parser([&](const SseEvent& event) {
            if (event.data.empty() || event.data == "[DONE]") return;
            std::string parseError;
            const core::Json root = core::Json::parse(event.data, &parseError);
            if (!parseError.empty() || !root.isObject()) return;
            sawEvent = true;

            const core::Json* type = root.find("type");
            if (type == nullptr || !type->isString()) return;
            const std::string kind = type->string();
            if (kind == "error") {
                if (streamError.empty()) {
                    std::string detail;
                    if (const auto* err = root.find("error"); err != nullptr) {
                        if (err->isObject()) {
                            if (const auto* message = err->find("message");
                                message != nullptr && message->isString()) {
                                detail = message->string();
                            }
                        }
                        if (detail.empty()) detail = err->dump().substr(0, kMaxDebugSnippet);
                    }
                    streamError = "stream error: " + detail;
                }
                return;
            }
            if (kind == "message_start") {
                if (const auto* message = root.find("message");
                    message != nullptr && message->isObject()) {
                    if (const auto* usage = message->find("usage");
                        usage != nullptr && usage->isObject()) {
                        if (const auto* v = usage->find("input_tokens")) {
                            inputTokens = v->integer();
                        }
                        if (const auto* v = usage->find("cache_read_input_tokens")) {
                            cacheRead = v->integer();
                        }
                        if (const auto* v = usage->find("cache_creation_input_tokens")) {
                            cacheCreate = v->integer();
                        }
                    }
                }
                return;
            }
            if (kind == "content_block_start") {
                const auto* index = root.find("index");
                const auto* block = root.find("content_block");
                if (index != nullptr && index->isNumber() && block != nullptr &&
                    block->isObject()) {
                    const int slot = static_cast<int>(index->integer());
                    blocks[slot] = *block;
                    const std::string blockType =
                        block->find("type") != nullptr ? block->find("type")->string() : "";
                    if (blockType == "tool_use") {
                        partialJson[slot].clear();
                        blocks[slot].set("input", core::Json::makeObject());
                    } else if (blockType == "text") {
                        if (const auto* text = block->find("text");
                            text != nullptr && text->isString()) {
                            partialText[slot] = text->string();
                            if (!text->string().empty() && onDelta) {
                                onDelta(domain::StreamDelta{text->string(), {}});
                            }
                        }
                    } else if (blockType == "thinking") {
                        if (const auto* thinking = block->find("thinking");
                            thinking != nullptr && thinking->isString()) {
                            partialThinking[slot] = thinking->string();
                            if (!thinking->string().empty() && onDelta) {
                                onDelta(domain::StreamDelta{{}, thinking->string()});
                            }
                        }
                        if (const auto* signature = block->find("signature");
                            signature != nullptr && signature->isString()) {
                            partialSignature[slot] = signature->string();
                        }
                    }
                }
                return;
            }
            if (kind == "content_block_delta") {
                const auto* index = root.find("index");
                const auto* delta = root.find("delta");
                if (index == nullptr || !index->isNumber() || delta == nullptr ||
                    !delta->isObject()) {
                    return;
                }
                const int slot = static_cast<int>(index->integer());
                if (blocks.find(slot) == blocks.end()) {
                    core::Json fallback = core::Json::makeObject();
                    fallback.set("type", core::Json("text"));
                    fallback.set("text", core::Json(""));
                    blocks[slot] = std::move(fallback);
                }
                const auto* deltaType = delta->find("type");
                const std::string type =
                    deltaType != nullptr && deltaType->isString() ? deltaType->string() : "";
                if (type == "text_delta") {
                    if (const auto* text = delta->find("text");
                        text != nullptr && text->isString() && !text->string().empty()) {
                        partialText[slot] += text->string();
                        if (onDelta) onDelta(domain::StreamDelta{text->string(), {}});
                    }
                } else if (type == "thinking_delta") {
                    if (const auto* thinking = delta->find("thinking");
                        thinking != nullptr && thinking->isString() &&
                        !thinking->string().empty()) {
                        partialThinking[slot] += thinking->string();
                        if (onDelta) onDelta(domain::StreamDelta{{}, thinking->string()});
                    }
                } else if (type == "signature_delta") {
                    if (const auto* signature = delta->find("signature");
                        signature != nullptr && signature->isString()) {
                        partialSignature[slot] += signature->string();
                    }
                } else if (type == "input_json_delta") {
                    if (const auto* fragment = delta->find("partial_json");
                        fragment != nullptr && fragment->isString()) {
                        partialJson[slot] += fragment->string();
                    }
                }
                return;
            }
            if (kind == "content_block_stop") {
                if (const auto* index = root.find("index");
                    index != nullptr && index->isNumber()) {
                    flushBlock(static_cast<int>(index->integer()));
                }
                return;
            }
            if (kind == "message_delta") {
                if (const auto* delta = root.find("delta");
                    delta != nullptr && delta->isObject()) {
                    if (const auto* reason = delta->find("stop_reason");
                        reason != nullptr && reason->isString()) {
                        stopReason = reason->string();
                    }
                }
                if (const auto* usage = root.find("usage");
                    usage != nullptr && usage->isObject()) {
                    if (const auto* v = usage->find("output_tokens")) {
                        outputTokens = v->integer();
                    }
                    if (const auto* v = usage->find("input_tokens")) {
                        inputTokens = v->integer();
                    }
                    if (const auto* v = usage->find("cache_read_input_tokens")) {
                        cacheRead = v->integer();
                    }
                    if (const auto* v = usage->find("cache_creation_input_tokens")) {
                        cacheCreate = v->integer();
                    }
                }
                return;
            }
            if (kind == "message_stop") sawStop = true;
        });

        char buffer[8192];
        while (streamError.empty() && !sawStop) {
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
        if (streamError.empty() && !sawStop) {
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
        if (!sawEvent && blocks.empty()) {
            error = "stream ended without an Anthropic message";
            return false;
        }
        if (!blocks.empty() && !sawStop && stopReason.empty()) {
            error = "stream ended before message_stop";
            return false;
        }

        for (const auto& entry : blocks) flushBlock(static_cast<int>(entry.first));
        core::Json content = core::Json::makeArray();
        for (auto& entry : blocks) content.push(std::move(entry.second));
        core::Json root = core::Json::makeObject();
        root.set("content", std::move(content));
        if (!stopReason.empty()) root.set("stop_reason", core::Json(stopReason));
        core::Json usage = core::Json::makeObject();
        usage.set("input_tokens", core::Json(inputTokens));
        usage.set("output_tokens", core::Json(outputTokens));
        usage.set("cache_read_input_tokens", core::Json(cacheRead));
        usage.set("cache_creation_input_tokens", core::Json(cacheCreate));
        root.set("usage", std::move(usage));
        return finalizeReply(root, reply, error);
    }
}

bool AnthropicChatClient::listModels(std::vector<std::string>& models, std::string& error) {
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
