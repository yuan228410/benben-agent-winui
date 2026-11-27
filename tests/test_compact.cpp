#include <windows.h>

#include <iostream>
#include <string>
#include <vector>

#include "app/compact.hpp"

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at line " << __LINE__ << ": "           \
                      << #condition << "\n";                                   \
            return 1;                                                          \
        }                                                                      \
    } while (false)

class FakeTransport : public api::HttpTransport {
public:
    bool send(const api::HttpRequest&, api::HttpResponse&, std::string&) override {
        return false;
    }
    std::unique_ptr<api::HttpStream> open(const api::HttpRequest&, api::HttpResponse&,
                                          std::string&) override {
        return nullptr;
    }
    void cancel() override {}
};

class FakeClient : public api::ChatClient {
public:
    FakeClient() : api::ChatClient(sharedTransport(), domain::Connection{}) {}

    bool chat(const std::vector<domain::Message>& messages, bool,
              const domain::DeltaCallback&, domain::ChatReply& reply,
              std::string& error,
              const std::vector<domain::ToolSpec>&) override {
        lastRequest = messages;
        ++chatCalls;
        error.clear();
        reply = {};
        reply.message.role = "assistant";
        reply.message.content = "压缩后的摘要";
        reply.finishReason = "stop";
        return true;
    }
    bool listModels(std::vector<std::string>&, std::string&) override { return true; }

    std::vector<domain::Message> lastRequest;
    int chatCalls = 0;

private:
    static FakeTransport& sharedTransport() {
        static FakeTransport transport;
        return transport;
    }
};

domain::Message message(const std::string& role, const std::string& content) {
    domain::Message out;
    out.role = role;
    out.content = content;
    return out;
}

int testKeepTurns() {
    for (int turns = 1; turns <= 5; ++turns) {
        std::vector<domain::Message> messages;
        for (int index = 0; index < turns; ++index) {
            messages.push_back(message("user", "user-" + std::to_string(index)));
            messages.push_back(message("assistant", "answer-" + std::to_string(index)));
        }
        FakeClient client;
        app::CompactOptions options;
        options.keepTurns = 5;
        options.contextWindow = 128000;
        app::CompactResult result;
        std::string error;
        CHECK(!app::compactHistory(client, messages, options, "manual", result, error));
        CHECK(client.chatCalls == 0);
    }

    std::vector<domain::Message> messages;
    for (int index = 0; index < 6; ++index) {
        messages.push_back(message("user", "user-" + std::to_string(index)));
        messages.push_back(message("assistant", "answer-" + std::to_string(index)));
    }
    FakeClient client;
    app::CompactOptions options;
    options.keepTurns = 5;
    options.contextWindow = 128000;
    app::CompactResult result;
    std::string error;
    CHECK(app::compactHistory(client, messages, options, "manual", result, error));
    CHECK(client.chatCalls == 1);
    CHECK(result.beforeMessages == 12);
    CHECK(result.afterMessages == 11);
    CHECK(result.keptMessages == 10);
    CHECK(result.messages[1].role == "user");
    CHECK(result.messages[1].content == "user-1");
    return 0;
}

int testLongHistoryPacking() {
    std::vector<domain::Message> messages;
    messages.push_back(message("user", "initial-goal"));
    for (int index = 0; index < 60; ++index) {
        messages.push_back(message("assistant", std::string(1500, 'x')));
    }
    messages.push_back(message("assistant", "last-head-marker"));
    for (int index = 1; index < 6; ++index) {
        messages.push_back(message("user", "later-user-" + std::to_string(index)));
        messages.push_back(message("assistant", "later-answer-" + std::to_string(index)));
    }

    FakeClient client;
    app::CompactOptions options;
    options.keepTurns = 5;
    options.contextWindow = 8000;
    options.transcriptPath = "session-transcript.jsonl";
    app::CompactResult result;
    std::string error;
    CHECK(app::compactHistory(client, messages, options, "manual", result, error));
    CHECK(client.chatCalls == 1);
    CHECK(result.omittedMessages > 0);
    CHECK(!client.lastRequest.empty());
    const std::string& prompt = client.lastRequest.front().content;
    CHECK(prompt.find("last-head-marker") != std::string::npos);
    CHECK(prompt.find("session-transcript.jsonl") != std::string::npos);
    CHECK(prompt.find("未放入本次摘要输入") != std::string::npos);
    return 0;
}

int testPriorSummaryFull() {
    domain::Message prior;
    prior.role = "user";
    prior.content = std::string("[历史对话摘要]\n\n") + std::string(12000, 'p') +
                    "PRIOR_TAIL_MARKER";
    prior.compact = true;
    std::vector<domain::Message> messages = {
        prior,
        message("user", "question-one"),
        message("assistant", "answer-one"),
        message("user", "question-two"),
        message("assistant", "answer-two"),
    };

    FakeClient client;
    app::CompactOptions options;
    options.keepTurns = 1;
    options.contextWindow = 128000;
    app::CompactResult result;
    std::string error;
    CHECK(app::compactHistory(client, messages, options, "manual", result, error));
    CHECK(client.lastRequest.front().content.find("PRIOR_TAIL_MARKER") !=
          std::string::npos);
    return 0;
}

int testPruneOldToolResults() {
    std::vector<domain::Message> messages;
    for (int turn = 0; turn < 3; ++turn) {
        messages.push_back(message("user", "turn-" + std::to_string(turn)));
        messages.push_back(message("assistant", "answer-" + std::to_string(turn)));
        domain::Message tool;
        tool.role = "tool";
        tool.toolName = "run_command";
        tool.content = std::string(1000, 'z') + "-result-" + std::to_string(turn);
        messages.push_back(std::move(tool));
    }

    const app::ToolPruneResult pruned =
        app::pruneOldToolResults(messages, 2, 100);
    CHECK(pruned.clearedResults == 1);
    CHECK(pruned.clearedTokens > 0);
    CHECK(pruned.messages[2].content ==
          "[Old tool result content cleared; full output remains in the session transcript]");
    CHECK(pruned.messages[5].content.find("result-1") != std::string::npos);
    CHECK(pruned.messages[8].content.find("result-2") != std::string::npos);
    return 0;
}

int testCompact() {
    std::vector<domain::Message> messages = {
        message("user", "first question"),
        message("assistant", "first answer"),
        message("user", "second question"),
        message("assistant", "second answer"),
        message("user", "third question"),
        message("assistant", "third answer"),
    };

    FakeClient client;
    app::CompactResult result;
    std::string error;
    CHECK(app::compactHistory(client, messages, 1, "manual", result, error));
    CHECK(error.empty());
    CHECK(client.chatCalls == 1);
    CHECK(result.summary == "压缩后的摘要");
    CHECK(result.beforeMessages == 6);
    CHECK(result.afterMessages == 3);
    CHECK(result.keptMessages == 2);
    CHECK(result.messages.size() == 3);
    CHECK(result.messages[0].compact);
    CHECK(result.messages[0].content.find("[历史对话摘要]") == 0);
    CHECK(result.messages[0].compactInfo.trigger == "manual");
    CHECK(result.messages[0].compactInfo.beforeMessages == 6);
    CHECK(result.messages[0].compactInfo.afterMessages == 3);
    CHECK(result.messages[0].compactInfo.beforeTokens > 0);
    CHECK(result.messages[0].compactInfo.afterTokens > 0);
    CHECK(result.messages[1].content == "third question");
    CHECK(result.messages[2].content == "third answer");
    CHECK(result.beforeTokens > result.afterTokens);
    CHECK(!client.lastRequest.empty());
    const std::string& prompt = client.lastRequest.front().content;
    CHECK(prompt.find("## 用户目标与关键原话") != std::string::npos);
    CHECK(prompt.find("## 关键文件与代码") != std::string::npos);
    CHECK(prompt.find("## 当前状态") != std::string::npos);
    CHECK(prompt.find("## 下一步") != std::string::npos);
    CHECK(prompt.find("只输出摘要正文") != std::string::npos);

    domain::Message prior;
    prior.role = "user";
    prior.content = std::string("[历史对话摘要]\n\n") + "旧摘要内容";
    prior.compact = true;
    std::vector<domain::Message> withPrior = {
        prior,
        message("user", "问题一"),
        message("assistant", "回答一"),
        message("user", "问题二"),
        message("assistant", "回答二"),
    };
    app::CompactResult merged;
    CHECK(app::compactHistory(client, withPrior, 1, "manual", merged, error));
    CHECK(client.lastRequest.front().content.find("已有摘要：旧摘要内容") !=
          std::string::npos);

    app::CompactResult tooShort;
    CHECK(!app::compactHistory(client, {message("user", "only")}, 1, "manual",
                               tooShort, error));
    CHECK(!error.empty());
    return 0;
}

}  // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    if (testCompact() != 0) return 1;
    if (testKeepTurns() != 0) return 1;
    if (testLongHistoryPacking() != 0) return 1;
    if (testPriorSummaryFull() != 0) return 1;
    if (testPruneOldToolResults() != 0) return 1;
    std::cout << "compact tests passed\n";
    return 0;
}
