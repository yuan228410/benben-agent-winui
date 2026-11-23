#pragma once

#include <string>
#include <vector>

#include "api/chat_client.hpp"
#include "api/http.hpp"
#include "domain/chat.hpp"

namespace core {
class Json;
}

namespace api {

class OpenAIChatClient : public ChatClient {
public:
    OpenAIChatClient(HttpTransport& transport, domain::Connection connection);

    bool chat(const std::vector<domain::Message>& messages, bool stream,
              const domain::DeltaCallback& onDelta, domain::ChatReply& reply,
              std::string& error,
              const std::vector<domain::ToolSpec>& tools = {}) override;
    bool listModels(std::vector<std::string>& models, std::string& error) override;

private:
    bool chatNonStream(const std::vector<domain::Message>& messages,
                       const std::vector<domain::ToolSpec>& tools, domain::ChatReply& reply,
                       std::string& error);
    bool chatStream(const std::vector<domain::Message>& messages,
                    const std::vector<domain::ToolSpec>& tools,
                    const domain::DeltaCallback& onDelta, domain::ChatReply& reply,
                    std::string& error);

    HttpRequest buildChatRequest(const std::vector<domain::Message>& messages,
                                 const std::vector<domain::ToolSpec>& tools, bool stream,
                                 bool includeUsage) const;
    HttpRequest buildModelsRequest() const;
    std::string chatUrl() const;
    std::string modelsUrl() const;
    bool parseReply(const core::Json& root, domain::ChatReply& reply,
                    std::string& error) const;
};

}  // namespace api
