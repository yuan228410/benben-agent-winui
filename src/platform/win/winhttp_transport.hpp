#pragma once

#include <windows.h>
#include <winhttp.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "api/http.hpp"

namespace platform {

class WinHttpTransport final : public api::HttpTransport {
public:
    WinHttpTransport() = default;
    ~WinHttpTransport() override;
    WinHttpTransport(const WinHttpTransport&) = delete;
    WinHttpTransport& operator=(const WinHttpTransport&) = delete;

    bool send(const api::HttpRequest& request, api::HttpResponse& response,
              std::string& error) override;
    std::unique_ptr<api::HttpStream> open(const api::HttpRequest& request,
                                          api::HttpResponse& response,
                                          std::string& error) override;
    void cancel() override;
    void setCancellation(const std::atomic<bool>* flag) override {
        externalCancel_ = flag;
    }
    void setCancellationFlag(const std::atomic<bool>* flag) { externalCancel_ = flag; }

public:
    struct State;

private:
    bool execute(const api::HttpRequest& request, std::shared_ptr<State>& state,
                 api::HttpResponse& response, std::string& error);
    HINTERNET ensureSession(std::string& error);
    HINTERNET connectionFor(const std::wstring& host, int port, bool secure,
                            const std::string& key, std::string& error);
    void invalidateConnection(const std::string& key);
    void closeAll();

    std::mutex mutex_;
    std::shared_ptr<State> current_;
    HINTERNET session_ = nullptr;
    const std::atomic<bool>* externalCancel_ = nullptr;
    std::unordered_map<std::string, HINTERNET> connections_;
};

class WinHttpTransportFactory final : public api::HttpTransportFactory {
public:
    std::unique_ptr<api::HttpTransport> create() const override {
        return std::make_unique<WinHttpTransport>();
    }
};

}  // namespace platform
