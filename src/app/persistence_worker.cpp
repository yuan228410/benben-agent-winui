#include "app/persistence_worker.hpp"

#include <exception>
#include <string>
#include <utility>

#include "core/log.hpp"

namespace app {

PersistenceWorker::~PersistenceWorker() { stop(); }

void PersistenceWorker::start() {
    if (worker_.joinable()) return;
    stopping_ = false;
    worker_ = std::thread([this] {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                condition_.wait(lock, [&] {
                    return stopping_ || !queue_.empty();
                });
                if (queue_.empty() && stopping_) break;
                task = std::move(queue_.front());
                queue_.pop_front();
                ++active_;
            }
            try {
                task();
            } catch (const std::exception& exception) {
                core::logWarn(std::string("persistence task failed: ") +
                              exception.what());
            } catch (...) {
                core::logWarn("persistence task failed");
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                --active_;
            }
            condition_.notify_all();
        }
    });
}

void PersistenceWorker::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    condition_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void PersistenceWorker::enqueue(std::function<void()> task) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) return;
        queue_.push_back(std::move(task));
    }
    condition_.notify_one();
}

void PersistenceWorker::flush() {
    std::unique_lock<std::mutex> lock(mutex_);
    condition_.wait(lock, [&] { return queue_.empty() && active_ == 0; });
}

}  // namespace app
