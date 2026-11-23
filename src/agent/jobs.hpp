#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace agent {

struct JobSnapshot {
    std::string id;
    std::string command;
    std::string status;
    std::string output;
    int exitCode = -1;
    int64_t startedAt = 0;
    int64_t endedAt = 0;
    bool running = false;
    bool outputTruncated = false;
};

class JobManager {
public:
    static JobManager& instance();

    JobManager(const JobManager&) = delete;
    JobManager& operator=(const JobManager&) = delete;

    std::string start(const std::wstring& workingDirectory, const std::wstring& commandLine,
                      const std::string& displayCommand, std::string& error);
    std::vector<JobSnapshot> list() const;
    int runningCount() const;
    bool snapshot(const std::string& id, JobSnapshot& out) const;
    bool kill(const std::string& id, std::string& error);
    void killAll();
    void setCompletionCallback(std::function<void(const JobSnapshot&)> callback);

private:
    JobManager() = default;
    ~JobManager();

    struct Job;
    void notifyCompletion(const std::shared_ptr<Job>& job);
    static void runJob(const std::shared_ptr<Job>& job);
    static void readPipe(void* pipe, const std::shared_ptr<Job>& job);
    static JobSnapshot snapshotJob(const std::shared_ptr<Job>& job);

    mutable std::mutex mutex_;
    std::vector<std::shared_ptr<Job>> jobs_;
    std::function<void(const JobSnapshot&)> completion_;
    int nextId_ = 1;
};

}  // namespace agent
