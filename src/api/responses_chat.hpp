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

class ResponsesChatClient : public ChatClient {
public:
    ResponsesChatClient(HttpTransport& transport, domain::Connection connection);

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
                                 const std::vector<domain::ToolSpec>& tools, bool stream) const;
    HttpRequest buildModelsRequest() const;
    std::string v1Root() const;
    std::string responsesUrl() const;
    std::string modelsUrl() const;
};

}  // namespace api
