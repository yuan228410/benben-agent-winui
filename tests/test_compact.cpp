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
        error.clear();
        reply = {};
        reply.message.role = "assistant";
        reply.message.content = "压缩后的摘要";
        reply.finishReason = "stop";
        return true;
    }
    bool listModels(std::vector<std::string>&, std::string&) override { return true; }

    std::vector<domain::Message> lastRequest;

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
    std::cout << "compact tests passed\n";
    return 0;
}
