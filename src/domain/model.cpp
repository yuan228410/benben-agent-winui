#include "domain/model.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

#include "core/strings.hpp"
#include "core/json.hpp"
#include "core/path.hpp"
#include "core/utf8.hpp"

namespace domain {
namespace {

bool contains(const std::string& value, const char* needle) {
    return value.find(needle) != std::string::npos;
}

bool patternMatch(const std::string& pattern, const std::string& value) {
    const size_t star = pattern.find('*');
    if (star == std::string::npos) return pattern == value;
    const std::string prefix = pattern.substr(0, star);
    const std::string suffix = pattern.substr(star + 1);
    return value.size() >= prefix.size() + suffix.size() &&
           value.compare(0, prefix.size(), prefix) == 0 &&
           value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

ModelInfo makeInfo(const std::string& key, const std::string& name, int64_t context,
                   int64_t maxOutput, std::vector<std::string> providers,
                   const std::string& source) {
    ModelInfo info;
    info.key = key;
    info.name = name;
    info.contextWindow = context;
    info.maxOutputTokens = maxOutput;
    info.supportsReasoning = true;
    info.reasoningProviders = std::move(providers);
    info.source = source;
    return info;
}

ModelInfo withVision(ModelInfo info) {
    info.supportsVision = true;
    return info;
}

ModelInfo defaultInfo(const std::string& key) {
    if (contains(key, "claude") || contains(key, "anthropic")) {
        return withVision(
            makeInfo(key, "Claude", 200000, 8192, {"anthropic"}, "default"));
    }
    if (contains(key, "deepseek")) {
        const bool reasoner = contains(key, "reasoner");
        ModelInfo info = makeInfo(key, "DeepSeek", 128000,
                                  reasoner ? 65536 : 8192, {"deepseek"},
                                  "default");
        if (contains(key, "v4") || contains(key, "flash") ||
            contains(key, "vl") || contains(key, "vision")) {
            info.supportsVision = true;
        }
        return info;
    }
    if (contains(key, "minimax")) {
        return makeInfo(key, "MiniMax", 256000, 8192, {"minimax"}, "default");
    }
    if (contains(key, "kimi") || contains(key, "moonshot")) {
        return makeInfo(key, "Kimi", 256000, 8192, {"kimi"}, "default");
    }
    if (contains(key, "gpt-4.1")) {
        return withVision(
            makeInfo(key, "GPT-4.1", 1047576, 32768, {"openai"}, "default"));
    }
    if (contains(key, "gpt-4o") || contains(key, "gpt-4")) {
        return withVision(makeInfo(key, "GPT-4", 128000, 16384, {"openai"},
                                   "default"));
    }
    if (contains(key, "o1") || contains(key, "o3") || contains(key, "o4")) {
        return makeInfo(key, "OpenAI Reasoning", 200000, 100000, {"openai"}, "default");
    }
    if (contains(key, "gemini")) {
        return withVision(makeInfo(key, "Gemini", 1048576, 8192, {}, "default"));
    }
    if (contains(key, "qwen")) {
        ModelInfo info = makeInfo(key, "Qwen", 131072, 8192, {}, "default");
        if (contains(key, "vl") || contains(key, "vision")) {
            info.supportsVision = true;
        }
        return info;
    }
    if (contains(key, "glm")) {
        ModelInfo info = makeInfo(key, "GLM", 131072, 8192, {}, "default");
        if (contains(key, "v") || contains(key, "vision")) {
            info.supportsVision = true;
        }
        return info;
    }
    return makeInfo(key, key.empty() ? "fallback" : key, 256000, 8192, {}, "fallback");
}

int64_t readInt(const core::Json& object, const char* key, int64_t fallback) {
    if (const auto* value = object.find(key); value != nullptr && value->isNumber()) {
        return value->integer(fallback);
    }
    return fallback;
}

std::string readString(const core::Json& object, const char* key,
                       const std::string& fallback) {
    if (const auto* value = object.find(key); value != nullptr && value->isString()) {
        return value->string();
    }
    return fallback;
}

ModelInfo parseModel(const core::Json& raw, const std::string& key, const ModelInfo& fallback) {
    ModelInfo info = defaultInfo(key);
    if (raw.isObject()) {
        info.key = key;
        info.name = readString(raw, "name", info.name);
        info.contextWindow = readInt(raw, "context_window", info.contextWindow);
        info.maxOutputTokens = readInt(raw, "max_output_tokens", info.maxOutputTokens);
        if (const auto* reasoning = raw.find("supports_reasoning");
            reasoning != nullptr && reasoning->isBool()) {
            info.supportsReasoning = reasoning->boolean(true);
        }
        if (const auto* vision = raw.find("supports_vision");
            vision != nullptr && vision->isBool()) {
            info.supportsVision = vision->boolean(false);
        }
        if (const auto* providers = raw.find("reasoning_providers");
            providers != nullptr && providers->isArray()) {
            info.reasoningProviders.clear();
            for (const auto& item : providers->array()) {
                if (item.isString() && !item.string().empty()) {
                    info.reasoningProviders.push_back(core::lowerAscii(item.string()));
                }
            }
        }
        info.source = "models.json";
    } else {
        info = fallback;
    }
    if (info.contextWindow <= 0) info.contextWindow = fallback.contextWindow;
    if (info.maxOutputTokens <= 0) info.maxOutputTokens = fallback.maxOutputTokens;
    return info;
}

}  // namespace

ModelRegistry::ModelRegistry() {
    fallback_ = makeInfo("fallback", "fallback", 256000, 8192, {}, "fallback");
    loadLocked();
}

ModelRegistry& ModelRegistry::instance() {
    static ModelRegistry registry;
    return registry;
}

void ModelRegistry::setProviderModels(std::vector<ModelOverride> models) {
    std::lock_guard<std::mutex> lock(mutex_);
    providerModels_ = std::move(models);
}

void ModelRegistry::reload() {
    std::lock_guard<std::mutex> lock(mutex_);
    loadLocked();
}

void ModelRegistry::loadLocked() {
    fallback_ = makeInfo("fallback", "fallback", 256000, 8192, {}, "fallback");
    fileModels_.clear();
    applyFileModels();
}

void ModelRegistry::applyFileModels() {
    const std::wstring path = core::joinPath(core::appDataDir(), L"models.json");
    std::ifstream input(std::filesystem::path(path), std::ios::binary);
    if (!input) return;
    std::ostringstream buffer;
    buffer << input.rdbuf();
    std::string error;
    const core::Json root = core::Json::parse(buffer.str(), &error);
    if (!error.empty() || !root.isObject()) return;

    if (const auto* rawFallback = root.find("fallback");
        rawFallback != nullptr && rawFallback->isObject()) {
        fallback_ = parseModel(*rawFallback, "fallback", fallback_);
        fallback_.source = "models.json";
    }
    if (const auto* models = root.find("models");
        models != nullptr && models->isObject()) {
        for (const auto& entry : models->object()) {
            const std::string key = core::lowerAscii(entry.first);
            if (key.empty()) continue;
            fileModels_.emplace_back(key, parseModel(entry.second, key, fallback_));
        }
    }
}

ModelInfo ModelRegistry::resolve(const std::string& model) const {
    const std::string key = core::lowerAscii(model);
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& entry : fileModels_) {
        if (patternMatch(entry.first, key)) return entry.second;
    }
    for (const auto& entry : fileModels_) {
        if (entry.first == key) return entry.second;
    }
    if (key.empty()) return fallback_;
    ModelInfo info = defaultInfo(key);
    if (info.source == "fallback") info = fallback_;
    for (const auto& overrideModel : providerModels_) {
        if (!patternMatch(core::lowerAscii(overrideModel.key), key)) continue;
        if (!overrideModel.name.empty()) info.name = overrideModel.name;
        if (overrideModel.contextWindow > 0) {
            info.contextWindow = overrideModel.contextWindow;
        }
        if (overrideModel.maxOutputTokens > 0) {
            info.maxOutputTokens = overrideModel.maxOutputTokens;
        }
        if (overrideModel.supportsReasoning >= 0) {
            info.supportsReasoning = overrideModel.supportsReasoning != 0;
        }
        if (overrideModel.supportsVision >= 0) {
            info.supportsVision = overrideModel.supportsVision != 0;
        }
        info.source = "provider";
        break;
    }
    return info;
}

int64_t estimateTextTokens(std::string_view text) {
    int64_t wide = 0;
    int64_t count = 0;
    size_t index = 0;
    while (index < text.size()) {
        unsigned char lead = static_cast<unsigned char>(text[index]);
        uint32_t codepoint = lead;
        size_t length = 1;
        if ((lead & 0x80u) == 0) {
            length = 1;
        } else if ((lead & 0xE0u) == 0xC0u) {
            length = 2;
            codepoint = lead & 0x1Fu;
        } else if ((lead & 0xF0u) == 0xE0u) {
            length = 3;
            codepoint = lead & 0x0Fu;
        } else if ((lead & 0xF8u) == 0xF0u) {
            length = 4;
            codepoint = lead & 0x07u;
        } else {
            length = 1;
        }
        if (index + length > text.size()) length = text.size() - index;
        for (size_t i = 1; i < length; ++i) {
            codepoint = (codepoint << 6) |
                        (static_cast<unsigned char>(text[index + i]) & 0x3Fu);
        }
        index += length;
        ++count;
        if ((codepoint >= 0x2E80 && codepoint <= 0xA4CF) ||
            (codepoint >= 0xAC00 && codepoint <= 0xD7AF) ||
            (codepoint >= 0xF900 && codepoint <= 0xFAFF) ||
            (codepoint >= 0xFE30 && codepoint <= 0xFE4F) ||
            (codepoint >= 0xFF00 && codepoint <= 0xFFEF)) {
            ++wide;
        }
    }
    const int64_t tokens = wide + (count - wide) / 4;
    return std::max<int64_t>(1, tokens);
}

int64_t estimateMessageTokens(const Message& message) {
    std::string body = message.content;
    if (!message.reasoning.empty()) {
        body += "\n";
        body += message.reasoning;
    }
    for (const auto& call : message.toolCalls) {
        body += "\n";
        body += call.arguments;
    }
    return 4 + estimateTextTokens(body);
}

int64_t estimateMessages(const std::vector<Message>& messages,
                         const std::vector<ToolSpec>& tools) {
    int64_t total = 0;
    for (const auto& message : messages) total += estimateMessageTokens(message);
    for (const auto& tool : tools) {
        total += estimateTextTokens(tool.name) + estimateTextTokens(tool.description);
        total += estimateTextTokens(tool.parameters.dump());
    }
    return total;
}

ContextUsage contextUsage(const std::vector<Message>& messages, const ModelInfo& info,
                          int64_t realPromptTokens, int64_t estimatedPromptTokens) {
    ContextUsage usage;
    usage.tokens = estimateMessages(messages);
    if (realPromptTokens > 0 && estimatedPromptTokens >= 0) {
        usage.tokens = std::max<int64_t>(0, realPromptTokens + usage.tokens -
                                                estimatedPromptTokens);
    }
    usage.window = std::max<int64_t>(1, info.contextWindow);
    usage.percent = static_cast<int>(
        std::min<int64_t>(100, usage.tokens * 100 / usage.window));
    usage.remaining = std::max<int64_t>(0, usage.window - usage.tokens);
    return usage;
}

std::string defaultReasoningProvider(const std::string& apiFormat, const ModelInfo& info) {
    if (apiFormat == "anthropic-messages") return "anthropic";
    if (apiFormat == "openai-responses") return "openai";
    if (!info.reasoningProviders.empty()) return info.reasoningProviders.front();
    if (contains(core::lowerAscii(info.key), "deepseek")) return "deepseek";
    if (contains(core::lowerAscii(info.key), "kimi")) return "kimi";
    if (contains(core::lowerAscii(info.key), "minimax")) return "minimax";
    if (contains(core::lowerAscii(info.key), "gpt") || contains(core::lowerAscii(info.key), "o1") ||
        contains(core::lowerAscii(info.key), "o3") || contains(core::lowerAscii(info.key), "o4")) {
        return "openai";
    }
    return {};
}

}  // namespace domain
