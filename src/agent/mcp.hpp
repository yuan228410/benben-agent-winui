#pragma once

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "api/http.hpp"
#include "core/json.hpp"

namespace agent {

struct McpToolInfo {
    std::string name;
    std::string description;
    core::Json inputSchema;
};

struct McpServerStatus {
    std::string name;
    std::string transport = "stdio";
    std::string url;
    std::string command;
    bool enabled = false;
    bool connected = false;
    int toolCount = 0;
    std::string error;
    std::vector<std::string> tools;
    std::vector<McpToolInfo> toolInfos;
};

class McpClient {
public:
    explicit McpClient(api::HttpTransportFactory* transportFactory = nullptr);
    ~McpClient();
    McpClient(const McpClient&) = delete;
    McpClient& operator=(const McpClient&) = delete;

    bool start(const std::string& command, const std::vector<std::string>& args,
               std::string& error,
               const std::vector<std::pair<std::string, std::string>>& environment = {},
               const std::string& workingDirectory = {});
    bool startHttp(const std::string& url,
                   const std::vector<std::pair<std::string, std::string>>& headers,
                   bool legacySse, std::string& error);
    bool listTools(std::vector<core::Json>& tools, std::string& error);
    bool call(const std::string& tool, const core::Json& arguments, std::string& result,
              std::string& error,
              const std::atomic<bool>* cancelled = nullptr);

private:
    bool request(const std::string& method, const core::Json& params,
                 core::Json& result, std::string& error,
                 const std::atomic<bool>* cancelled = nullptr);
    bool writeLine(const std::string& line, std::string& error);
    bool readLine(std::string& line, std::string& error,
                  const std::atomic<bool>* cancelled = nullptr);

    bool initializeHttp(std::string& error);
    bool sendNotification(const std::string& method, const core::Json& params,
                          std::string& error);
    bool httpRequest(const std::string& method, const core::Json& params,
                     core::Json& result, std::string& error,
                     const std::atomic<bool>* cancelled = nullptr);
    bool postJson(const core::Json& payload, api::HttpResponse* response,
                  std::string& error);
    void sseLoop(api::HttpStream* stream);
    void closeHttp();

    void* process_ = nullptr;
    void* stdin_ = nullptr;
    void* stdout_ = nullptr;
    void* stderr_ = nullptr;
    std::atomic<bool> stderrRunning_{false};
    std::thread stderrThread_;
    std::mutex mutex_;
    std::string readBuffer_;
    int nextId_ = 1;

    api::HttpTransportFactory* transportFactory_ = nullptr;
    std::unique_ptr<api::HttpTransport> httpGet_;
    std::unique_ptr<api::HttpTransport> httpPost_;
    std::unique_ptr<api::HttpStream> sseStream_;
    std::string httpUrl_;
    std::string postUrl_;
    std::vector<std::pair<std::string, std::string>> httpHeaders_;
    std::string sessionId_;
    bool legacySse_ = false;
    std::atomic<bool> sseRunning_{false};
    std::thread sseThread_;
    std::mutex responseMutex_;
    std::condition_variable responseCv_;
    std::unordered_map<int, core::Json> responses_;
};

class McpManager {
public:
    static McpManager& instance();
    void setTransportFactory(api::HttpTransportFactory* factory);
    std::vector<std::string> load(const std::wstring& path);
    void shutdown();

    std::vector<McpServerStatus> statuses() const;
    size_t connectedCount() const;
    size_t toolCount() const;

private:
    McpManager() = default;
    api::HttpTransportFactory* transportFactory_ = nullptr;
    std::vector<std::shared_ptr<McpClient>> clients_;
    std::mutex loadMutex_;
    mutable std::mutex statusMutex_;
    std::vector<McpServerStatus> statuses_;
};

}  // namespace agent
