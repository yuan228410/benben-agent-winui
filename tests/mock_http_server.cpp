#include "mock_http_server.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace {

const char* reasonPhrase(int status) {
    switch (status) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 408: return "Request Timeout";
        case 409: return "Conflict";
        case 422: return "Unprocessable Entity";
        case 429: return "Too Many Requests";
        case 500: return "Internal Server Error";
        case 501: return "Not Implemented";
        case 503: return "Service Unavailable";
        default: return "Unknown";
    }
}

std::string toLower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

bool sendAll(SOCKET socket, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        const int written = ::send(socket, data.data() + sent,
                                   static_cast<int>(data.size() - sent), 0);
        if (written <= 0) return false;
        sent += static_cast<size_t>(written);
    }
    return true;
}

}  // namespace

MockHttpServer::~MockHttpServer() { stop(); }

bool MockHttpServer::start(std::string& error) {
    WSADATA wsa{};
    if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        error = "WSAStartup failed";
        return false;
    }
    listen_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_ == INVALID_SOCKET) {
        error = "socket failed";
        return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (::bind(listen_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        error = "bind failed";
        return false;
    }
    if (::listen(listen_, SOMAXCONN) != 0) {
        error = "listen failed";
        return false;
    }
    int length = sizeof(address);
    if (::getsockname(listen_, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
        error = "getsockname failed";
        return false;
    }
    port_ = ntohs(address.sin_port);
    running_ = true;
    thread_ = std::thread([this] { run(); });
    return true;
}

void MockHttpServer::stop() {
    running_ = false;
    if (listen_ != INVALID_SOCKET) {
        ::closesocket(listen_);
        listen_ = INVALID_SOCKET;
    }
    if (thread_.joinable()) thread_.join();
    ::WSACleanup();
}

void MockHttpServer::run() {
    while (running_) {
        SOCKET client = ::accept(listen_, nullptr, nullptr);
        if (client == INVALID_SOCKET) break;
        handleClient(client);
        ::closesocket(client);
    }
}

MockHttpServer::Response MockHttpServer::nextResponse() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++requestCount_;
    if (!queue_.empty()) {
        Response response = std::move(queue_.front());
        queue_.pop_front();
        return response;
    }
    return default_;
}

void MockHttpServer::handleClient(SOCKET client) {
    std::string received;
    char buffer[4096];
    size_t headerEnd = std::string::npos;
    while (headerEnd == std::string::npos && received.size() < 64 * 1024) {
        const int read = ::recv(client, buffer, sizeof(buffer), 0);
        if (read <= 0) return;
        received.append(buffer, static_cast<size_t>(read));
        headerEnd = received.find("\r\n\r\n");
    }
    if (headerEnd == std::string::npos) return;

    const std::string headers = received.substr(0, headerEnd);
    std::string body = received.substr(headerEnd + 4);

    size_t contentLength = 0;
    const std::string lower = toLower(headers);
    const size_t lengthPos = lower.find("content-length:");
    if (lengthPos != std::string::npos) {
        size_t cursor = lengthPos + std::strlen("content-length:");
        while (cursor < lower.size() && lower[cursor] == ' ') ++cursor;
        contentLength = static_cast<size_t>(std::strtoul(lower.c_str() + cursor, nullptr, 10));
    }
    while (body.size() < contentLength) {
        const int read = ::recv(client, buffer, sizeof(buffer), 0);
        if (read <= 0) break;
        body.append(buffer, static_cast<size_t>(read));
    }
    std::string method;
    std::string path;
    {
        const size_t firstSpace = headers.find(' ');
        const size_t secondSpace = firstSpace == std::string::npos
                                       ? std::string::npos
                                       : headers.find(' ', firstSpace + 1);
        if (firstSpace != std::string::npos) method = headers.substr(0, firstSpace);
        if (firstSpace != std::string::npos && secondSpace != std::string::npos) {
            path = headers.substr(firstSpace + 1, secondSpace - firstSpace - 1);
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        lastMethod_ = method;
        lastPath_ = path;
        lastBody_ = body;
        lastHeaders_ = headers;
    }

    const Response response = nextResponse();
    size_t total = 0;
    for (const auto& chunk : response.chunks) total += chunk.size();

    std::string head = "HTTP/1.1 " + std::to_string(response.status) + " " +
                       reasonPhrase(response.status) + "\r\n";
    head += "Content-Type: " + response.contentType + "\r\n";
    head += "Content-Length: " + std::to_string(total) + "\r\n";
    head += "Connection: close\r\n";
    if (!response.retryAfter.empty()) head += "Retry-After: " + response.retryAfter + "\r\n";
    head += "\r\n";
    if (!sendAll(client, head)) return;
    for (const auto& chunk : response.chunks) {
        if (!sendAll(client, chunk)) return;
        if (response.chunkDelayMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(response.chunkDelayMs));
        }
    }
    ::shutdown(client, SD_SEND);
}

void MockHttpServer::enqueue(Response response) {
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.push_back(std::move(response));
}

void MockHttpServer::setDefault(Response response) {
    std::lock_guard<std::mutex> lock(mutex_);
    default_ = std::move(response);
}

std::string MockHttpServer::lastMethod() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastMethod_;
}
std::string MockHttpServer::lastPath() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastPath_;
}
std::string MockHttpServer::lastBody() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastBody_;
}
std::string MockHttpServer::lastHeaders() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastHeaders_;
}
int MockHttpServer::requestCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return requestCount_;
}
