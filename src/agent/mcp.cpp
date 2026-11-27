#include "agent/mcp.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#include "agent/tools.hpp"
#include "api/sse.hpp"
#include "core/log.hpp"
#include "core/path.hpp"
#include "core/utf8.hpp"

namespace agent {
namespace {

constexpr size_t kMaxMcpLineBytes = 8u * 1024u * 1024u;

std::wstring quote(const std::wstring& value) {
    if (value.find_first_of(L" \t\"") == std::wstring::npos) return value;
    return L"\"" + value + L"\"";
}

std::wstring buildEnvironment(
    const std::vector<std::pair<std::string, std::string>>& overrides) {
    std::vector<std::wstring> entries;
    wchar_t* inherited = ::GetEnvironmentStringsW();
    if (inherited != nullptr) {
        for (const wchar_t* cursor = inherited; *cursor != L'\0';
             cursor += std::wcslen(cursor) + 1) {
            const std::wstring entry(cursor);
            bool replaced = false;
            if (!entry.empty() && entry[0] != L'=') {
                const size_t equals = entry.find(L'=');
                const std::wstring key = entry.substr(0, equals);
                for (const auto& overrideEntry : overrides) {
                    if (_wcsicmp(key.c_str(),
                                 core::toWide(overrideEntry.first).c_str()) == 0) {
                        replaced = true;
                        break;
                    }
                }
            }
            if (!replaced) entries.push_back(entry);
        }
        ::FreeEnvironmentStringsW(inherited);
    }
    for (const auto& overrideEntry : overrides) {
        entries.push_back(core::toWide(overrideEntry.first) + L"=" +
                          core::toWide(overrideEntry.second));
    }
    std::sort(entries.begin(), entries.end(), [](const std::wstring& left,
                                                  const std::wstring& right) {
        return _wcsicmp(left.c_str(), right.c_str()) < 0;
    });
    std::wstring block;
    for (const auto& entry : entries) {
        block += entry;
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

std::string lowerCopy(std::string value) {
    for (char& c : value) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return value;
}

std::string responseHeader(const api::HttpResponse& response, const char* name) {
    const std::string wanted = lowerCopy(name);
    for (const auto& [key, value] : response.headers) {
        if (lowerCopy(key) == wanted) return value;
    }
    return {};
}

std::wstring resolveEndpoint(const std::string& base, const std::string& endpoint) {
    if (endpoint.empty()) return {};
    if (endpoint.rfind("http://", 0) == 0 || endpoint.rfind("https://", 0) == 0) {
        return core::toWide(endpoint);
    }
    const size_t scheme = base.find("://");
    if (scheme == std::string::npos) return core::toWide(endpoint);
    size_t authorityEnd = base.find('/', scheme + 3);
    if (authorityEnd == std::string::npos) authorityEnd = base.size();
    if (!endpoint.empty() && endpoint.front() == '/') {
        return core::toWide(base.substr(0, authorityEnd) + endpoint);
    }
    const size_t slash = base.find_last_of('/');
    const std::string directory =
        slash == std::string::npos ? base : base.substr(0, slash + 1);
    return core::toWide(directory + endpoint);
}

}  // namespace

McpClient::McpClient(api::HttpTransportFactory* transportFactory)
    : transportFactory_(transportFactory) {}

McpClient::~McpClient() {
    closeHttp();
    stderrRunning_ = false;
    if (stderrThread_.joinable()) stderrThread_.join();
    if (stderr_ != nullptr) ::CloseHandle(reinterpret_cast<HANDLE>(stderr_));
    if (stdin_ != nullptr) ::CloseHandle(reinterpret_cast<HANDLE>(stdin_));
    if (stdout_ != nullptr) ::CloseHandle(reinterpret_cast<HANDLE>(stdout_));
    if (process_ != nullptr) {
        HANDLE process = reinterpret_cast<HANDLE>(process_);
        ::TerminateProcess(process, 0);
        ::WaitForSingleObject(process, 1000);
        ::CloseHandle(process);
    }
}

void McpClient::closeHttp() {
    sseRunning_ = false;
    responseCv_.notify_all();
    if (httpGet_) httpGet_->cancel();
    if (httpPost_) httpPost_->cancel();
    if (sseThread_.joinable()) sseThread_.join();
    sseStream_.reset();
    httpGet_.reset();
    httpPost_.reset();
}

bool McpClient::postJson(const core::Json& payload, api::HttpResponse* response,
                         std::string& error) {
    if (!httpPost_) {
        error = "HTTP transport is not initialized";
        return false;
    }
    api::HttpRequest request;
    request.url = core::toWide(postUrl_.empty() ? httpUrl_ : postUrl_);
    request.method = "POST";
    request.headers = httpHeaders_;
    request.headers.emplace_back("Content-Type", "application/json");
    request.headers.emplace_back("Accept", "application/json, text/event-stream");
    if (!sessionId_.empty()) {
        request.headers.emplace_back("Mcp-Session-Id", sessionId_);
    }
    request.body = payload.dump();
    api::HttpResponse local;
    api::HttpResponse& target = response != nullptr ? *response : local;
    if (!httpPost_->send(request, target, error)) return false;
    const std::string session = responseHeader(target, "Mcp-Session-Id");
    if (!session.empty()) sessionId_ = session;
    if (target.status < 200 || target.status >= 300) {
        error = "HTTP " + std::to_string(target.status);
        if (!target.body.empty()) error += ": " + target.body.substr(0, 512);
        return false;
    }
    return true;
}

bool McpClient::sendNotification(const std::string& method, const core::Json& params,
                                 std::string& error) {
    core::Json message = core::Json::makeObject();
    message.set("jsonrpc", core::Json("2.0"));
    message.set("method", core::Json(method));
    if (!params.isNull()) message.set("params", params);
    return postJson(message, nullptr, error);
}

bool McpClient::httpRequest(const std::string& method, const core::Json& params,
                            core::Json& result, std::string& error,
                            const std::atomic<bool>* cancelled) {
    const int id = nextId_++;
    core::Json message = core::Json::makeObject();
    message.set("jsonrpc", core::Json("2.0"));
    message.set("id", core::Json(id));
    message.set("method", core::Json(method));
    message.set("params", params);
    if (legacySse_) {
        {
            std::lock_guard<std::mutex> lock(responseMutex_);
            responses_.erase(id);
        }
        if (!postJson(message, nullptr, error)) return false;
        std::unique_lock<std::mutex> lock(responseMutex_);
        if (!responseCv_.wait_for(lock, std::chrono::seconds(30), [&] {
                return responses_.find(id) != responses_.end() ||
                       !sseRunning_.load() ||
                       (cancelled != nullptr && cancelled->load());
            })) {
            error = "MCP request timed out";
            return false;
        }
        if (cancelled != nullptr && cancelled->load()) {
            error = "cancelled";
            return false;
        }
        const auto found = responses_.find(id);
        if (found == responses_.end()) {
            error = "MCP SSE stream closed";
            return false;
        }
        const core::Json reply = found->second;
        responses_.erase(found);
        lock.unlock();
        if (const core::Json* err = reply.find("error"); err != nullptr) {
            error = err->dump();
            return false;
        }
        if (const core::Json* value = reply.find("result")) {
            result = *value;
            return true;
        }
        error = "MCP response has no result";
        return false;
    }
    api::HttpRequest request;
    request.url = core::toWide(httpUrl_);
    request.method = "POST";
    request.headers = httpHeaders_;
    request.headers.emplace_back("Content-Type", "application/json");
    request.headers.emplace_back("Accept", "application/json, text/event-stream");
    if (!sessionId_.empty()) {
        request.headers.emplace_back("Mcp-Session-Id", sessionId_);
    }
    request.body = message.dump();
    if (cancelled != nullptr && cancelled->load()) {
        error = "cancelled";
        return false;
    }
    api::HttpResponse response;
    auto stream = httpPost_->open(request, response, error);
    if (!stream) return false;
    const std::string session = responseHeader(response, "Mcp-Session-Id");
    if (!session.empty()) sessionId_ = session;
    if (response.status < 200 || response.status >= 300) {
        error = "HTTP " + std::to_string(response.status);
        return false;
    }
    const bool sse =
        lowerCopy(response.contentType).find("text/event-stream") != std::string::npos;
    if (sse) {
        bool found = false;
        api::SseParser parser([&](const api::SseEvent& event) {
            if (found) return;
            std::string parseError;
            const core::Json reply = core::Json::parse(event.data, &parseError);
            if (!parseError.empty() || !reply.isObject()) return;
            const core::Json* replyId = reply.find("id");
            if (replyId == nullptr || !replyId->isNumber()) return;
            if (replyId->integer() != id) return;
            found = true;
            if (const core::Json* err = reply.find("error"); err != nullptr) {
                error = err->dump();
            } else if (const core::Json* value = reply.find("result")) {
                result = *value;
            } else {
                error = "MCP response has no result";
            }
        });
        char buffer[8192];
        while (!found) {
            if (cancelled != nullptr && cancelled->load()) {
                error = "cancelled";
                return false;
            }
            std::string readError;
            const int read = stream->read(buffer, sizeof(buffer), &readError);
            if (read <= 0) break;
            if (!parser.feed(buffer, static_cast<size_t>(read), &error)) break;
        }
        if (!found) {
            if (error.empty()) error = "MCP response missing";
            return false;
        }
        return error.empty();
    }
    std::string body;
    char buffer[8192];
    for (;;) {
        if (cancelled != nullptr && cancelled->load()) {
            error = "cancelled";
            return false;
        }
        std::string readError;
        const int read = stream->read(buffer, sizeof(buffer), &readError);
        if (read < 0) {
            error = readError;
            return false;
        }
        if (read == 0) break;
        body.append(buffer, static_cast<size_t>(read));
        if (body.size() > 8 * 1024 * 1024) {
            error = "MCP response is too large";
            return false;
        }
    }
    if (body.empty()) {
        result = core::Json::makeObject();
        return true;
    }
    std::string parseError;
    const core::Json reply = core::Json::parse(body, &parseError);
    if (!parseError.empty() || !reply.isObject()) {
        error = "invalid MCP response: " + parseError;
        return false;
    }
    if (const core::Json* err = reply.find("error"); err != nullptr) {
        error = err->dump();
        return false;
    }
    if (const core::Json* value = reply.find("result")) {
        result = *value;
        return true;
    }
    error = "MCP response has no result";
    return false;
}

void McpClient::sseLoop(api::HttpStream* stream) {
    api::SseParser parser([this](const api::SseEvent& event) {
        if (event.event == "endpoint") {
            postUrl_ = core::toUtf8(resolveEndpoint(httpUrl_, event.data));
            responseCv_.notify_all();
            return;
        }
        std::string parseError;
        const core::Json message = core::Json::parse(event.data, &parseError);
        if (!parseError.empty() || !message.isObject()) return;
        const core::Json* id = message.find("id");
        if (id == nullptr || !id->isNumber()) return;
        {
            std::lock_guard<std::mutex> lock(responseMutex_);
            responses_[static_cast<int>(id->integer())] = message;
        }
        responseCv_.notify_all();
    });
    char buffer[8192];
    while (sseRunning_.load() && stream != nullptr) {
        std::string error;
        const int read = stream->read(buffer, sizeof(buffer), &error);
        if (read <= 0) break;
        if (!parser.feed(buffer, static_cast<size_t>(read), &error)) break;
    }
    sseRunning_ = false;
    responseCv_.notify_all();
}

bool McpClient::initializeHttp(std::string& error) {
    core::Json params = core::Json::makeObject();
    params.set("protocolVersion", core::Json("2025-06-18"));
    params.set("capabilities", core::Json::makeObject());
    core::Json info = core::Json::makeObject();
    info.set("name", core::Json("BenbenAgent"));
    info.set("version", core::Json("0.1"));
    params.set("clientInfo", std::move(info));
    core::Json result;
    if (!httpRequest("initialize", params, result, error)) return false;
    core::Json initialized = core::Json::makeObject();
    if (!sendNotification("notifications/initialized", initialized, error)) {
        return false;
    }
    return true;
}

bool McpClient::startHttp(
    const std::string& url,
    const std::vector<std::pair<std::string, std::string>>& headers,
    bool legacySse, std::string& error) {
    closeHttp();
    httpUrl_ = url;
    postUrl_.clear();
    httpHeaders_ = headers;
    legacySse_ = legacySse;
    sessionId_.clear();
    nextId_ = 1;
    if (transportFactory_ == nullptr) {
        error = "MCP HTTP transport factory is not initialized";
        return false;
    }
    if (legacySse_) {
        httpGet_ = transportFactory_->create();
        httpPost_ = transportFactory_->create();
        api::HttpRequest request;
        request.url = core::toWide(url);
        request.method = "GET";
        request.headers = headers;
        request.headers.emplace_back("Accept", "text/event-stream");
        request.timeoutMs = 30000;
        request.idleTimeoutMs = 600000;
        api::HttpResponse response;
        sseStream_ = httpGet_->open(request, response, error);
        if (!sseStream_ || response.status < 200 || response.status >= 300) {
            if (error.empty()) error = "MCP SSE connection failed";
            closeHttp();
            return false;
        }
        sseRunning_ = true;
        sseThread_ = std::thread([this] { sseLoop(sseStream_.get()); });
        {
            std::unique_lock<std::mutex> lock(responseMutex_);
            if (!responseCv_.wait_for(lock, std::chrono::seconds(15), [&] {
                    return !postUrl_.empty() || !sseRunning_.load();
                }) ||
                postUrl_.empty()) {
                error = "MCP SSE endpoint not received";
                closeHttp();
                return false;
            }
        }
    } else {
        httpPost_ = transportFactory_->create();
    }
    return initializeHttp(error);
}

bool McpClient::start(const std::string& command, const std::vector<std::string>& args,
                      std::string& error,
                      const std::vector<std::pair<std::string, std::string>>& environment,
                      const std::string& workingDirectory) {
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE inRead = nullptr, inWrite = nullptr, outRead = nullptr, outWrite = nullptr;
    HANDLE errRead = nullptr, errWrite = nullptr;
    if (!::CreatePipe(&inRead, &inWrite, &security, 0) ||
        !::CreatePipe(&outRead, &outWrite, &security, 0) ||
        !::CreatePipe(&errRead, &errWrite, &security, 0)) {
        error = "cannot create MCP pipes";
        return false;
    }
    ::SetHandleInformation(inWrite, HANDLE_FLAG_INHERIT, 0);
    ::SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
    ::SetHandleInformation(errRead, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = inRead;
    startup.hStdOutput = outWrite;
    startup.hStdError = errWrite;
    PROCESS_INFORMATION process{};
    std::wstring line = quote(core::toWide(command));
    for (const auto& arg : args) {
        line += L" ";
        line += quote(core::toWide(arg));
    }
    std::wstring environmentBlock;
    if (!environment.empty()) environmentBlock = buildEnvironment(environment);
    const std::wstring directory =
        workingDirectory.empty() ? std::wstring() : core::toWide(workingDirectory);
    if (!::CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE,
                          CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                          environmentBlock.empty() ? nullptr : environmentBlock.data(),
                          directory.empty() ? nullptr : directory.c_str(), &startup,
                          &process)) {
        error = "cannot start MCP server (error " +
                std::to_string(::GetLastError()) + "): " + core::toUtf8(line);
        ::CloseHandle(inRead);
        ::CloseHandle(inWrite);
        ::CloseHandle(outRead);
        ::CloseHandle(outWrite);
        ::CloseHandle(errRead);
        ::CloseHandle(errWrite);
        return false;
    }
    ::CloseHandle(inRead);
    ::CloseHandle(outWrite);
    ::CloseHandle(errWrite);
    stdin_ = inWrite;
    stdout_ = outRead;
    stderr_ = errRead;
    process_ = process.hProcess;
    ::CloseHandle(process.hThread);
    stderrRunning_ = true;
    stderrThread_ = std::thread([this] {
        char buffer[4096];
        while (stderrRunning_.load() && stderr_ != nullptr) {
            DWORD available = 0;
            if (!::PeekNamedPipe(reinterpret_cast<HANDLE>(stderr_), nullptr, 0,
                                 nullptr, &available, nullptr)) {
                break;
            }
            if (available == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }
            DWORD read = 0;
            const DWORD chunk = std::min<DWORD>(available, sizeof(buffer));
            if (!::ReadFile(reinterpret_cast<HANDLE>(stderr_), buffer, chunk, &read,
                            nullptr) ||
                read == 0) {
                break;
            }
            core::logWarn("mcp stderr: " +
                          std::string(buffer, static_cast<size_t>(read)));
        }
    });

    core::Json params = core::Json::makeObject();
    params.set("protocolVersion", core::Json("2025-06-18"));
    params.set("capabilities", core::Json::makeObject());
    core::Json info = core::Json::makeObject();
    info.set("name", core::Json("BenbenAgent"));
    info.set("version", core::Json("0.1"));
    params.set("clientInfo", std::move(info));
    core::Json ignored;
    if (!request("initialize", params, ignored, error)) return false;
    core::Json notify = core::Json::makeObject();
    notify.set("jsonrpc", core::Json("2.0"));
    notify.set("method", core::Json("notifications/initialized"));
    writeLine(notify.dump(), error);
    return true;
}

bool McpClient::writeLine(const std::string& line, std::string& error) {
    std::string text = line + "\n";
    DWORD written = 0;
    if (!::WriteFile(reinterpret_cast<HANDLE>(stdin_), text.data(),
                     static_cast<DWORD>(text.size()), &written, nullptr) ||
        written != text.size()) {
        error = "cannot write MCP request";
        return false;
    }
    return true;
}

bool McpClient::readLine(std::string& line, std::string& error,
                         const std::atomic<bool>* cancelled) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    for (;;) {
        if (cancelled != nullptr && cancelled->load()) {
            error = "cancelled";
            return false;
        }
        const size_t newline = readBuffer_.find('\n');
        if (newline != std::string::npos) {
            line.assign(readBuffer_, 0, newline);
            readBuffer_.erase(0, newline + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) break;
        DWORD available = 0;
        if (!::PeekNamedPipe(reinterpret_cast<HANDLE>(stdout_), nullptr, 0, nullptr,
                             &available, nullptr)) {
            error = "MCP server closed";
            return false;
        }
        if (available == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        char buffer[8192];
        DWORD read = 0;
        const DWORD chunk = std::min<DWORD>(available, sizeof(buffer));
        if (!::ReadFile(reinterpret_cast<HANDLE>(stdout_), buffer, chunk, &read,
                        nullptr) ||
            read == 0) {
            error = "MCP read failed";
            return false;
        }
        readBuffer_.append(buffer, read);
        if (readBuffer_.size() > kMaxMcpLineBytes) {
            readBuffer_.clear();
            error = "MCP response line exceeds size limit";
            return false;
        }
    }
    error = "MCP request timed out";
    return false;
}

bool McpClient::request(const std::string& method, const core::Json& params,
                        core::Json& result, std::string& error,
                        const std::atomic<bool>* cancelled) {
    if (cancelled != nullptr && cancelled->load()) {
        error = "cancelled";
        return false;
    }
    if (httpPost_) return httpRequest(method, params, result, error, cancelled);
    std::lock_guard<std::mutex> lock(mutex_);
    const int id = nextId_++;
    core::Json root = core::Json::makeObject();
    root.set("jsonrpc", core::Json("2.0"));
    root.set("id", core::Json(id));
    root.set("method", core::Json(method));
    root.set("params", params);
    if (!writeLine(root.dump(), error)) return false;
    for (;;) {
        std::string line;
        if (!readLine(line, error, cancelled)) return false;
        std::string parseError;
        const core::Json reply = core::Json::parse(line, &parseError);
        if (!parseError.empty() || !reply.isObject()) continue;
        const core::Json* replyId = reply.find("id");
        if (replyId == nullptr || !replyId->isNumber()) continue;
        if (replyId->integer() != id) continue;
        if (const core::Json* err = reply.find("error"); err != nullptr) {
            error = err->dump();
            return false;
        }
        if (const core::Json* value = reply.find("result")) {
            result = *value;
            return true;
        }
        error = "MCP response has no result";
        return false;
    }
}

bool McpClient::listTools(std::vector<core::Json>& tools, std::string& error) {
    std::string cursor;
    for (;;) {
        core::Json params = core::Json::makeObject();
        if (!cursor.empty()) params.set("cursor", core::Json(cursor));
        core::Json result;
        if (!request("tools/list", params, result, error)) return false;
        const core::Json* list = result.find("tools");
        if (list == nullptr || !list->isArray()) {
            if (tools.empty()) error = "MCP tools/list returned no tools";
            return !tools.empty();
        }
        for (const auto& tool : list->array()) {
            if (tool.isObject()) tools.push_back(tool);
        }
        const core::Json* next = result.find("nextCursor");
        if (next == nullptr || !next->isString() || next->string().empty()) break;
        cursor = next->string();
    }
    return true;
}

bool McpClient::call(const std::string& tool, const core::Json& arguments,
                     std::string& result, std::string& error,
                     const std::atomic<bool>* cancelled) {
    core::Json params = core::Json::makeObject();
    params.set("name", core::Json(tool));
    params.set("arguments", arguments);
    core::Json reply;
    if (!request("tools/call", params, reply, error, cancelled)) return false;
    const core::Json* content = reply.find("content");
    if (content != nullptr && content->isArray()) {
        for (const auto& item : content->array()) {
            if (!item.isObject()) continue;
            const core::Json* type = item.find("type");
            const std::string kind =
                type != nullptr && type->isString() ? type->string() : "";
            std::string piece;
            if (const auto* text = item.find("text");
                text != nullptr && text->isString()) {
                piece = text->string();
            } else if (kind == "image" || kind == "audio") {
                const auto* mime = item.find("mimeType");
                piece = "[" + kind + ": " +
                        (mime != nullptr && mime->isString() ? mime->string()
                                                             : "unknown") +
                        "]";
            } else if (kind == "resource") {
                const auto* resource = item.find("resource");
                if (resource != nullptr && resource->isObject()) {
                    if (const auto* text = resource->find("text");
                        text != nullptr && text->isString()) {
                        piece = text->string();
                    } else {
                        const auto* uri = resource->find("uri");
                        piece = "[resource: " +
                                (uri != nullptr && uri->isString() ? uri->string()
                                                                   : std::string()) +
                                "]";
                    }
                }
            }
            if (piece.empty()) continue;
            if (!result.empty()) result.push_back('\n');
            result += piece;
        }
    }
    if (result.empty()) {
        if (const core::Json* structured = reply.find("structuredContent");
            structured != nullptr) {
            result = structured->dump();
        } else {
            result = reply.dump();
        }
    }
    if (const core::Json* isError = reply.find("isError");
        isError != nullptr && isError->isBool() && isError->boolean(false)) {
        error = result.empty() ? "MCP tool returned an error" : result;
        return false;
    }
    return true;
}

McpManager& McpManager::instance() {
    static McpManager manager;
    return manager;
}

void McpManager::setTransportFactory(api::HttpTransportFactory* factory) {
    std::lock_guard<std::mutex> loadLock(loadMutex_);
    transportFactory_ = factory;
}

std::vector<std::string> McpManager::load(const std::wstring& path) {
    std::lock_guard<std::mutex> loadLock(loadMutex_);
    std::vector<std::string> errors;
    std::vector<McpServerStatus> statuses;
    const auto finish = [&]() {
        std::lock_guard<std::mutex> lock(statusMutex_);
        statuses_ = statuses;
        return errors;
    };

    std::string content;
    {
        std::ifstream input(std::filesystem::path(path), std::ios::binary);
        if (!input) return finish();
        std::ostringstream buffer;
        buffer << input.rdbuf();
        content = buffer.str();
    }
    std::string parseError;
    const core::Json root = core::Json::parse(content, &parseError);
    if (!parseError.empty()) {
        errors.push_back(parseError);
        return finish();
    }

    std::vector<std::pair<std::string, const core::Json*>> servers;
    const auto collect = [&](const core::Json* value, bool named) {
        if (value == nullptr) return;
        if (value->isObject()) {
            for (const auto& entry : value->object()) {
                if (!entry.second.isObject()) continue;
                const core::Json* name = entry.second.find("name");
                servers.emplace_back(
                    named || name == nullptr || !name->isString() ? entry.first
                                                                  : name->string(),
                    &entry.second);
            }
        } else if (value->isArray()) {
            for (const auto& entry : value->array()) {
                if (!entry.isObject()) continue;
                std::string name;
                if (const auto* valueName = entry.find("name");
                    valueName != nullptr && valueName->isString()) {
                    name = valueName->string();
                }
                servers.emplace_back(name, &entry);
            }
        }
    };
    collect(root.find("mcpServers"), true);
    collect(root.find("servers"), false);
    if (servers.empty() && !root.isObject()) {
        errors.push_back("mcp config must be a JSON object");
        return finish();
    }

    ToolRegistry::instance().removeSource("mcp");
    clients_.clear();
    for (const auto& [configuredName, server] : servers) {
        McpServerStatus status;
        status.name = configuredName;
        if (const auto* value = server->find("enabled"); value != nullptr && value->isBool()) {
            status.enabled = value->boolean(true);
        } else {
            status.enabled = true;
        }
        if (const auto* value = server->find("transport");
            value != nullptr && value->isString()) {
            status.transport = value->string();
        }
        if (const auto* value = server->find("url");
            value != nullptr && value->isString()) {
            status.url = value->string();
        }
        if (status.transport.empty()) {
            status.transport = status.url.empty() ? "stdio" : "http";
        }
        if (const auto* value = server->find("command"); value != nullptr && value->isString()) {
            status.command = value->string();
        }
        if (status.name.empty()) status.name = status.command;
        if (!status.enabled) {
            statuses.push_back(std::move(status));
            continue;
        }
        if (status.transport == "stdio" && status.command.empty()) {
            status.error = "missing command";
            errors.push_back(status.name + ": missing command");
            statuses.push_back(std::move(status));
            continue;
        }
        if (status.transport != "stdio" && status.url.empty()) {
            status.error = "missing url";
            errors.push_back(status.name + ": missing url");
            statuses.push_back(std::move(status));
            continue;
        }

        std::vector<std::string> args;
        if (const auto* value = server->find("args"); value != nullptr && value->isArray()) {
            for (const auto& arg : value->array()) {
                if (arg.isString()) args.push_back(arg.string());
            }
        }
        std::vector<std::pair<std::string, std::string>> environment;
        if (const auto* value = server->find("env"); value != nullptr && value->isObject()) {
            for (const auto& entry : value->object()) {
                if (entry.second.isString()) {
                    environment.emplace_back(entry.first, entry.second.string());
                }
            }
        }
        std::string workingDirectory;
        if (const auto* value = server->find("cwd");
            value != nullptr && value->isString()) {
            workingDirectory = value->string();
        }

        std::vector<std::pair<std::string, std::string>> headers;
        if (const auto* value = server->find("headers");
            value != nullptr && value->isObject()) {
            for (const auto& entry : value->object()) {
                if (entry.second.isString()) {
                    headers.emplace_back(entry.first, entry.second.string());
                }
            }
        }

        auto client = std::make_shared<McpClient>(transportFactory_);
        std::string error;
        const bool started =
            status.transport == "stdio"
                ? client->start(status.command, args, error, environment,
                                workingDirectory)
                : client->startHttp(status.url, headers, status.transport == "sse",
                                    error);
        if (!started) {
            status.error = error;
            errors.push_back(status.name + ": " + error);
            statuses.push_back(std::move(status));
            continue;
        }
        std::vector<core::Json> tools;
        if (!client->listTools(tools, error)) {
            status.error = error;
            errors.push_back(status.name + ": " + error);
            statuses.push_back(std::move(status));
            continue;
        }
        clients_.push_back(client);
        status.connected = true;
        for (const auto& raw : tools) {
            std::string name;
            std::string description;
            core::Json schema = core::Json::makeObject();
            schema.set("type", core::Json("object"));
            schema.set("properties", core::Json::makeObject());
            if (const auto* value = raw.find("name"); value != nullptr && value->isString()) {
                name = value->string();
            }
            if (name.empty()) continue;
            if (const auto* value = raw.find("description");
                value != nullptr && value->isString()) {
                description = value->string();
            }
            if (const auto* value = raw.find("inputSchema");
                value != nullptr && value->isObject()) {
                schema = *value;
            }
            McpToolInfo info;
            info.name = name;
            info.description = description;
            info.inputSchema = schema;
            status.toolInfos.push_back(std::move(info));
            status.tools.push_back(name);
            ++status.toolCount;
            auto weak = std::weak_ptr<McpClient>(client);
            ToolRegistry::instance().add(Tool{
                name, description, schema, true,
                [weak, name](const core::Json& args, ToolContext& context) -> ToolResult {
                    auto owner = weak.lock();
                    if (!owner) return {false, "error: MCP server is unavailable"};
                    std::string output;
                    std::string callError;
                    if (!owner->call(name, args, output, callError, &context.cancelled)) {
                        return {false, "error: " + callError};
                    }
                    return {true, output};
                },
                [name](const core::Json&) { return name; }, "mcp", status.name});
        }
        statuses.push_back(std::move(status));
    }
    return finish();
}

void McpManager::shutdown() {
    std::lock_guard<std::mutex> loadLock(loadMutex_);
    ToolRegistry::instance().removeSource("mcp");
    clients_.clear();
    std::lock_guard<std::mutex> lock(statusMutex_);
    statuses_.clear();
}

std::vector<McpServerStatus> McpManager::statuses() const {
    std::lock_guard<std::mutex> lock(statusMutex_);
    return statuses_;
}

size_t McpManager::connectedCount() const {
    std::lock_guard<std::mutex> lock(statusMutex_);
    size_t count = 0;
    for (const auto& status : statuses_) {
        if (status.connected) ++count;
    }
    return count;
}

size_t McpManager::toolCount() const {
    std::lock_guard<std::mutex> lock(statusMutex_);
    size_t count = 0;
    for (const auto& status : statuses_) {
        count += static_cast<size_t>(std::max(0, status.toolCount));
    }
    return count;
}

}  // namespace agent
