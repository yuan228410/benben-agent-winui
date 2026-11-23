#include "agent/jobs.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iterator>
#include <thread>

#include "agent/shell.hpp"

namespace agent {
namespace {

constexpr size_t kRawOutputLimit = 200u * 1024u;
constexpr size_t kSnapshotOutputLimit = 20000;
constexpr size_t kMaxJobs = 30;

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

}  // namespace

struct JobManager::Job {
    std::string id;
    std::string command;
    std::wstring workingDirectory;
    std::wstring commandLine;
    std::mutex mutex;
    HANDLE process = nullptr;
    HANDLE thread = nullptr;
    HANDLE jobObject = nullptr;
    std::thread stdoutThread;
    std::thread stderrThread;
    std::thread worker;
    std::string rawOutput;
    bool outputTruncated = false;
    bool running = true;
    bool killed = false;
    bool killRequested = false;
    int exitCode = -1;
    int64_t startedAt = 0;
    int64_t endedAt = 0;
};

JobManager& JobManager::instance() {
    static JobManager manager;
    return manager;
}

JobManager::~JobManager() { killAll(); }

void JobManager::readPipe(void* pipe, const std::shared_ptr<Job>& job) {
    HANDLE handle = reinterpret_cast<HANDLE>(pipe);
    char buffer[4096];
    DWORD read = 0;
    while (::ReadFile(handle, buffer, sizeof(buffer), &read, nullptr) && read > 0) {
        std::lock_guard<std::mutex> lock(job->mutex);
        if (read >= kRawOutputLimit) {
            job->rawOutput.assign(buffer + read - kRawOutputLimit, kRawOutputLimit);
            job->outputTruncated = true;
        } else {
            if (job->rawOutput.size() + read > kRawOutputLimit) {
                const size_t drop = job->rawOutput.size() + read - kRawOutputLimit;
                job->rawOutput.erase(0, drop);
                job->outputTruncated = true;
            }
            job->rawOutput.append(buffer, read);
        }
    }
    ::CloseHandle(handle);
}

void JobManager::runJob(const std::shared_ptr<Job>& job) {
    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.bInheritHandle = TRUE;

    HANDLE outRead = nullptr;
    HANDLE outWrite = nullptr;
    HANDLE errRead = nullptr;
    HANDLE errWrite = nullptr;
    if (!::CreatePipe(&outRead, &outWrite, &security, 0) ||
        !::CreatePipe(&errRead, &errWrite, &security, 0)) {
        {
            std::lock_guard<std::mutex> lock(job->mutex);
            job->rawOutput = "error: cannot create pipes";
            job->running = false;
            job->exitCode = -1;
            job->endedAt = nowMs();
        }
        JobManager::instance().notifyCompletion(job);
        return;
    }
    ::SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
    ::SetHandleInformation(errRead, HANDLE_FLAG_INHERIT, 0);

    HANDLE nul = ::CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING,
                               0, nullptr);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = nul;
    startup.hStdOutput = outWrite;
    startup.hStdError = errWrite;
    PROCESS_INFORMATION process{};

    std::wstring commandLine = job->commandLine;
    const BOOL created = ::CreateProcessW(
        nullptr, commandLine.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
        job->workingDirectory.empty() ? nullptr : job->workingDirectory.c_str(), &startup,
        &process);
    ::CloseHandle(outWrite);
    ::CloseHandle(errWrite);
    if (nul != INVALID_HANDLE_VALUE) ::CloseHandle(nul);

    if (!created) {
        ::CloseHandle(outRead);
        ::CloseHandle(errRead);
        {
            std::lock_guard<std::mutex> lock(job->mutex);
            job->rawOutput = "error: cannot start process (win32 error " +
                             std::to_string(::GetLastError()) + ")";
            job->running = false;
            job->exitCode = -1;
            job->endedAt = nowMs();
        }
        JobManager::instance().notifyCompletion(job);
        return;
    }

    HANDLE jobObject = ::CreateJobObjectW(nullptr, nullptr);
    if (jobObject != nullptr) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        ::SetInformationJobObject(jobObject, JobObjectExtendedLimitInformation, &limits,
                                  sizeof(limits));
        ::AssignProcessToJobObject(jobObject, process.hProcess);
    }

    {
        std::lock_guard<std::mutex> lock(job->mutex);
        job->process = process.hProcess;
        job->thread = process.hThread;
        job->jobObject = jobObject;
        if (job->killRequested) {
            if (jobObject != nullptr) {
                ::TerminateJobObject(jobObject, 1);
            } else {
                ::TerminateProcess(process.hProcess, 1);
            }
        }
    }

    job->stdoutThread = std::thread(readPipe, outRead, job);
    job->stderrThread = std::thread(readPipe, errRead, job);
    ::ResumeThread(process.hThread);
    ::WaitForSingleObject(process.hProcess, INFINITE);

    job->stdoutThread.join();
    job->stderrThread.join();

    DWORD exitCode = 1;
    ::GetExitCodeProcess(process.hProcess, &exitCode);
    if (jobObject != nullptr) ::CloseHandle(jobObject);
    ::CloseHandle(process.hThread);
    ::CloseHandle(process.hProcess);

    {
        std::lock_guard<std::mutex> lock(job->mutex);
        job->process = nullptr;
        job->thread = nullptr;
        job->jobObject = nullptr;
        job->running = false;
        job->exitCode = static_cast<int>(exitCode);
        job->endedAt = nowMs();
    }
    JobManager::instance().notifyCompletion(job);
}

std::string JobManager::start(const std::wstring& workingDirectory,
                              const std::wstring& commandLine,
                              const std::string& displayCommand, std::string& error) {
    error.clear();
    if (commandLine.empty()) {
        error = "command is empty";
        return {};
    }
    std::vector<std::shared_ptr<Job>> finished;
    std::shared_ptr<Job> job;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        while (jobs_.size() >= kMaxJobs) {
            bool removed = false;
            for (auto it = jobs_.begin(); it != jobs_.end(); ++it) {
                bool running = true;
                {
                    std::lock_guard<std::mutex> jobLock((*it)->mutex);
                    running = (*it)->running;
                }
                if (running) continue;
                finished.push_back(*it);
                jobs_.erase(it);
                removed = true;
                break;
            }
            if (!removed) break;
        }
        if (jobs_.size() >= kMaxJobs) {
            error = "too many background jobs";
            return {};
        }

        job = std::make_shared<Job>();
        job->id = "job-" + std::to_string(nextId_++);
        job->command = displayCommand;
        job->workingDirectory = workingDirectory;
        job->commandLine = commandLine;
        job->startedAt = nowMs();
        jobs_.push_back(job);
        job->worker = std::thread(runJob, job);
    }
    for (const auto& done : finished) {
        if (done->worker.joinable()) done->worker.join();
    }
    return job->id;
}

JobSnapshot JobManager::snapshotJob(const std::shared_ptr<Job>& job) {
    JobSnapshot out;
    std::string raw;
    bool truncated = false;
    {
        std::lock_guard<std::mutex> lock(job->mutex);
        out.id = job->id;
        out.command = job->command;
        out.running = job->running;
        out.exitCode = job->exitCode;
        out.startedAt = job->startedAt;
        out.endedAt = job->endedAt;
        raw = job->rawOutput;
        truncated = job->outputTruncated;
        if (job->running) {
            out.status = "running";
        } else if (job->killed) {
            out.status = "killed";
        } else if (job->exitCode == 0) {
            out.status = "completed";
        } else {
            out.status = "failed";
        }
    }
    std::string text = decodeProcessBytes(raw);
    normalizeProcessText(text);
    out.output = std::move(text);
    out.outputTruncated = truncated;
    if (truncated) {
        if (!out.output.empty() && out.output.back() != '\n') out.output.push_back('\n');
        out.output += "[output truncated]";
    }
    trimProcessOutput(out.output, kSnapshotOutputLimit);
    if (out.output.empty() && !out.running && out.exitCode == 0) {
        out.output = "(no output)";
    }
    return out;
}

void JobManager::setCompletionCallback(
    std::function<void(const JobSnapshot&)> callback) {
    std::lock_guard<std::mutex> lock(mutex_);
    completion_ = std::move(callback);
}

void JobManager::notifyCompletion(const std::shared_ptr<Job>& job) {
    std::function<void(const JobSnapshot&)> callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        callback = completion_;
    }
    if (callback) callback(snapshotJob(job));
}

std::vector<JobSnapshot> JobManager::list() const {
    std::vector<std::shared_ptr<Job>> jobs;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        jobs = jobs_;
    }
    std::vector<JobSnapshot> out;
    out.reserve(jobs.size());
    for (const auto& job : jobs) out.push_back(snapshotJob(job));
    return out;
}

int JobManager::runningCount() const {
    std::vector<std::shared_ptr<Job>> jobs;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        jobs = jobs_;
    }
    int count = 0;
    for (const auto& job : jobs) {
        std::lock_guard<std::mutex> lock(job->mutex);
        if (job->running) ++count;
    }
    return count;
}

bool JobManager::snapshot(const std::string& id, JobSnapshot& out) const {
    std::shared_ptr<Job> job;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& item : jobs_) {
            if (item->id == id) {
                job = item;
                break;
            }
        }
    }
    if (!job) return false;
    out = snapshotJob(job);
    return true;
}

bool JobManager::kill(const std::string& id, std::string& error) {
    error.clear();
    std::shared_ptr<Job> job;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& item : jobs_) {
            if (item->id == id) {
                job = item;
                break;
            }
        }
    }
    if (!job) {
        error = "unknown job: " + id;
        return false;
    }
    std::lock_guard<std::mutex> lock(job->mutex);
    if (!job->running) {
        error = "job is not running: " + id;
        return false;
    }
    job->killed = true;
    job->killRequested = true;
    if (job->jobObject != nullptr) {
        ::TerminateJobObject(job->jobObject, 1);
    } else if (job->process != nullptr) {
        ::TerminateProcess(job->process, 1);
    }
    return true;
}

void JobManager::killAll() {
    std::vector<std::shared_ptr<Job>> jobs;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        jobs.swap(jobs_);
    }
    for (const auto& job : jobs) {
        {
            std::lock_guard<std::mutex> lock(job->mutex);
            job->killRequested = true;
            if (job->running) job->killed = true;
            if (job->jobObject != nullptr) {
                ::TerminateJobObject(job->jobObject, 1);
            } else if (job->process != nullptr) {
                ::TerminateProcess(job->process, 1);
            }
        }
        if (job->worker.joinable()) job->worker.join();
    }
}

}  // namespace agent
