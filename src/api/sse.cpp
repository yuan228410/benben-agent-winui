#include "api/sse.hpp"

#include <utility>

namespace api {
namespace {

constexpr size_t kMaxLineBytes = 4 * 1024 * 1024;

std::string trimCarriageReturn(std::string line) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return line;
}

}  // namespace

SseParser::SseParser(Callback callback) : callback_(std::move(callback)) {}

bool SseParser::feed(const char* data, size_t size, std::string* error) {
    if (failed_) return false;
    buffer_.append(data, size);
    size_t start = 0;
    while (true) {
        const size_t newline = buffer_.find('\n', start);
        if (newline == std::string::npos) break;
        const std::string line = buffer_.substr(start, newline - start);
        start = newline + 1;
        if (!processLine(trimCarriageReturn(line), error)) {
            failed_ = true;
            return false;
        }
    }
    buffer_.erase(0, start);
    if (buffer_.size() > kMaxLineBytes) {
        if (error != nullptr) *error = "SSE line exceeds size limit";
        failed_ = true;
        return false;
    }
    return true;
}

bool SseParser::finish(std::string* error) {
    if (failed_) return false;
    if (!buffer_.empty()) {
        const std::string line = trimCarriageReturn(buffer_);
        buffer_.clear();
        if (!processLine(line, error)) {
            failed_ = true;
            return false;
        }
    }
    dispatch();
    return true;
}

bool SseParser::processLine(const std::string& line, std::string* error) {
    (void)error;
    if (line.empty()) {
        dispatch();
        return true;
    }
    if (line.front() == ':') return true;

    const size_t colon = line.find(':');
    const std::string field = colon == std::string::npos ? line : line.substr(0, colon);
    std::string value;
    if (colon != std::string::npos) {
        value = line.substr(colon + 1);
        if (!value.empty() && value.front() == ' ') value.erase(0, 1);
    }

    if (field == "data") {
        if (!data_.empty()) data_.push_back('\n');
        data_ += value;
    } else if (field == "event") {
        event_ = value;
    } else if (field == "id") {
        id_ = value;
    }
    return true;
}

void SseParser::dispatch() {
    if (data_.empty()) {
        event_.clear();
        id_.clear();
        return;
    }
    SseEvent event;
    event.event = std::move(event_);
    event.id = std::move(id_);
    event.data = std::move(data_);
    event_.clear();
    id_.clear();
    data_.clear();
    if (callback_) callback_(event);
}

}  // namespace api
