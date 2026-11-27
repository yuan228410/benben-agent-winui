#include "app/compact.hpp"

#include <algorithm>
#include <cctype>
#include <limits>

#include "domain/model.hpp"

namespace app {
namespace {

constexpr size_t kMessageChars = 6000;
constexpr size_t kToolChars = 1200;
constexpr size_t kArgsChars = 600;
constexpr size_t kReasoningChars = 1200;
constexpr int64_t kFallbackContextWindow = 32000;
constexpr int64_t kMinimumSummaryInputTokens = 2048;
constexpr int64_t kSummaryPromptReserveTokens = 256;

constexpr char kClearedToolResult[] =
    "[Old tool result content cleared; full output remains in the session transcript]";

std::string lowerAscii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return value;
}

std::string truncateUtf8(const std::string& text, size_t limit) {
    if (text.size() <= limit) return text;
    size_t end = limit;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u) --end;
    return text.substr(0, end) + "...";
}

bool isToolError(const domain::Message& message) {
    const std::string lower = lowerAscii(message.content.substr(0, 32));
    return lower.rfind("error:", 0) == 0 || lower.rfind("failed:", 0) == 0 ||
           lower.rfind("exception:", 0) == 0;
}

bool keepToolResult(const domain::Message& message) {
    if (message.role != "tool" || message.content.empty()) return true;
    if (message.content.rfind("[Old tool result content cleared", 0) == 0) return true;
    if (message.toolName == "skill" || message.toolName == "load_skill") return true;
    return isToolError(message);
}

std::string summaryText(const domain::Message& message) {
    if (message.compact) {
        if (message.content.empty()) return {};
        std::string content = message.content;
        if (content.rfind(domain::kCompactSummaryPrefix, 0) == 0) {
            content.erase(0, sizeof(domain::kCompactSummaryPrefix) - 1);
        }
        return "已有摘要：" + content;
    }
    if (message.role == "user") {
        std::string out;
        if (!message.content.empty()) out = "用户：" + truncateUtf8(message.content, kMessageChars);
        if (!message.images.empty()) {
            if (!out.empty()) out.push_back('\n');
            out += "[附件: " + std::to_string(message.images.size()) + " 张图片]";
        }
        return out;
    }
    if (message.role == "tool") {
        if (message.content.empty()) return {};
        std::string out = "工具结果";
        if (!message.toolName.empty()) out += "(" + message.toolName + ")";
        out += "：" + truncateUtf8(message.content, kToolChars);
        return out;
    }
    if (message.role == "assistant") {
        std::string out;
        if (!message.content.empty()) {
            out = "助手：" + truncateUtf8(message.content, kMessageChars);
        }
        if (!message.reasoning.empty()) {
            if (!out.empty()) out.push_back('\n');
            out += "助手思考：" + truncateUtf8(message.reasoning, kReasoningChars);
        }
        for (const auto& call : message.toolCalls) {
            if (!out.empty()) out.push_back('\n');
            out += "[调用工具 " + call.name + "] " +
                   truncateUtf8(call.arguments.empty() ? "{}" : call.arguments, kArgsChars);
        }
        return out;
    }
    return {};
}

int64_t resolveContextWindow(api::ChatClient& client, const CompactOptions& options) {
    if (options.contextWindow > 0) return options.contextWindow;
    if (client.connection().contextWindow > 0) return client.connection().contextWindow;
    const domain::ModelInfo info =
        domain::ModelRegistry::instance().resolve(client.connection().model);
    return info.contextWindow;
}

int64_t resolveSummaryOutputTokens(const CompactOptions& options) {
    return std::clamp<int64_t>(options.summaryMaxOutputTokens, 512, 8192);
}

int64_t resolveSummaryInputTokens(api::ChatClient& client, const CompactOptions& options) {
    const int64_t contextWindow = resolveContextWindow(client, options);
    if (contextWindow <= 0) return kFallbackContextWindow;
    const int64_t outputTokens = resolveSummaryOutputTokens(options);
    return std::max<int64_t>(kMinimumSummaryInputTokens,
                             contextWindow - outputTokens - 1024);
}

std::string buildSummaryPrompt(const std::string& conversation, int omittedMessages,
                               const std::string& transcriptPath) {
    std::string prompt =
        "你是 AI agent 会话的上下文压缩器。你的任务不是回答用户，而是为下一个"
        "接手的模型写一份可继续工作的交接摘要。\n\n"
        "只输出摘要正文，不要开场白、解释或建议。\n\n"
        "要求：\n"
        "- 忠实：不编造未发生的事；不确定的内容标注“未确认”。\n"
        "- 具体：保留文件/目录/URL、命令、配置项、函数名、错误原文和退出码。\n"
        "- 完整：保留所有用户消息中明确提出的目标、批准、拒绝和限制。\n"
        "- 安全：禁改项、凭据处理规则、审批约束必须原样保留。\n"
        "- 简洁：删除重复的工具日志和寒暄，保留会影响后续决策的信息。\n"
        "- 可执行：下一步必须写成可以直接继续执行的动作。\n"
        "- 使用中文 Markdown 小标题和短条目；代码、路径、命令保持原样。\n"
        "- 如果对话开头已有“已有摘要”，先保留其中仍有效的目标、约束、待办，"
        "再合并新内容。\n"
        "- 如果输入中提示有历史被省略，不要猜测省略内容；明确说明需要读取完整 "
        "transcript 才能确认。\n\n"
        "按以下结构输出，没有内容的章节可以省略：\n\n"
        "## 用户目标与关键原话\n"
        "- 用户最初及后续明确要求，尽量保留关键原话和不能违反的约束。\n\n"
        "## 已完成\n"
        "- 已完成的操作、关键决策及原因。\n\n"
        "## 关键文件与代码\n"
        "- 文件路径：作用 / 关键改动 / 重要函数或行号。\n\n"
        "## 命令与结果\n"
        "- 执行过的关键命令、退出码、重要输出。\n\n"
        "## 错误与修复\n"
        "- 错误原文、原因、失败过的方案、最终修复。\n\n"
        "## 当前状态\n"
        "- 当前代码/任务状态，最近一次验证结果。\n\n"
        "## 待办\n"
        "- 未完成事项，按优先级排列。\n\n"
        "## 下一步\n"
        "1. 下一个模型应立即执行的动作。\n\n"
        "## 重要上下文\n"
        "- 用户偏好、环境、主机、禁改项、未确认项。\n";
    if (!transcriptPath.empty()) {
        prompt += "\n完整历史 transcript：";
        prompt += transcriptPath;
        prompt += "\n";
    }
    prompt += "\n待压缩对话：\n";
    if (omittedMessages > 0) {
        prompt += "[提示：较早的 " + std::to_string(omittedMessages) +
                  " 条消息未放入本次摘要输入，完整内容保留在会话 transcript 中。]\n";
    }
    prompt += conversation;
    return prompt;
}

int findSplitIndex(const std::vector<domain::Message>& messages,
                   const CompactOptions& options, int64_t inputBudget) {
    if (options.keepTurns <= 0) return -1;
    std::vector<int> userIndices;
    for (int index = 0; index < static_cast<int>(messages.size()); ++index) {
        const auto& message = messages[static_cast<size_t>(index)];
        if (message.role == "user" && !message.compact) userIndices.push_back(index);
    }
    if (userIndices.empty()) return -1;

    int start = static_cast<int>(userIndices.size()) - options.keepTurns;
    if (start < 0) start = 0;
    int split = userIndices[static_cast<size_t>(start)];
    if (split <= 0) return split;

    int64_t tailBudget = options.preserveRecentTokens;
    if (tailBudget <= 0) {
        tailBudget = std::min<int64_t>(15000, std::max<int64_t>(2000, inputBudget / 4));
    }
    while (start + 1 < static_cast<int>(userIndices.size())) {
        const std::vector<domain::Message> tail(
            messages.begin() + split, messages.end());
        if (domain::estimateMessages(tail) <= tailBudget) break;
        ++start;
        split = userIndices[static_cast<size_t>(start)];
    }
    return split;
}

struct HeadItem {
    int index = 0;
    std::string role;
    std::string text;
    int64_t tokens = 0;
    bool required = false;
};

}  // namespace

ToolPruneResult pruneOldToolResults(const std::vector<domain::Message>& messages,
                                    int keepRecentUserTurns,
                                    int64_t maxToolResultTokens) {
    ToolPruneResult result;
    result.messages = messages;
    if (maxToolResultTokens <= 0 || keepRecentUserTurns <= 0) return result;

    std::vector<int> userIndices;
    for (int index = 0; index < static_cast<int>(messages.size()); ++index) {
        const auto& message = messages[static_cast<size_t>(index)];
        if (message.role == "user" && !message.compact) userIndices.push_back(index);
    }
    if (static_cast<int>(userIndices.size()) <= keepRecentUserTurns) return result;
    const int cutoff =
        userIndices[static_cast<size_t>(userIndices.size() - keepRecentUserTurns)];
    if (cutoff <= 0) return result;

    struct Candidate {
        size_t index = 0;
        int64_t tokens = 0;
    };
    std::vector<Candidate> candidates;
    int64_t total = 0;
    for (size_t index = 0; index < static_cast<size_t>(cutoff); ++index) {
        const auto& message = messages[index];
        if (keepToolResult(message)) continue;
        const int64_t tokens = domain::estimateMessageTokens(message);
        candidates.push_back({index, tokens});
        total += tokens;
    }
    if (total <= maxToolResultTokens) return result;

    int64_t remaining = total;
    for (const auto& candidate : candidates) {
        if (remaining <= maxToolResultTokens) break;
        auto& message = result.messages[candidate.index];
        const int64_t before = domain::estimateMessageTokens(message);
        message.content = kClearedToolResult;
        const int64_t after = domain::estimateMessageTokens(message);
        remaining -= std::max<int64_t>(0, before - after);
        result.clearedTokens += std::max<int64_t>(0, before - after);
        ++result.clearedResults;
    }
    return result;
}

bool compactHistory(api::ChatClient& client,
                    const std::vector<domain::Message>& messages,
                    const CompactOptions& options, const std::string& trigger,
                    CompactResult& result, std::string& error) {
    error.clear();
    result = {};
    if (messages.empty()) {
        error = "没有可压缩的历史";
        return false;
    }

    const int64_t inputBudget = resolveSummaryInputTokens(client, options);
    const int split = findSplitIndex(messages, options, inputBudget);
    if (split <= 0 || split >= static_cast<int>(messages.size())) {
        error = "历史太短，无需压缩";
        return false;
    }

    bool firstUserSeen = false;
    std::vector<HeadItem> items;
    items.reserve(static_cast<size_t>(split));
    for (int index = 0; index < split; ++index) {
        const auto& message = messages[static_cast<size_t>(index)];
        std::string text = summaryText(message);
        if (text.empty()) continue;
        HeadItem item;
        item.index = index;
        item.role = message.role;
        item.tokens = domain::estimateTextTokens(text);
        const bool firstUser = message.role == "user" && !message.compact && !firstUserSeen;
        if (firstUser) firstUserSeen = true;
        item.required = message.compact || firstUser;
        item.text = std::move(text);
        items.push_back(std::move(item));
    }
    if (items.empty()) {
        error = "历史中没有可总结的文本";
        return false;
    }

    const int64_t promptOverhead =
        domain::estimateTextTokens(buildSummaryPrompt({}, 0, options.transcriptPath));
    const int64_t conversationBudget = std::max<int64_t>(
        1024, inputBudget - promptOverhead - kSummaryPromptReserveTokens);

    int64_t totalTokens = 0;
    for (const auto& item : items) totalTokens += item.tokens;

    std::vector<bool> include(items.size(), true);
    int omittedMessages = 0;
    int omittedToolResults = 0;
    if (totalTokens > conversationBudget) {
        std::fill(include.begin(), include.end(), false);
        int64_t selectedTokens = 0;
        for (size_t index = 0; index < items.size(); ++index) {
            if (!items[index].required) continue;
            include[index] = true;
            selectedTokens += items[index].tokens;
        }
        for (size_t index = items.size(); index > 0; --index) {
            const size_t itemIndex = index - 1;
            if (include[itemIndex]) continue;
            if (selectedTokens + items[itemIndex].tokens > conversationBudget) continue;
            include[itemIndex] = true;
            selectedTokens += items[itemIndex].tokens;
        }
        for (size_t index = 0; index < items.size(); ++index) {
            if (include[index]) continue;
            ++omittedMessages;
            if (items[index].role == "tool") ++omittedToolResults;
        }
    }

    std::string conversation;
    for (size_t index = 0; index < items.size(); ++index) {
        if (!include[index]) continue;
        if (!conversation.empty()) conversation += "\n\n";
        conversation += items[index].text;
    }
    if (conversation.empty()) {
        error = "历史中没有可总结的文本";
        return false;
    }

    const std::string prompt =
        buildSummaryPrompt(conversation, omittedMessages, options.transcriptPath);
    if (domain::estimateTextTokens(prompt) > inputBudget) {
        error = "压缩输入超过模型上下文，请缩短历史或使用更大的模型";
        return false;
    }

    const int summaryMaxOutput = static_cast<int>(resolveSummaryOutputTokens(options));
    client.setMaxTokens(summaryMaxOutput);
    domain::Message request;
    request.role = "user";
    request.content = prompt;
    domain::ChatReply reply;
    const bool ok = client.chat({request}, false, {}, reply, error);
    client.setMaxTokens(0);
    if (!ok) return false;
    if (reply.message.content.empty()) {
        error = "摘要模型返回了空内容";
        return false;
    }

    std::string summaryContent = reply.message.content;
    if (omittedMessages > 0) {
        summaryContent += "\n\n[注意：本次摘要输入省略了 " +
                          std::to_string(omittedMessages) +
                          " 条较早消息；完整历史保留在会话 transcript 中。]";
    }

    domain::Message summaryMessage;
    summaryMessage.role = "user";
    summaryMessage.content = domain::kCompactSummaryPrefix + summaryContent;
    summaryMessage.compact = true;
    summaryMessage.compactInfo.beforeMessages = static_cast<int>(messages.size());
    summaryMessage.compactInfo.afterMessages =
        static_cast<int>(messages.size()) - split + 1;
    summaryMessage.compactInfo.keptMessages =
        static_cast<int>(messages.size()) - split;
    summaryMessage.compactInfo.beforeTokens = domain::estimateMessages(messages);
    summaryMessage.compactInfo.trigger = trigger;

    result.summary = summaryContent;
    result.omittedMessages = omittedMessages;
    result.omittedToolResults = omittedToolResults;
    result.messages.push_back(std::move(summaryMessage));
    for (int index = split; index < static_cast<int>(messages.size()); ++index) {
        result.messages.push_back(messages[static_cast<size_t>(index)]);
    }
    result.messages.front().compactInfo.afterTokens =
        domain::estimateMessages(result.messages);
    result.beforeMessages = static_cast<int>(messages.size());
    result.afterMessages = static_cast<int>(result.messages.size());
    result.keptMessages = static_cast<int>(messages.size()) - split;
    result.beforeTokens = domain::estimateMessages(messages);
    result.afterTokens = domain::estimateMessages(result.messages);
    return true;
}

bool compactHistory(api::ChatClient& client,
                    const std::vector<domain::Message>& messages, int keep,
                    const std::string& trigger, CompactResult& result,
                    std::string& error) {
    CompactOptions options;
    options.keepTurns = keep;
    return compactHistory(client, messages, options, trigger, result, error);
}

}  // namespace app
