#pragma once

#include <functional>
#include <string>

namespace api {

struct SseEvent {
    std::string event;
    std::string id;
    std::string data;
};

class SseParser {
public:
    using Callback = std::function<void(const SseEvent&)>;

    explicit SseParser(Callback callback);

    // Feeds raw bytes. Returns false and fills error on protocol failure
    // (line too long / buffer limit exceeded).
    bool feed(const char* data, size_t size, std::string* error);
    bool finish(std::string* error);

private:
    bool processLine(const std::string& line, std::string* error);
    void dispatch();

    Callback callback_;
    std::string buffer_;
    std::string event_;
    std::string id_;
    std::string data_;
    bool failed_ = false;
};

}  // namespace api
