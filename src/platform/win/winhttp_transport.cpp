#include "platform/win/winhttp_transport.hpp"

#include <winhttp.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#include "core/utf8.hpp"

#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif

namespace platform {
namespace {

constexpr size_t kMaxResponseBytes = 32u * 1024u * 1024u;

struct UrlParts {
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port = 0;
    bool secure = false;
};

std::string lastErrorText(const char* what) {
    const DWORD code = ::GetLastError();
    char buffer[256];
    std::snprintf(buffer, sizeof(buffer), "%s failed (winhttp error %lu)", what,
                  static_cast<unsigned long>(code));
    return buffer;
}

bool parseUrl(const std::wstring& url, UrlParts& parts, std::string& error) {
    URL_COMPONENTS components{};
    components.dwStructSize = sizeof(components);
    components.dwSchemeLength = static_cast<DWORD>(-1);
    components.dwHostNameLength = static_cast<DWORD>(-1);
    components.dwUrlPathLength = static_cast<DWORD>(-1);
    components.dwExtraInfoLength = static_cast<DWORD>(-1);

    std::wstring copy = url;
    if (!::WinHttpCrackUrl(copy.c_str(), 0, 0, &components)) {
        error = lastErrorText("WinHttpCrackUrl");
        return false;
    }
    if (components.nScheme != INTERNET_SCHEME_HTTP &&
        components.nScheme != INTERNET_SCHEME_HTTPS) {
        error = "unsupported URL scheme";
        return false;
    }
    parts.secure = components.nScheme == INTERNET_SCHEME_HTTPS;
    parts.port = components.nPort;
    parts.host.assign(components.lpszHostName, components.dwHostNameLength);
    parts.path.assign(components.lpszUrlPath, components.dwUrlPathLength);
    if (components.dwExtraInfoLength > 0) {
        parts.path.append(components.lpszExtraInfo, components.dwExtraInfoLength);
    }
    if (parts.host.empty()) {
        error = "URL has no host";
        return false;
    }
    return true;
}

std::string queryHeader(HINTERNET request, DWORD query, const wchar_t* name) {
    DWORD size = 0;
    ::WinHttpQueryHeaders(request, query, name, WINHTTP_NO_OUTPUT_BUFFER, &size,
                          WINHTTP_NO_HEADER_INDEX);
    if (size == 0) return {};
    std::wstring buffer(size / sizeof(wchar_t), L'\0');
    if (!::WinHttpQueryHeaders(request, query, name, buffer.data(), &size,
                               WINHTTP_NO_HEADER_INDEX)) {
        return {};
    }
    size_t chars = size / sizeof(wchar_t);
    while (chars > 0 && buffer[chars - 1] == L'\0') --chars;
    return core::toUtf8(std::wstring_view(buffer.data(), chars));
}

std::vector<std::pair<std::string, std::string>> readHeaders(HINTERNET request) {
    std::vector<std::pair<std::string, std::string>> headers;
    DWORD size = 0;
    ::WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF,
                          WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER,
                          &size, WINHTTP_NO_HEADER_INDEX);
    if (size == 0) return headers;
    std::wstring raw(size / sizeof(wchar_t), L'\0');
    if (!::WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF,
                               WINHTTP_HEADER_NAME_BY_INDEX, raw.data(), &size,
                               WINHTTP_NO_HEADER_INDEX)) {
        return headers;
    }
    const std::string text = core::toUtf8(raw);
    size_t start = 0;
    bool first = true;
    while (start < text.size()) {
        const size_t end = text.find("\r\n", start);
        const std::string line =
            text.substr(start, end == std::string::npos ? std::string::npos
                                                        : end - start);
        start = end == std::string::npos ? text.size() : end + 2;
        if (first) {
            first = false;
            continue;
        }
        if (line.empty()) break;
        const size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string key = line.substr(0, colon);
        std::string value = line.substr(colon + 1);
        const size_t firstValue = value.find_first_not_of(" \t");
        if (firstValue != std::string::npos) value = value.substr(firstValue);
        headers.emplace_back(std::move(key), std::move(value));
    }
    return headers;
}

}  // namespace

struct WinHttpTransport::State {
    std::mutex mutex;
    HINTERNET request = nullptr;
    std::string connectionKey;
    bool cancelled = false;
    const std::atomic<bool>* externalCancel = nullptr;
    std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::time_point::max();

    void closeLocked() {
        if (request != nullptr) {
            ::WinHttpCloseHandle(request);
            request = nullptr;
        }
    }

    ~State() {
        std::lock_guard<std::mutex> lock(mutex);
        closeLocked();
    }
};

namespace {

class WinHttpStream final : public api::HttpStream {
public:
    explicit WinHttpStream(std::shared_ptr<WinHttpTransport::State> state)
        : state_(std::move(state)) {}

    ~WinHttpStream() override {
        if (state_) {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->closeLocked();
        }
    }

    int read(char* buffer, int size, std::string* error) override {
        if (size <= 0) return 0;
        HINTERNET request = nullptr;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (state_->cancelled ||
                (state_->externalCancel != nullptr &&
                 state_->externalCancel->load())) {
                if (error != nullptr) *error = "cancelled";
                return -1;
            }
            if (std::chrono::steady_clock::now() >= state_->deadline) {
                if (error != nullptr) *error = "request timed out";
                return -1;
            }
            request = state_->request;
        }
        if (request == nullptr) {
            if (error != nullptr) *error = "stream is closed";
            return -1;
        }

        DWORD available = 0;
        if (!::WinHttpQueryDataAvailable(request, &available)) {
            if (error != nullptr) *error = lastErrorText("WinHttpQueryDataAvailable");
            return -1;
        }
        if (available == 0) return 0;

        const DWORD toRead = std::min<DWORD>(available, static_cast<DWORD>(size));
        DWORD read = 0;
        if (!::WinHttpReadData(request, buffer, toRead, &read)) {
            if (error != nullptr) *error = lastErrorText("WinHttpReadData");
            return -1;
        }
        return static_cast<int>(read);
    }

private:
    std::shared_ptr<WinHttpTransport::State> state_;
};

bool readAll(HINTERNET request, std::string& body, std::string& error,
             std::chrono::steady_clock::time_point deadline,
             const std::atomic<bool>* cancelFlag) {
    body.clear();
    char buffer[8192];
    for (;;) {
        if (cancelFlag != nullptr && cancelFlag->load()) {
            error = "cancelled";
            return false;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            error = "request timed out";
            return false;
        }
        DWORD available = 0;
        if (!::WinHttpQueryDataAvailable(request, &available)) {
            error = lastErrorText("WinHttpQueryDataAvailable");
            return false;
        }
        if (available == 0) return true;
        const DWORD toRead = std::min<DWORD>(available, sizeof(buffer));
        DWORD read = 0;
        if (!::WinHttpReadData(request, buffer, toRead, &read)) {
            error = lastErrorText("WinHttpReadData");
            return false;
        }
        if (body.size() + read > kMaxResponseBytes) {
            error = "response body exceeds size limit";
            return false;
        }
        body.append(buffer, read);
        if (read == 0) return true;
    }
}

}  // namespace

WinHttpTransport::~WinHttpTransport() {
    std::shared_ptr<State> state;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        state = current_;
        current_.reset();
    }
    if (state) {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->closeLocked();
    }
    closeAll();
}

void WinHttpTransport::closeAll() {
    std::unordered_map<std::string, HINTERNET> connections;
    HINTERNET session = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        connections.swap(connections_);
        session = session_;
        session_ = nullptr;
    }
    for (auto& entry : connections) {
        if (entry.second != nullptr) ::WinHttpCloseHandle(entry.second);
    }
    if (session != nullptr) ::WinHttpCloseHandle(session);
}

HINTERNET WinHttpTransport::ensureSession(std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (session_ != nullptr) return session_;
    session_ = ::WinHttpOpen(L"BenbenAgent/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                             WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session_ == nullptr) {
        session_ = ::WinHttpOpen(L"BenbenAgent/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                 WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (session_ == nullptr) {
        error = lastErrorText("WinHttpOpen");
        return nullptr;
    }
    return session_;
}

HINTERNET WinHttpTransport::connectionFor(const std::wstring& host, int port, bool secure,
                                          const std::string& key, std::string& error) {
    HINTERNET session = ensureSession(error);
    if (session == nullptr) return nullptr;
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = connections_.find(key);
    if (found != connections_.end()) return found->second;
    HINTERNET connection = ::WinHttpConnect(session, host.c_str(),
                                            static_cast<INTERNET_PORT>(port), 0);
    if (connection == nullptr) {
        error = lastErrorText("WinHttpConnect");
        return nullptr;
    }
    connections_[key] = connection;
    return connection;
}

void WinHttpTransport::invalidateConnection(const std::string& key) {
    HINTERNET connection = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto found = connections_.find(key);
        if (found == connections_.end()) return;
        connection = found->second;
        connections_.erase(found);
    }
    if (connection != nullptr) ::WinHttpCloseHandle(connection);
}

bool WinHttpTransport::execute(const api::HttpRequest& request,
                               std::shared_ptr<State>& state,
                               api::HttpResponse& response, std::string& error) {
    error.clear();
    response = {};
    state = std::make_shared<State>();
    state->externalCancel = externalCancel_;

    UrlParts url;
    if (!parseUrl(request.url, url, error)) return false;

    HINTERNET session = ensureSession(error);
    if (session == nullptr) return false;

    const int idleTimeout = std::max(1000, request.idleTimeoutMs);
    ::WinHttpSetTimeouts(session, 15000, 15000, 30000, idleTimeout);

    const std::string connectionKey = std::string(url.secure ? "https://" : "http://") +
                                      core::toUtf8(url.host) + ":" +
                                      std::to_string(static_cast<int>(url.port));
    HINTERNET connection =
        connectionFor(url.host, static_cast<int>(url.port), url.secure, connectionKey, error);
    if (connection == nullptr) return false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->connectionKey = connectionKey;
    }

    const std::wstring method = core::toWide(request.method);
    const DWORD flags = url.secure ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET handle = ::WinHttpOpenRequest(connection, method.c_str(), url.path.c_str(),
                                            nullptr, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (handle == nullptr) {
        error = lastErrorText("WinHttpOpenRequest");
        invalidateConnection(connectionKey);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->request = handle;
    }
    if (!request.followRedirects) {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        ::WinHttpSetOption(handle, WINHTTP_OPTION_REDIRECT_POLICY, &policy,
                           sizeof(policy));
    }

    if (!request.headers.empty()) {
        std::wstring headerBlock;
        for (const auto& header : request.headers) {
            headerBlock += core::toWide(header.first);
            headerBlock += L": ";
            headerBlock += core::toWide(header.second);
            headerBlock += L"\r\n";
        }
        if (!::WinHttpAddRequestHeaders(
                handle, headerBlock.c_str(), static_cast<DWORD>(-1),
                WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
            error = lastErrorText("WinHttpAddRequestHeaders");
            return false;
        }
    }

    void* body = request.body.empty() ? WINHTTP_NO_REQUEST_DATA
                                      : const_cast<char*>(request.body.data());
    const DWORD bodySize = static_cast<DWORD>(request.body.size());
    if (!::WinHttpSendRequest(handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0, body, bodySize,
                              bodySize, 0)) {
        error = lastErrorText("WinHttpSendRequest");
        invalidateConnection(connectionKey);
        return false;
    }
    if (!::WinHttpReceiveResponse(handle, nullptr)) {
        error = lastErrorText("WinHttpReceiveResponse");
        invalidateConnection(connectionKey);
        return false;
    }

    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    ::WinHttpQueryHeaders(handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                          WINHTTP_NO_HEADER_INDEX);
    response.status = static_cast<int>(status);
    response.contentType = queryHeader(handle, WINHTTP_QUERY_CONTENT_TYPE,
                                       WINHTTP_HEADER_NAME_BY_INDEX);
    response.retryAfter = queryHeader(handle, WINHTTP_QUERY_CUSTOM, L"Retry-After");
    response.headers = readHeaders(handle);
    return true;
}

bool WinHttpTransport::send(const api::HttpRequest& request, api::HttpResponse& response,
                            std::string& error) {
    std::shared_ptr<State> state;
    if (!execute(request, state, response, error)) return false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        current_ = state;
    }

    HINTERNET handle = nullptr;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        handle = state->request;
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(1, request.timeoutMs));
    bool ok = readAll(handle, response.body, error, deadline,
                      state->externalCancel);
    std::string connectionKey;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->closeLocked();
        connectionKey = state->connectionKey;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (current_ == state) current_.reset();
    }
    if (!ok) invalidateConnection(connectionKey);
    return ok;
}

std::unique_ptr<api::HttpStream> WinHttpTransport::open(const api::HttpRequest& request,
                                                        api::HttpResponse& response,
                                                        std::string& error) {
    std::shared_ptr<State> state;
    if (!execute(request, state, response, error)) return nullptr;
    if (request.streamTotalTimeoutMs > 0) {
        state->deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(request.streamTotalTimeoutMs);
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        current_ = state;
    }
    return std::make_unique<WinHttpStream>(std::move(state));
}

void WinHttpTransport::cancel() {
    std::shared_ptr<State> state;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        state = current_;
    }
    if (!state) return;
    std::string connectionKey;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->cancelled = true;
        state->closeLocked();
        connectionKey = state->connectionKey;
    }
    if (!connectionKey.empty()) invalidateConnection(connectionKey);
}

}  // namespace platform
