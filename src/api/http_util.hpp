#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <string>
#include <thread>

#include "api/http.hpp"

namespace api {
namespace detail {

inline constexpr size_t kMaxErrorBody = 4096;
inline constexpr size_t kMaxJsonBody = 32u * 1024u * 1024u;
inline constexpr size_t kMaxErrorSnippet = 1000;
inline constexpr size_t kMaxDebugSnippet = 500;

inline std::string trimTrailingSlash(std::string value) {
    while (!value.empty() && value.back() == '/') value.pop_back();
    return value;
}

inline bool endsWith(const std::string& value, const std::string& suffix) {
    return value.size() >= suffix.size() &&
           value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

inline std::string v1RootFrom(const std::string& baseUrl) {
    const std::string base = trimTrailingSlash(baseUrl);
    if (base.empty()) return {};
    if (endsWith(base, "/v1")) return base;
    return base + "/v1";
}

inline bool statusRetryable(int status) {
    return status == 408 || status == 409 || status == 429 ||
           (status >= 500 && status <= 599);
}

inline bool statusNoStream(int status) {
    return status == 400 || status == 404 || status == 405 || status == 422 ||
           status == 501;
}

inline int delayFor(const std::string& retryAfter, int attempt) {
    if (!retryAfter.empty()) {
        char* end = nullptr;
        const double seconds = std::strtod(retryAfter.c_str(), &end);
        if (end != retryAfter.c_str() && std::isfinite(seconds) && seconds >= 0.0) {
            return static_cast<int>(std::min(10.0, seconds) * 1000.0);
        }
    }
    return std::min(8000, 500 * (1 << std::min(attempt, 4)));
}

inline void sleepMs(int milliseconds) {
    if (milliseconds > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
    }
}

inline std::string httpError(int status, const std::string& body) {
    std::string message = "HTTP " + std::to_string(status);
    if (!body.empty()) {
        message += ": ";
        message += body.substr(0, kMaxErrorSnippet);
    }
    return message;
}

inline bool readStream(HttpStream& stream, std::string& out, size_t limit,
                       std::string& error, size_t maxBytes = kMaxJsonBody) {
    out.clear();
    char buffer[8192];
    while (out.size() < maxBytes) {
        const int read = stream.read(buffer, static_cast<int>(sizeof(buffer)), &error);
        if (read < 0) return false;
        if (read == 0) return true;
        out.append(buffer, static_cast<size_t>(read));
        if (limit != 0 && out.size() >= limit) {
            out.resize(limit);
            return true;
        }
    }
    error = "response body exceeds size limit";
    return false;
}

}  // namespace detail
}  // namespace api
