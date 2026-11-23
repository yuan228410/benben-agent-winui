#include "app/compact.hpp"

#include <algorithm>

#include "domain/model.hpp"

namespace app {
namespace {

constexpr size_t kCompactMaxChars = 48000;
constexpr size_t kMessageChars = 4000;
constexpr size_t kToolChars = 800;
constexpr size_t kArgsChars = 400;

std::string truncateUtf8(const std::string& text, size_t limit) {
    if (text.size() <= limit) return text;
    size_t end = limit;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u) --end;
    return text.substr(0, end) + "...";
}

std::string summaryText(const domain::Message& message) {
    if (message.compact) {
        if (message.content.empty()) return {};
        std::string content = message.content;
        if (content.rfind(domain::kCompactSummaryPrefix, 0) == 0) {
            content.erase(0, sizeof(domain::kCompactSummaryPrefix) - 1);
        }
        return "已有摘要：" + truncateUtf8(content, kMessageChars);
    }
    if (message.role == "user") {
        if (message.content.empty()) return {};
        return "用户：" + truncateUtf8(message.content, kMessageChars);
    }
    if (message.role == "tool") {
        if (message.content.empty()) return {};
        return "工具结果：" + truncateUtf8(message.content, kToolChars);
    }
    if (message.role == "assistant") {
        std::string out;
        if (!message.content.empty()) {
            out = "助手：" + truncateUtf8(message.content, kMessageChars);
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

int splitIndex(const std::vector<domain::Message>& messages, int keep) {
    if (keep <= 0) return static_cast<int>(messages.size());
    int seen = 0;
    for (int index = static_cast<int>(messages.size()) - 1; index > 0; --index) {
        if (messages[static_cast<size_t>(index)].role == "user" &&
            !messages[static_cast<size_t>(index)].compact) {
            ++seen;
            if (seen >= keep) return index;
        }
    }
    return 1;
}

}  // namespace

bool compactHistory(api::ChatClient& client,
                    const std::vector<domain::Message>& messages, int keep,
                    const std::string& trigger, CompactResult& result,
                    std::string& error) {
    error.clear();
    result = {};
    if (messages.empty()) {
        error = "没有可压缩的历史";
        return false;
    }
    const int split = splitIndex(messages, keep);
    if (split <= 0 || split >= static_cast<int>(messages.size())) {
        error = "历史太短，无需压缩";
        return false;
    }

    std::string conversation;
    for (int index = 0; index < split; ++index) {
        const std::string text = summaryText(messages[static_cast<size_t>(index)]);
        if (text.empty()) continue;
        if (!conversation.empty()) conversation.push_back('\n');
        conversation += text;
        if (conversation.size() >= kCompactMaxChars) break;
    }
    if (conversation.empty()) {
        error = "历史中没有可总结的文本";
        return false;
    }
    conversation = truncateUtf8(conversation, kCompactMaxChars);

    const std::string prompt =
        "你是 AI agent 会话的上下文压缩器。你的任务不是回答用户，而是为下一个"
        "接手的模型写一份可继续工作的交接摘要。\n\n"
        "只输出摘要正文，不要开场白、解释或建议。\n\n"
        "要求：\n"
        "- 忠实：不编造未发生的事；不确定的内容标注“未确认”。\n"
        "- 具体：保留文件/目录/URL、命令、配置项、函数名、错误原文和退出码。\n"
        "- 简洁：删除重复的工具日志和寒暄，保留会影响后续决策的信息。\n"
        "- 可执行：下一步必须写成可以直接继续执行的动作。\n"
        "- 使用中文 Markdown 小标题和短条目；代码、路径、命令保持原样。\n"
        "- 如果对话开头已有“已有摘要”，先保留其中仍有效的目标、约束、待办，"
        "再合并新内容。\n\n"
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
        "- 用户偏好、环境、主机、禁改项、未确认项。\n\n"
        "待压缩对话：\n" +
        conversation;

    domain::Message request;
    request.role = "user";
    request.content = prompt;
    domain::ChatReply reply;
    if (!client.chat({request}, false, {}, reply, error)) return false;
    if (reply.message.content.empty()) {
        error = "摘要模型返回了空内容";
        return false;
    }

    domain::Message summaryMessage;
    summaryMessage.role = "user";
    summaryMessage.content = domain::kCompactSummaryPrefix + reply.message.content;
    summaryMessage.compact = true;
    summaryMessage.compactInfo.beforeMessages = static_cast<int>(messages.size());
    summaryMessage.compactInfo.afterMessages =
        static_cast<int>(messages.size()) - split + 1;
    summaryMessage.compactInfo.keptMessages =
        static_cast<int>(messages.size()) - split;
    summaryMessage.compactInfo.beforeTokens = domain::estimateMessages(messages);
    summaryMessage.compactInfo.trigger = trigger;

    result.summary = reply.message.content;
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

}  // namespace app
