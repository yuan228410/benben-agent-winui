#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace app {

class PersistenceWorker {
public:
    PersistenceWorker() = default;
    ~PersistenceWorker();
    PersistenceWorker(const PersistenceWorker&) = delete;
    PersistenceWorker& operator=(const PersistenceWorker&) = delete;

    void start();
    void stop();
    void enqueue(std::function<void()> task);
    void flush();

private:
    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<std::function<void()>> queue_;
    bool stopping_ = false;
    size_t active_ = 0;
};

}  // namespace app
