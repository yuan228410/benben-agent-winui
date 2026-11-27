#include <windows.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "agent/checkpoints.hpp"
#include "agent/image_input.hpp"
#include "agent/jobs.hpp"
#include "agent/memory.hpp"
#include "agent/remote_workspace.hpp"
#include "agent/repo_map.hpp"
#include "agent/shell.hpp"
#include "agent/skills.hpp"
#include "agent/ssh.hpp"
#include "agent/subagent_tools.hpp"
#include "agent/tool_packs.hpp"
#include "agent/tools.hpp"
#include "agent/workspace.hpp"
#include "app/agent_tool_runner.hpp"
#include "app/approval.hpp"
#include "core/strings.hpp"
#include "core/utf8.hpp"
#include "domain/approval.hpp"
#include "platform/win/desktop_control.hpp"
#include "platform/win/winhttp_transport.hpp"

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at line " << __LINE__ << ": "           \
                      << #condition << "\n";                                   \
            return 1;                                                          \
        }                                                                      \
    } while (false)

void cleanupDirectory(const std::filesystem::path& path) {
    for (int attempt = 0; attempt < 6; ++attempt) {
        std::error_code error;
        std::filesystem::remove_all(path, error);
        if (!error) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

std::wstring tempDir(const wchar_t* prefix) {
    wchar_t buffer[MAX_PATH];
    ::GetTempPathW(MAX_PATH, buffer);
    const std::wstring path =
        std::wstring(buffer) + prefix + std::to_wstring(::GetCurrentProcessId());
    cleanupDirectory(std::filesystem::path(path));
    std::filesystem::create_directories(std::filesystem::path(path));
    return path;
}

class FakeSubagentGateway final : public agent::SubagentGateway {
public:
    bool available() const override { return true; }
    bool delegateAvailable() const override { return false; }
    bool visionAvailable() const override { return true; }
    bool inspectImage(const domain::ImageInspectRequest& request,
                      const domain::SubagentParentContext&, std::atomic<bool>*,
                      std::string& report, std::string& error) override {
        if (request.question.empty()) {
            error = "question is required";
            return false;
        }
        report = "vision report: " + request.question + " (" +
                 std::to_string(request.paths.size()) + " images)";
        return true;
    }
    std::string delegate(const domain::SubagentRequest&,
                         const domain::SubagentParentContext&,
                         std::string&) override {
        return {};
    }
    bool wait(const std::string&, const std::vector<std::string>&, int,
              std::vector<domain::SubagentSnapshot>&, std::string&) override {
        return true;
    }
    std::vector<domain::SubagentSnapshot> list(const std::string&) const override {
        return {};
    }
    bool hasUnconsumed(const std::string&) const override { return false; }
    bool cancel(const std::string&, std::string&) override { return false; }
};

int testWorkspace() {
    const std::wstring root = tempDir(L"benben-ws-test-");
    agent::Workspace workspace(root);
    std::string error;
    CHECK(!workspace.writeFile("sub/hello.txt", "hello world\nsecond line", error).empty());
    CHECK(error.empty());
    const std::string read = workspace.readFile("sub/hello.txt", 1, 10, error);
    CHECK(read.find("1 | hello world") != std::string::npos);
    CHECK(read.find("2 | second line") != std::string::npos);
    CHECK(workspace.editFile("sub/hello.txt", "hello", "HELLO", false, error).find(
              "replaced 1") != std::string::npos);
    CHECK(workspace.readFile("sub/hello.txt", 1, 10, error).find("HELLO world") !=
          std::string::npos);
    CHECK(!workspace.writeFile("sub/crlf.txt", "one\r\ntwo\r\n", error).empty());
    CHECK(workspace.editFile("sub/crlf.txt", "one\ntwo", "ONE\nTWO", false, error)
              .find("replaced 1") != std::string::npos);
    {
        std::ifstream input(std::filesystem::path(root) / L"sub" / L"crlf.txt",
                            std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(input)),
                          std::istreambuf_iterator<char>());
        CHECK(bytes.find("ONE\r\nTWO\r\n") != std::string::npos);
    }
    error.clear();
    CHECK(workspace.editFile("sub/crlf.txt", "missing\ntext", "x", false, error)
              .empty());
    CHECK(error.find("file line endings") != std::string::npos);
    CHECK(workspace.listDir("sub", error).find("hello.txt") != std::string::npos);
    CHECK(workspace.search("HELLO", ".", "*.txt", 10, false, error).find("sub/hello.txt") !=
          std::string::npos);
    CHECK(workspace.glob("**/*.txt", ".", error).find("sub/hello.txt") != std::string::npos);
    const std::vector<std::string> indexed = {"sub/hello.txt"};
    CHECK(workspace.search("HELLO", ".", "*.txt", 10, false, error, {},
                           &indexed)
              .find("sub/hello.txt") != std::string::npos);
    CHECK(workspace.glob("**/*.txt", "sub", error, {}, &indexed).find("sub/hello.txt") !=
          std::string::npos);
    CHECK(!workspace.writeFile("sub/context.txt", "a\nb\nHELLO\nc\nd\n", error).empty());
    const std::string withContext =
        workspace.search("HELLO", ".", "*.txt", 10, false, error, {}, nullptr, 1);
    CHECK(withContext.find("sub/context.txt:2: b") != std::string::npos);
    CHECK(withContext.find("sub/context.txt:3: HELLO") != std::string::npos);
    CHECK(withContext.find("sub/context.txt:4: c") != std::string::npos);
    CHECK(agent::buildLocalRepoMap(workspace, 20).find("sub/hello.txt") !=
          std::string::npos);

    CHECK(workspace.readFile("../escape", 1, 10, error).empty());
    CHECK(!error.empty());

    agent::Progress expired;
    expired.deadline = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    CHECK(workspace.listDir(".", error, expired).empty());
    CHECK(error.find("timed out") != std::string::npos);

    cleanupDirectory(std::filesystem::path(root));
    return 0;
}

int testLoadSkill() {
    const std::wstring root = tempDir(L"benben-skill-tool-");
    const std::filesystem::path skillDir =
        std::filesystem::path(root) / ".agents" / "skills" / "hello";
    std::filesystem::create_directories(skillDir);
    {
        std::ofstream out(skillDir / "SKILL.md", std::ios::binary);
        out << "---\nname: hello-skill\ndescription: Say hello.\n---\n\nDo it.\n";
    }
    agent::Workspace workspace(root);
    agent::SkillCatalog catalog;
    catalog.discover(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{workspace, shell, cancelled,
                               std::chrono::steady_clock::time_point::max(), &catalog};
    const agent::ToolResult result = agent::ToolRegistry::instance().execute(
        "load_skill", R"({"name":"hello-skill"})", context);
    CHECK(result.ok);
    CHECK(result.content.find("Say hello") != std::string::npos);
    CHECK(result.content.find("Do it") != std::string::npos);
    const agent::ToolResult missing = agent::ToolRegistry::instance().execute(
        "load_skill", R"({"name":"missing"})", context);
    CHECK(!missing.ok);
    cleanupDirectory(std::filesystem::path(root));
    return 0;
}

int testBackgroundJobs() {
    const std::wstring root = tempDir(L"benben-job-test-");
    agent::ShellService shell;
    std::string error;
    std::atomic<int> completed{0};
    agent::JobManager::instance().setCompletionCallback(
        [&completed](const agent::JobSnapshot&) { ++completed; });
    const std::string quick = shell.startBackground(root, "echo hello", error);
    CHECK(!quick.empty());
    CHECK(error.empty());
    agent::JobSnapshot job;
    for (int i = 0; i < 50; ++i) {
        if (!agent::JobManager::instance().snapshot(quick, job)) break;
        if (!job.running) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK(!job.running);
    CHECK(job.output.find("hello") != std::string::npos);
    CHECK(job.status == "completed");
    for (int i = 0; i < 20 && completed.load() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK(completed.load() >= 1);

    std::string command;
    if (shell.kind() == "cmd") {
        command = "ping -n 10 127.0.0.1 >nul";
    } else if (shell.kind() == "git-bash") {
        command = "sleep 10";
    } else {
        command = "Start-Sleep -Seconds 10";
    }
    const std::string longJob = shell.startBackground(root, command, error);
    CHECK(!longJob.empty());
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(agent::JobManager::instance().kill(longJob, error));
    for (int i = 0; i < 50; ++i) {
        if (!agent::JobManager::instance().snapshot(longJob, job)) break;
        if (!job.running) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK(!job.running);
    CHECK(job.status == "killed");
    agent::JobManager::instance().setCompletionCallback({});
    cleanupDirectory(std::filesystem::path(root));
    return 0;
}


int testJobLimit() {
    const std::wstring root = tempDir(L"benben-job-limit-");
    agent::ShellService shell;
    agent::JobManager::instance().killAll();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    std::string command;
    if (shell.kind() == "cmd") {
        command = "ping -n 20 127.0.0.1 >nul";
    } else if (shell.kind() == "git-bash") {
        command = "sleep 20";
    } else {
        command = "Start-Sleep -Seconds 20";
    }
    std::string error;
    for (int i = 0; i < 30; ++i) {
        const std::string id = shell.startBackground(root, command, error);
        CHECK(!id.empty());
    }
    const std::string rejected = shell.startBackground(root, command, error);
    CHECK(rejected.empty());
    CHECK(error.find("too many background jobs") != std::string::npos);
    agent::JobManager::instance().killAll();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    cleanupDirectory(std::filesystem::path(root));
    return 0;
}
int testJobTools() {
    const std::wstring root = tempDir(L"benben-job-tool-");
    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{workspace, shell, cancelled,
                               std::chrono::steady_clock::time_point::max(), nullptr};
    const agent::ToolResult started = agent::ToolRegistry::instance().execute(
        "run_command",
        R"({"command":"echo tool-hello","timeout_seconds":5,"run_in_background":true})",
        context);
    CHECK(started.ok);
    const std::string marker = "job started: ";
    const size_t pos = started.content.find(marker);
    CHECK(pos != std::string::npos);
    const std::string jobId =
        started.content.substr(pos + marker.size(),
                               started.content.find('\n', pos) - (pos + marker.size()));
    CHECK(!jobId.empty());

    const std::string jobArgs = "{\"job_id\":\"" + jobId + "\"}";
    agent::ToolResult output;
    for (int i = 0; i < 50; ++i) {
        output = agent::ToolRegistry::instance().execute("job_output", jobArgs, context);
        if (output.content.find("status: running") == std::string::npos) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK(output.ok);
    CHECK(output.content.find("tool-hello") != std::string::npos);
    CHECK(output.content.find("status: completed") != std::string::npos);
    CHECK(output.content.find("output_bytes: ") != std::string::npos);
    const std::string offsetArgs =
        "{\"job_id\":\"" + jobId + "\",\"offset\":999999}";
    const agent::ToolResult offsetOutput =
        agent::ToolRegistry::instance().execute("job_output", offsetArgs, context);
    CHECK(offsetOutput.ok);
    CHECK(offsetOutput.content.find("(no output yet)") != std::string::npos);

    std::string command;
    if (shell.kind() == "cmd") {
        command = "ping -n 10 127.0.0.1 >nul";
    } else if (shell.kind() == "git-bash") {
        command = "sleep 10";
    } else {
        command = "Start-Sleep -Seconds 10";
    }
    const std::string longArgs =
        "{\"command\":\"" + command + "\",\"timeout_seconds\":5,\"run_in_background\":true}";
    const agent::ToolResult longStarted =
        agent::ToolRegistry::instance().execute("run_command", longArgs, context);
    CHECK(longStarted.ok);
    const size_t longPos = longStarted.content.find(marker);
    CHECK(longPos != std::string::npos);
    const std::string longId =
        longStarted.content.substr(longPos + marker.size(),
                                   longStarted.content.find('\n', longPos) -
                                       (longPos + marker.size()));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const std::string killArgs = "{\"job_id\":\"" + longId + "\"}";
    const agent::ToolResult killed =
        agent::ToolRegistry::instance().execute("kill_job", killArgs, context);
    CHECK(killed.ok);
    for (int i = 0; i < 50; ++i) {
        agent::JobSnapshot snapshot;
        if (agent::JobManager::instance().snapshot(longId, snapshot) &&
            !snapshot.running) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    agent::JobSnapshot snapshot;
    CHECK(agent::JobManager::instance().snapshot(longId, snapshot));
    CHECK(!snapshot.running);
    CHECK(snapshot.status == "killed");
    cleanupDirectory(std::filesystem::path(root));
    return 0;
}

int testMemoryTools() {
    const std::wstring appData = tempDir(L"benben-memory-tool-");
    const std::wstring root = tempDir(L"benben-memory-tool-ws-");
    agent::Workspace workspace(root);
    agent::ShellService shell;
    agent::MemoryStore memory(appData);
    memory.reload(root);
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{workspace, shell, cancelled,
                               std::chrono::steady_clock::time_point::max(), nullptr,
                               &memory};
    const agent::ToolResult saved = agent::ToolRegistry::instance().execute(
        "save_memory", R"({"content":"User likes tea."})", context);
    CHECK(saved.ok);
    CHECK(saved.content.find("saved") != std::string::npos);
    const agent::ToolResult found = agent::ToolRegistry::instance().execute(
        "search_memory", R"({"query":"tea"})", context);
    CHECK(found.ok);
    CHECK(found.content.find("tea") != std::string::npos);
    cleanupDirectory(std::filesystem::path(appData));
    cleanupDirectory(std::filesystem::path(root));
    return 0;
}

int testShellTimeout() {
    agent::ShellService shell;
    CHECK(!shell.availableShells().empty());
    std::atomic<bool> cancelled{false};
    std::string command;
    if (shell.kind() == "cmd") {
        command = "ping -n 6 127.0.0.1 >nul";
    } else if (shell.kind() == "git-bash") {
        command = "sleep 5";
    } else {
        command = "Start-Sleep -Seconds 5";
    }
    const auto start = std::chrono::steady_clock::now();
    const agent::ShellResult result =
        shell.run(std::filesystem::path(L"C:\\").wstring(), command, 1, cancelled);
    const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();
    CHECK(result.timedOut);
    CHECK(elapsed < 5);

    const agent::ShellResult echo =
        shell.runProgram(std::filesystem::path(L"C:\\").wstring(), "cmd.exe",
                         {"/d", "/s", "/c", "echo shell-ok"}, 10, cancelled);
    CHECK(echo.output.find("shell-ok") != std::string::npos);
    return 0;
}

int testLocalPathTools() {
    const std::wstring root = tempDir(L"benben-path-tools-");
    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{
        workspace, shell, cancelled,
        std::chrono::steady_clock::now() + std::chrono::seconds(30)};
    agent::ToolRegistry& registry = agent::ToolRegistry::instance();
    CHECK(registry.find("read_file").has_value());
    CHECK(registry.find("read_file")->category == "文件与归档");
    CHECK(registry.find("run_command")->category == "命令与任务");
    CHECK(registry.find("ssh_exec")->category == "远程运维");
    CHECK(registry.find("http_fetch")->category == "网络");
    std::string error;
    CHECK(!workspace.writeFile("src/a.txt", "alpha", error).empty());

    const agent::ToolResult info =
        registry.execute("file_info", R"({"path":"src/a.txt"})", context);
    CHECK(info.ok);
    CHECK(info.content.find("type: file") != std::string::npos);
    CHECK(info.content.find("size: 5 bytes") != std::string::npos);

    const agent::ToolResult copied = registry.execute(
        "copy_path", R"({"from":"src/a.txt","to":"dst/b.txt"})", context);
    CHECK(copied.ok);
    CHECK(workspace.readFile("dst/b.txt", 1, 10, error).find("alpha") !=
          std::string::npos);

    const agent::ToolResult readMany = registry.execute(
        "read_files", R"({"paths":["src/a.txt","dst/b.txt"],"limit":5})", context);
    CHECK(readMany.ok);
    CHECK(readMany.content.find("===== src/a.txt =====") != std::string::npos);
    CHECK(readMany.content.find("alpha") != std::string::npos);

    const agent::ToolResult moved = registry.execute(
        "move_path", R"({"from":"dst/b.txt","to":"dst/c.txt"})", context);
    CHECK(moved.ok);
    CHECK(workspace.readFile("dst/c.txt", 1, 10, error).find("alpha") !=
          std::string::npos);
    CHECK(workspace.readFile("dst/b.txt", 1, 10, error).empty());

    CHECK(!registry.execute("delete_path", R"({"path":"src"})", context).ok);
    const agent::ToolResult recursivelyDeleted = registry.execute(
        "delete_path", R"({"path":"src","recursive":true})", context);
    CHECK(recursivelyDeleted.ok);
    CHECK(workspace.readFile("src/a.txt", 1, 10, error).empty());
    CHECK(!registry.execute("delete_path", R"({"path":"."})", context).ok);
    CHECK(!registry.execute(
                 "copy_path", R"({"from":"../escape","to":"dst/escape"})", context)
               .ok);

    cleanupDirectory(std::filesystem::path(root));
    return 0;
}

int testHttpFetchGuards() {
    const std::wstring root = tempDir(L"benben-http-guard-");
    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{
        workspace, shell, cancelled,
        std::chrono::steady_clock::now() + std::chrono::seconds(30)};
    agent::ToolRegistry& registry = agent::ToolRegistry::instance();

    const agent::ToolResult loopback =
        registry.execute("http_fetch", R"({"url":"http://127.0.0.1/"})", context);
    CHECK(!loopback.ok);
    CHECK(loopback.content.find("not allowed") != std::string::npos);
    const agent::ToolResult localhost =
        registry.execute("http_fetch", R"({"url":"https://localhost/"})", context);
    CHECK(!localhost.ok);
    const agent::ToolResult scheme =
        registry.execute("http_fetch", R"({"url":"file:///C:/"})", context);
    CHECK(!scheme.ok);

    cleanupDirectory(std::filesystem::path(root));
    return 0;
}

int testArchiveExtract() {
    const std::wstring root = tempDir(L"benben-archive-tool-");
    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{
        workspace, shell, cancelled,
        std::chrono::steady_clock::now() + std::chrono::seconds(60)};
    std::string error;
    CHECK(!workspace.writeFile("pack/hello.txt", "hello archive", error).empty());

    const std::wstring command =
        L"Compress-Archive -LiteralPath '" + root + L"\\pack' -DestinationPath '" +
        root + L"\\sample.zip' -Force";
    const agent::ShellResult prepared = shell.runProgram(
        root, "powershell.exe",
        {"-NoProfile", "-NonInteractive", "-Command", core::toUtf8(command)}, 30,
        cancelled);
    CHECK(prepared.exitCode == 0);

    const agent::ToolResult extracted = agent::ToolRegistry::instance().execute(
        "archive_extract",
        R"({"archive":"sample.zip","destination":"out"})", context);
    if (!extracted.ok) std::cerr << extracted.content << "\n";
    CHECK(extracted.ok);
    const std::string read = workspace.readFile("out/pack/hello.txt", 1, 10, error);
    CHECK(read.find("hello archive") != std::string::npos);

    cleanupDirectory(std::filesystem::path(root));
    return 0;
}

int testGitTools() {
    const std::wstring root = tempDir(L"benben-git-tools-");
    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{
        workspace, shell, cancelled,
        std::chrono::steady_clock::now() + std::chrono::seconds(30)};
    const auto runGit = [&](const std::vector<std::string>& args) {
        return shell.runProgram(root, "git", args, 10, cancelled);
    };
    if (runGit({"--version"}).exitCode != 0) {
        std::error_code cleanup;
        std::filesystem::remove_all(std::filesystem::path(root), cleanup);
        return 0;
    }
    CHECK(runGit({"init"}).exitCode == 0);
    CHECK(runGit({"config", "user.email", "test@example.com"}).exitCode == 0);
    CHECK(runGit({"config", "user.name", "Test"}).exitCode == 0);
    std::string error;
    CHECK(!workspace.writeFile("a.txt", "one\n", error).empty());
    const agent::ToolResult status =
        agent::ToolRegistry::instance().execute("git_status", "{}", context);
    CHECK(status.ok);
    CHECK(status.content.find("a.txt") != std::string::npos);
    CHECK(runGit({"add", "a.txt"}).exitCode == 0);
    agent::ToolResult diff;
    for (int attempt = 0; attempt < 3; ++attempt) {
        diff = agent::ToolRegistry::instance().execute(
            "git_diff", R"({"staged":true,"stat":true})", context);
        if (diff.ok && diff.content.find("a.txt") != std::string::npos) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    CHECK(diff.ok);
    CHECK(diff.content.find("a.txt") != std::string::npos);
    CHECK(runGit({"commit", "-m", "add a"}).exitCode == 0);
    const agent::ToolResult log =
        agent::ToolRegistry::instance().execute("git_log", R"({"limit":5})", context);
    CHECK(log.ok);
    CHECK(log.content.find("add a") != std::string::npos);
    const agent::ToolResult show =
        agent::ToolRegistry::instance().execute("git_show", R"({"stat":true})", context);
    CHECK(show.ok);
    CHECK(show.content.find("add a") != std::string::npos);
    const agent::ToolResult blame = agent::ToolRegistry::instance().execute(
        "git_blame", R"({"path":"a.txt"})", context);
    CHECK(blame.ok);
    CHECK(blame.content.find("Test") != std::string::npos);
    CHECK(!workspace.writeFile("CMakeLists.txt", "project(test)\n", error).empty());
    const agent::ToolResult project =
        agent::ToolRegistry::instance().execute("project_info", "{}", context);
    CHECK(project.ok);
    CHECK(project.content.find("cmake") != std::string::npos);
    CHECK(project.content.find("cmake --build build") != std::string::npos);
    std::error_code cleanup;
    std::filesystem::remove_all(std::filesystem::path(root), cleanup);
    return 0;
}

int testGitAwareSearch() {
    const std::wstring root = tempDir(L"benben-git-search-");
    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{
        workspace, shell, cancelled,
        std::chrono::steady_clock::now() + std::chrono::seconds(30)};
    const auto runGit = [&](const std::vector<std::string>& args) {
        return shell.runProgram(root, "git", args, 10, cancelled);
    };
    if (runGit({"--version"}).exitCode != 0) {
        std::error_code cleanup;
        std::filesystem::remove_all(std::filesystem::path(root), cleanup);
        return 0;
    }
    CHECK(runGit({"init"}).exitCode == 0);
    std::string error;
    CHECK(!workspace.writeFile("tracked.txt", "needle\n", error).empty());
    CHECK(!workspace.writeFile("ignored.txt", "needle\n", error).empty());
    CHECK(!workspace.writeFile(".gitignore", "ignored.txt\n", error).empty());
    const agent::ToolResult search = agent::ToolRegistry::instance().execute(
        "search", R"({"pattern":"needle"})", context);
    CHECK(search.ok);
    CHECK(search.content.find("tracked.txt") != std::string::npos);
    CHECK(search.content.find("ignored.txt") == std::string::npos);
    const agent::ToolResult glob = agent::ToolRegistry::instance().execute(
        "glob", R"({"pattern":"*.txt"})", context);
    CHECK(glob.ok);
    CHECK(glob.content.find("tracked.txt") != std::string::npos);
    CHECK(glob.content.find("ignored.txt") == std::string::npos);
    std::error_code cleanup;
    std::filesystem::remove_all(std::filesystem::path(root), cleanup);
    return 0;
}

int testProfessionalTools() {
    const std::wstring root = tempDir(L"benben-professional-tools-");
    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{
        workspace, shell, cancelled,
        std::chrono::steady_clock::now() + std::chrono::seconds(30)};
    std::string error;
    CHECK(!workspace.writeFile("people.csv",
                               "name,city,score\nAlice,Shanghai,90\nBob,Beijing,80\n",
                               error)
               .empty());
    const agent::ToolResult csv = agent::ToolRegistry::instance().execute(
        "csv_query", R"({"path":"people.csv","columns":"name,score","contains":"shang"})",
        context);
    CHECK(csv.ok);
    CHECK(csv.content.find("Alice") != std::string::npos);
    CHECK(csv.content.find("Bob") == std::string::npos);
    CHECK(!workspace.writeFile(
               "calendar.ics",
               "BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nDTSTART:20260101T100000Z\r\n"
               "DTEND:20260101T110000Z\r\nSUMMARY:Team sync\r\nLOCATION:Room A\r\n"
               "END:VEVENT\r\nEND:VCALENDAR\r\n",
               error)
               .empty());
    const agent::ToolResult ics = agent::ToolRegistry::instance().execute(
        "ics_agenda",
        R"({"path":"calendar.ics","from":"2026-01-01","to":"2026-01-02"})",
        context);
    CHECK(ics.ok);
    CHECK(ics.content.find("Team sync") != std::string::npos);
    const agent::ToolResult screenshot = agent::ToolRegistry::instance().execute(
        "screenshot", R"({"path":"shot.png"})", context);
    if (!screenshot.ok) std::cerr << screenshot.content << "\n";
    CHECK(screenshot.ok);
    CHECK(std::filesystem::is_regular_file(std::filesystem::path(root) / "shot.png"));
    const agent::ToolResult verified = agent::ToolRegistry::instance().execute(
        "verify", R"({"command":"echo verify-ok","kind":"build"})", context);
    if (!verified.ok) std::cerr << verified.content << "\n";
    CHECK(verified.ok);
    CHECK(verified.content.find("verify-ok") != std::string::npos);
    const agent::ToolResult diagnostics = agent::ToolRegistry::instance().execute(
        "diagnostics",
        R"({"command":"echo a.cpp:1:2: error: sample diagnosis"})", context);
    if (!diagnostics.ok) std::cerr << diagnostics.content << "\n";
    CHECK(diagnostics.ok);
    CHECK(diagnostics.content.find("a.cpp:1:2: error") != std::string::npos);

    domain::PersonaToolPolicy core;
    core.enabledToolPacks = {"core"};
    const auto coreSchemas = agent::schemasForPolicy(core);
    const auto hasTool = [](const std::vector<domain::ToolSpec>& schemas,
                            const std::string& name) {
        return std::any_of(schemas.begin(), schemas.end(),
                           [&](const domain::ToolSpec& schema) {
                               return schema.name == name;
                           });
    };
    CHECK(hasTool(coreSchemas, "list_dir"));
    CHECK(hasTool(coreSchemas, "read_files"));
    CHECK(!hasTool(coreSchemas, "git_log"));
    CHECK(!hasTool(coreSchemas, "ssh_inspect"));
    core.enabledToolPacks.push_back("coding");
    const auto codingSchemas = agent::schemasForPolicy(core);
    CHECK(hasTool(codingSchemas, "git_log"));
    CHECK(hasTool(codingSchemas, "verify"));
    CHECK(hasTool(codingSchemas, "diagnostics"));
    CHECK(!hasTool(codingSchemas, "ssh_inspect"));
    core.enabledToolPacks.push_back("ops");
    const auto opsSchemas = agent::schemasForPolicy(core);
    CHECK(!hasTool(opsSchemas, "ssh_inspect"));
    core.enabledToolPacks.push_back("remote");
    const auto remoteSchemas = agent::schemasForPolicy(core);
    CHECK(hasTool(remoteSchemas, "ssh_inspect"));
    CHECK(hasTool(remoteSchemas, "ssh_exec"));
    core.allowedTools = {"clipboard_write"};
    const auto explicitSchemas = agent::schemasForPolicy(core);
    CHECK(hasTool(explicitSchemas, "clipboard_write"));
    CHECK(!hasTool(explicitSchemas, "list_dir"));
    const auto ops = agent::ToolRegistry::instance().find("ssh_inspect");
    CHECK(ops.has_value());
    CHECK(ops->pack == "remote");
    CHECK(ops->needsApproval);
    CHECK(agent::ToolRegistry::instance().find("ssh_exec")->pack == "remote");
    CHECK(agent::ToolRegistry::instance().find("ssh_port_forward")->pack ==
          "remote");
    CHECK(agent::ToolRegistry::instance().find("screenshot")->pack == "life");

    agent::SshManager remoteSsh;
    agent::RemoteWorkspace remote(remoteSsh, "host", "/repo");
    std::string remotePath;
    std::string remoteError;
    CHECK(remote.resolve("src/main.cpp", remotePath, remoteError));
    CHECK(remotePath == "/repo/src/main.cpp");
    CHECK(remote.resolve("/repo/docs/readme.md", remotePath, remoteError));
    CHECK(remotePath == "/repo/docs/readme.md");
    CHECK(!remote.resolve("../etc/passwd", remotePath, remoteError));
    CHECK(!remote.resolve("/etc/passwd", remotePath, remoteError));
    CHECK(!remote.resolve("src/../../etc", remotePath, remoteError));
    CHECK(agent::posixQuote("a'b") == "'a'\\''b'");

    cleanupDirectory(std::filesystem::path(root));
    return 0;
}

int testImageInput() {
    const std::wstring root = tempDir(L"benben-image-input-");
    const std::filesystem::path workspace(root);
    const std::filesystem::path image = workspace / L"shot.png";
    {
        std::ofstream out(image, std::ios::binary | std::ios::trunc);
        out << "PNG";
    }
    std::string dataUrl;
    std::string error;
    CHECK(agent::imageFileToDataUrl(image, dataUrl, error));
    CHECK(dataUrl.rfind("data:image/png;base64,", 0) == 0);
    std::vector<std::string> images;
    CHECK(agent::loadImageInputs({"shot.png"}, core::toUtf8(root), "", images, error));
    CHECK(images.size() == 1);

    const std::filesystem::path scratch = workspace / L"scratch";
    std::filesystem::create_directories(scratch);
    {
        std::ofstream out(scratch / L"shot.jpg", std::ios::binary | std::ios::trunc);
        out << "JPG";
    }
    CHECK(agent::loadImageInputs({"shot.jpg"}, core::toUtf8(root),
                                 core::toUtf8(scratch.wstring()), images, error));
    CHECK(images.size() == 1);
    CHECK(images[0].rfind("data:image/jpeg;base64,", 0) == 0);

    const std::filesystem::path outside =
        workspace.parent_path() /
        (L"benben-image-outside-" + std::to_wstring(::GetCurrentProcessId()) + L".png");
    {
        std::ofstream out(outside, std::ios::binary | std::ios::trunc);
        out << "PNG";
    }
    CHECK(!agent::loadImageInputs({core::toUtf8(outside.wstring())}, core::toUtf8(root),
                                  core::toUtf8(scratch.wstring()), images, error));
    std::error_code cleanup;
    std::filesystem::remove(outside, cleanup);
    cleanupDirectory(workspace);
    return 0;
}

int testVisionTool() {
    const std::wstring root = tempDir(L"benben-vision-tool-");
    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{
        workspace, shell, cancelled,
        std::chrono::steady_clock::now() + std::chrono::seconds(30)};
    context.scratchRoot = std::filesystem::path(root) / "scratch";
    FakeSubagentGateway gateway;
    agent::registerSubagentTools(agent::ToolRegistry::instance(), &gateway);
    CHECK(agent::ToolRegistry::instance().find("inspect_image").has_value());
    CHECK(!agent::ToolRegistry::instance().find("delegate").has_value());
    domain::SubagentParentContext parent;
    parent.sessionId = "session";
    parent.workspacePath = core::toUtf8(root);
    context.subagents = &gateway;
    context.subagentParent = &parent;

    const agent::ToolResult result = agent::ToolRegistry::instance().execute(
        "inspect_image",
        R"({"paths":["shot.png"],"question":"read errors"})", context);
    CHECK(result.ok);
    CHECK(result.content.find("read errors") != std::string::npos);
    CHECK(result.content.find("1 images") != std::string::npos);

    const agent::ToolResult tooMany = agent::ToolRegistry::instance().execute(
        "inspect_image",
        R"({"paths":["1.png","2.png","3.png","4.png","5.png"],"question":"read"})",
        context);
    CHECK(!tooMany.ok);
    const agent::ToolResult missingQuestion = agent::ToolRegistry::instance().execute(
        "inspect_image", R"({"paths":["shot.png"]})", context);
    CHECK(!missingQuestion.ok);

    agent::ToolRegistry::instance().removeSource("subagent");
    cleanupDirectory(std::filesystem::path(root));
    return 0;
}

int testPlanTools() {
    const std::wstring root = tempDir(L"benben-plan-tools-");
    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{
        workspace, shell, cancelled,
        std::chrono::steady_clock::now() + std::chrono::seconds(30)};
    context.scratchRoot = std::filesystem::path(root) / "scratch";
    domain::TodoList todos;
    context.todos = &todos;
    int updates = 0;
    context.onTodosChanged = [&](const domain::TodoList&) { ++updates; };

    const agent::ToolResult invalid = agent::ToolRegistry::instance().execute(
        "todo_write",
        R"({"items":[{"content":"finish","status":"completed"}]})", context);
    CHECK(!invalid.ok);
    CHECK(invalid.content.find("evidence") != std::string::npos);

    const agent::ToolResult valid = agent::ToolRegistry::instance().execute(
        "todo_write",
        R"({"summary":"test","items":[{"content":"inspect","status":"pending"},{"content":"verify","status":"completed","evidence":"build ok"}]})",
        context);
    CHECK(valid.ok);
    CHECK(updates == 1);
    CHECK(todos.summary == "test");
    CHECK(todos.items.size() == 2);
    CHECK(todos.items[1].evidence == "build ok");

    const agent::ToolResult write = agent::ToolRegistry::instance().execute(
        "scratch_file",
        R"({"action":"write","path":"notes/a.txt","content":"hello"})", context);
    CHECK(write.ok);
    const agent::ToolResult read = agent::ToolRegistry::instance().execute(
        "scratch_file", R"({"action":"read","path":"notes/a.txt"})", context);
    CHECK(read.ok);
    CHECK(read.content.find("hello") != std::string::npos);
    const agent::ToolResult escape = agent::ToolRegistry::instance().execute(
        "scratch_file",
        R"({"action":"write","path":"../escape.txt","content":"bad"})", context);
    CHECK(!escape.ok);
    CHECK(!std::filesystem::exists(std::filesystem::path(root) / "escape.txt"));
    const agent::ToolResult cleanup = agent::ToolRegistry::instance().execute(
        "scratch_file", R"({"action":"cleanup"})", context);
    CHECK(cleanup.ok);
    CHECK(!std::filesystem::exists(context.scratchRoot / "notes" / "a.txt"));

    domain::PersonaToolPolicy planPolicy;
    planPolicy.planModeTools = {"read_file", "todo_write", "scratch_file"};
    const auto planSchemas = agent::schemasForPolicy(
        agent::policyForChatMode(planPolicy, domain::ChatMode::Plan));
    const auto hasTool = [](const std::vector<domain::ToolSpec>& schemas,
                            const std::string& name) {
        return std::any_of(schemas.begin(), schemas.end(),
                           [&](const domain::ToolSpec& schema) {
                               return schema.name == name;
                           });
    };
    CHECK(hasTool(planSchemas, "read_file"));
    CHECK(hasTool(planSchemas, "todo_write"));
    CHECK(hasTool(planSchemas, "scratch_file"));
    CHECK(!hasTool(planSchemas, "run_command"));
    CHECK(!hasTool(planSchemas, "write_file"));

    cleanupDirectory(std::filesystem::path(root));
    return 0;
}

int testDateTimeTool() {
    const std::wstring root = tempDir(L"benben-datetime-tool-");
    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{
        workspace, shell, cancelled,
        std::chrono::steady_clock::now() + std::chrono::seconds(30)};
    CHECK(agent::ToolRegistry::instance().find("current_datetime").has_value());
    CHECK(agent::ToolRegistry::instance().find("current_datetime")->category ==
          "系统");
    const agent::ToolResult result =
        agent::ToolRegistry::instance().execute("current_datetime", "{}", context);
    CHECK(result.ok);
    CHECK(result.content.find("local:") != std::string::npos);
    CHECK(result.content.find("utc:") != std::string::npos);
    CHECK(result.content.find("iso8601:") != std::string::npos);
    CHECK(result.content.find("unix:") != std::string::npos);
    cleanupDirectory(std::filesystem::path(root));
    return 0;
}

int testShellSelection() {
    const std::wstring root = tempDir(L"benben-shell-select-");
    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{
        workspace, shell, cancelled,
        std::chrono::steady_clock::now() + std::chrono::seconds(30)};
    const auto shells = agent::ShellService::availableShells();
    CHECK(!shells.empty());
    CHECK(shell.kind() == agent::ShellService::defaultKind());
    CHECK(agent::ShellService("cmd").kind() == "cmd");
    CHECK(agent::ShellService("not-a-shell").kind() ==
          agent::ShellService::defaultKind());

    const auto tool = agent::ToolRegistry::instance().find("run_command");
    CHECK(tool.has_value());
    const std::string schema = tool->parameters.dump();
    CHECK(schema.find("\"shell\"") != std::string::npos);
    CHECK(schema.find("\"enum\"") != std::string::npos);
    CHECK(schema.find(agent::ShellService::defaultKind()) != std::string::npos);

    const agent::ToolResult listed =
        agent::ToolRegistry::instance().execute("list_shells", "{}", context);
    CHECK(listed.ok);
    CHECK(listed.content.find("default:") != std::string::npos);
    CHECK(listed.content.find("available:") != std::string::npos);

    const agent::ToolResult selected = agent::ToolRegistry::instance().execute(
        "run_command",
        R"({"command":"echo %COMSPEC%","shell":"cmd","timeout_seconds":5})",
        context);
    CHECK(selected.ok);
    CHECK(selected.content.find("shell: cmd") != std::string::npos);
    CHECK(core::lowerAscii(selected.content).find("cmd.exe") != std::string::npos);

    const agent::ToolResult invalid = agent::ToolRegistry::instance().execute(
        "run_command",
        R"({"command":"echo nope","shell":"not-a-shell","timeout_seconds":5})",
        context);
    CHECK(!invalid.ok);
    CHECK(invalid.content.find("unknown shell") != std::string::npos);

    cleanupDirectory(std::filesystem::path(root));
    return 0;
}

int testPlugins() {
    const std::wstring root = tempDir(L"benben-plugin-test-");
    const std::wstring configPath =
        std::filesystem::path(root).append(L"tools.json").wstring();
    {
        std::ofstream out(std::filesystem::path(configPath), std::ios::binary);
        out << R"({
  "version": 1,
  "tools": [
    {
      "name": "echo_exec",
      "description": "Echo via exec",
      "parameters": {"type": "object", "properties": {}},
      "exec": ["cmd.exe", "/d", "/s", "/c", "echo plugin-exec"],
      "timeout_seconds": 10
    },
    {
      "name": "echo_command",
      "description": "Echo via shell",
      "parameters": {"type": "object", "properties": {"text": {"type": "string"}}, "required": ["text"]},
      "command": "echo {{text}}",
      "needs_approval": false,
      "timeout_seconds": 10
    }
  ]
})";
    }

    agent::ShellService shell;
    agent::Workspace workspace(root);
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{
        workspace, shell, cancelled,
        std::chrono::steady_clock::now() + std::chrono::seconds(30)};

    agent::ToolRegistry& registry = agent::ToolRegistry::instance();
    const agent::PluginLoadReport report = registry.loadPlugins({configPath});
    CHECK(report.errors.empty());
    CHECK(report.loaded == 2);
    CHECK(registry.find("echo_exec").has_value());
    CHECK(registry.find("echo_command").has_value());
    CHECK(registry.needsApproval("echo_exec"));
    CHECK(!registry.needsApproval("echo_command"));
    CHECK(domain::approvalRequired(domain::ApprovalMode::Strict, false));
    CHECK(domain::approvalRequired(domain::ApprovalMode::Standard, true));
    CHECK(!domain::approvalRequired(domain::ApprovalMode::Standard, false));
    CHECK(!domain::approvalRequired(domain::ApprovalMode::FullAccess, true));
    registry.setNeedsApproval("run_command", false);
    registry.resetSettingsToDefaults();
    CHECK(registry.needsApproval("run_command"));
    CHECK(registry.needsApproval("echo_exec"));
    CHECK(!registry.needsApproval("echo_command"));

    const agent::ToolResult exec = registry.execute("echo_exec", "{}", context);
    CHECK(exec.content.find("plugin-exec") != std::string::npos);
    const agent::ToolResult command =
        registry.execute("echo_command", R"({"text":"hello world"})", context);
    CHECK(command.content.find("hello") != std::string::npos);
    CHECK(registry.approvalDetail("echo_command", R"({"text":"abc"})").find("abc") !=
          std::string::npos);

    agent::ToolContext expired{
        workspace, shell, cancelled,
        std::chrono::steady_clock::now() - std::chrono::seconds(1)};
    const agent::ToolResult timedOut = registry.execute("echo_exec", "{}", expired);
    CHECK(timedOut.content.find("timed out") != std::string::npos);

    {
        std::ofstream out(std::filesystem::path(configPath), std::ios::binary | std::ios::trunc);
        out << R"({"tools":[{"name":"bad name","exec":["cmd.exe"]},{"name":"both","exec":["cmd.exe"],"command":"echo"}]})";
    }
    const agent::PluginLoadReport bad = registry.loadPlugins({configPath});
    CHECK(bad.loaded == 0);
    CHECK(bad.errors.size() == 2);
    CHECK(!registry.find("echo_exec").has_value());

    cleanupDirectory(std::filesystem::path(root));
    return 0;
}

int testEditCheckpoints() {
    const std::wstring root = tempDir(L"benben-checkpoint-test-");
    const std::wstring checkpointRoot = tempDir(L"benben-checkpoint-store-");
    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{workspace, shell, cancelled,
                               std::chrono::steady_clock::time_point::max()};
    const std::string workspaceKey =
        agent::EditCheckpointStore::localWorkspaceKey(core::toUtf8(root));
    agent::EditCheckpointStore checkpoints(
        "checkpoint-test", workspaceKey, nullptr,
        agent::SshAccessOrigin::Manual, checkpointRoot);
    context.checkpoints = &checkpoints;
    context.sessionId = "checkpoint-test";
    std::string error;

    CHECK(!workspace.writeFile("notes/a.txt", "one\n", error).empty());
    agent::ToolResult written = agent::ToolRegistry::instance().execute(
        "write_file", R"({"path":"notes/a.txt","content":"two\n"})", context);
    CHECK(written.ok);
    CHECK(workspace.readFile("notes/a.txt", 1, 10, error).find("two") !=
          std::string::npos);
    CHECK(checkpoints.hasUndo());
    std::string summary;
    CHECK(checkpoints.undoLatestLocal(workspace, summary, error));
    CHECK(workspace.readFile("notes/a.txt", 1, 10, error).find("one") !=
          std::string::npos);

    CHECK(!workspace.writeFile("src/a.txt", "alpha\n", error).empty());
    CHECK(!workspace.writeFile("src/b.txt", "beta\n", error).empty());
    agent::ToolResult patched = agent::ToolRegistry::instance().execute(
        "apply_patch",
        R"({"patches":[{"path":"src/a.txt","old_string":"alpha","new_string":"ALPHA"},{"path":"src/b.txt","old_string":"beta","new_string":"BETA"}]})",
        context);
    CHECK(patched.ok);
    CHECK(workspace.readFile("src/a.txt", 1, 10, error).find("ALPHA") !=
          std::string::npos);
    CHECK(workspace.readFile("src/b.txt", 1, 10, error).find("BETA") !=
          std::string::npos);
    CHECK(checkpoints.hasUndo());
    CHECK(checkpoints.undoLatestLocal(workspace, summary, error));
    CHECK(workspace.readFile("src/a.txt", 1, 10, error).find("alpha") !=
          std::string::npos);
    CHECK(workspace.readFile("src/b.txt", 1, 10, error).find("beta") !=
          std::string::npos);

    CHECK(!workspace.writeFile("src/crlf.txt", "alpha\r\nbeta\r\n", error).empty());
    const agent::ToolResult crlfPatched = agent::ToolRegistry::instance().execute(
        "apply_patch",
        R"({"patches":[{"path":"src/crlf.txt","old_string":"alpha\nbeta","new_string":"ALPHA\nBETA"}]})",
        context);
    CHECK(crlfPatched.ok);
    {
        std::ifstream input(std::filesystem::path(root) / L"src" / L"crlf.txt",
                            std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(input)),
                          std::istreambuf_iterator<char>());
        CHECK(bytes.find("ALPHA\r\nBETA\r\n") != std::string::npos);
    }

    CHECK(!workspace.writeFile("atomic.txt", "one\n", error).empty());
    const agent::ToolResult rejected = agent::ToolRegistry::instance().execute(
        "apply_patch",
        R"({"patches":[{"path":"atomic.txt","old_string":"one","new_string":"two"},{"path":"atomic.txt","old_string":"missing","new_string":"x"}]})",
        context);
    CHECK(!rejected.ok);
    CHECK(workspace.readFile("atomic.txt", 1, 10, error).find("one") !=
          std::string::npos);

    // A write that fails while writing the second file must roll back the
    // first one, so the multi-file edit never lands half applied.
    CHECK(!workspace.writeFile("lock/first.txt", "keep\n", error).empty());
    CHECK(!workspace.writeFile("lock/second.txt", "keep2\n", error).empty());
    {
        // Lock the second file for reading and writing but not for deletion,
        // so the atomic replace in writeFile fails while reads still work.
        const std::wstring locked = std::filesystem::path(root) / L"lock" / L"second.txt";
        HANDLE handle = ::CreateFileW(locked.c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(handle != INVALID_HANDLE_VALUE);
        const agent::ToolResult partial = agent::ToolRegistry::instance().execute(
            "apply_patch",
            R"({"patches":[{"path":"lock/first.txt","old_string":"keep","new_string":"changed"},{"path":"lock/second.txt","old_string":"keep2","new_string":"changed2"}]})",
            context);
        CHECK(!partial.ok);
        if (partial.content.find("rolled back") == std::string::npos) {
            std::cerr << "unexpected failure message: " << partial.content << "\n";
        }
        CHECK(partial.content.find("rolled back") != std::string::npos);
        CHECK(workspace.readFile("lock/first.txt", 1, 10, error).find("keep") !=
              std::string::npos);
        CHECK(workspace.readFile("lock/first.txt", 1, 10, error).find("changed") ==
              std::string::npos);
        ::CloseHandle(handle);
    }

    CHECK(!workspace.writeFile("tree/child.txt", "child\n", error).empty());
    agent::ToolResult removed = agent::ToolRegistry::instance().execute(
        "delete_path", R"({"path":"tree","recursive":true})", context);
    CHECK(removed.ok);
    CHECK(workspace.readFile("tree/child.txt", 1, 10, error).empty());
    CHECK(checkpoints.undoLatestLocal(workspace, summary, error));
    CHECK(workspace.readFile("tree/child.txt", 1, 10, error).find("child") !=
          std::string::npos);

    CHECK(!workspace.writeFile("undo.txt", "before\n", error).empty());
    CHECK(agent::ToolRegistry::instance()
              .execute("write_file", R"({"path":"undo.txt","content":"after\n"})",
                       context)
              .ok);
    const agent::ToolResult undone = agent::ToolRegistry::instance().execute(
        "undo_edit", R"({"steps":1})", context);
    CHECK(undone.ok);
    CHECK(workspace.readFile("undo.txt", 1, 10, error).find("before") !=
          std::string::npos);

    CHECK(agent::ToolRegistry::instance()
              .execute("write_file", R"({"path":"created/new.txt","content":"new\n"})",
                       context)
              .ok);
    CHECK(workspace.readFile("created/new.txt", 1, 10, error).find("new") !=
          std::string::npos);
    CHECK(checkpoints.undoLatestLocal(workspace, summary, error));
    CHECK(workspace.readFile("created/new.txt", 1, 10, error).empty());

    cleanupDirectory(std::filesystem::path(root));
    cleanupDirectory(std::filesystem::path(checkpointRoot));
    return 0;
}

int testReadBudgetAndOutline() {
    const std::wstring root = tempDir(L"benben-outline-");
    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{
        workspace, shell, cancelled,
        std::chrono::steady_clock::now() + std::chrono::seconds(30)};
    agent::ToolRegistry& registry = agent::ToolRegistry::instance();
    std::string error;

    std::string big;
    for (int i = 1; i <= 1600; ++i) big += "line " + std::to_string(i) + "\n";
    CHECK(!workspace.writeFile("big.txt", big, error).empty());
    const std::string readBig = workspace.readFile("big.txt", 1, 2000, error);
    CHECK(readBig.find("1600 | line 1600") != std::string::npos);

    // limit <= 0 means "use the default", not "read everything".
    const std::string defaultRead = workspace.readFile("big.txt", 1, 0, error);
    CHECK(defaultRead.find("600 | line 600") != std::string::npos);
    CHECK(defaultRead.find("601 | line 601") == std::string::npos);
    CHECK(defaultRead.find("more lines, use offset/limit") != std::string::npos);
    const agent::ToolResult toolDefault =
        registry.execute("read_file", R"({"path":"big.txt"})", context);
    CHECK(toolDefault.ok);
    CHECK(toolDefault.content.find("600 | line 600") != std::string::npos);
    CHECK(toolDefault.content.find("601 | line 601") == std::string::npos);

    CHECK(!workspace.writeFile("many/a.txt", big, error).empty());
    CHECK(!workspace.writeFile("many/b.txt", big, error).empty());
    const agent::ToolResult shared = registry.execute(
        "read_files", R"({"paths":["many/a.txt","many/b.txt"],"lines":400})",
        context);
    CHECK(shared.ok);
    CHECK(shared.content.find("many/a.txt =====\n1 | line 1") != std::string::npos);
    CHECK(shared.content.find("many/b.txt =====\n1 | line 1") != std::string::npos);
    CHECK(shared.content.find("201 | line 201") == std::string::npos);

    // A single file larger than the byte budget must be reported as truncated,
    // not cut silently.
    std::string fat;
    const std::string padding(160, 'x');
    for (int i = 1; i <= 4000; ++i) {
        fat += padding;
        fat += " line ";
        fat += std::to_string(i);
        fat += "\n";
    }
    CHECK(!workspace.writeFile("fat.txt", fat, error).empty());
    const agent::ToolResult fatRead =
        registry.execute("read_file", R"({"path":"fat.txt","limit":2000})", context);
    CHECK(fatRead.ok);
    CHECK(fatRead.content.size() <= 256u * 1024u + 128u);
    CHECK(fatRead.content.find("read_file truncated at 256KB") != std::string::npos);

    const std::string code =
        "#include <string>\n"
        "namespace demo {\n"
        "class Widget {\n"
        "public:\n"
        "    Widget();\n"
        "    void draw();\n"
        "    int value = 0;\n"
        "};\n"
        "void helper(int a) {\n"
        "    if (a > 0) {\n"
        "        return;\n"
        "    }\n"
        "}\n"
        "void uses(std::string& text) {\n"
        "    std::lock_guard<std::mutex> guard(mutex);\n"
        "    std::replace(text.begin(), text.end(), 'a', 'b');\n"
        "}\n";
    CHECK(!workspace.writeFile("src/code.cpp", code, error).empty());
    const agent::ToolResult outline =
        registry.execute("file_outline", R"({"path":"src/code.cpp"})", context);
    CHECK(outline.ok);
    CHECK(outline.content.find("3: class Widget {") != std::string::npos);
    CHECK(outline.content.find("6:     void draw();") != std::string::npos);
    CHECK(outline.content.find("void helper(int a)") != std::string::npos);
    CHECK(outline.content.find("int value = 0;") == std::string::npos);
    CHECK(outline.content.find("#include") == std::string::npos);
    CHECK(outline.content.find("if (a > 0)") == std::string::npos);
    // Statements inside a function body must not be reported as declarations,
    // even when they look like `Type<...> name(args);`.
    CHECK(outline.content.find("lock_guard") == std::string::npos);
    CHECK(outline.content.find("std::replace") == std::string::npos);
    CHECK(outline.content.find("14: void uses(std::string& text) {") != std::string::npos);
    CHECK(registry.find("file_outline")->category == "文件与归档");

    // Soft check against this repository's own sources when present (the test
    // runs from the build directory), so real-world false positives are caught.
    for (const char* candidate : {"../src/agent/workspace.cpp",
                                  "../../src/agent/workspace.cpp"}) {
        std::ifstream repo(candidate, std::ios::binary);
        if (!repo) continue;
        const std::string repoContent((std::istreambuf_iterator<char>(repo)),
                                      std::istreambuf_iterator<char>());
        const std::string repoOutline = agent::buildOutlineFromText(repoContent, 400);
        CHECK(repoOutline.find("lock_guard") == std::string::npos);
        CHECK(repoOutline.find("std::replace") == std::string::npos);
        CHECK(repoOutline.find("regex.reserve") == std::string::npos);
        CHECK(repoOutline.find("ensureUtf8(std::string& bytes)") != std::string::npos);
        CHECK(repoOutline.find("bool isInside(") != std::string::npos);
        break;
    }

    cleanupDirectory(std::filesystem::path(root));
    return 0;
}

}  // namespace

int testComputerToolRegistration() {
    const auto& registry = agent::ToolRegistry::instance();
    for (const char* name : {"computer", "computer_window", "computer_ui"}) {
        const auto tool = registry.find(name);
        CHECK(tool.has_value());
        CHECK(tool->pack == "computer");
    }
    const std::wstring root = tempDir(L"benben-computer-tool-");
    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::ToolContext context{workspace, shell, cancelled,
                               std::chrono::steady_clock::time_point::max()};
    platform::WinComputerGateway gateway;
    context.computer = &gateway;
    context.computerUse.enabled = false;
    const auto disabled =
        registry.execute("computer", R"({"action":"cursor"})", context);
    CHECK(!disabled.ok);
    CHECK(disabled.content.find("disabled") != std::string::npos);
    context.computerUse.enabled = true;
    context.scratchRoot = std::filesystem::path(root);
    context.includeComputerImages = true;
    const auto monitors = registry.execute(
        "computer_window", R"({"action":"monitors"})", context);
    if (!monitors.ok) {
        CHECK(monitors.content.find("secure desktop") != std::string::npos ||
              monitors.content.find("input desktop") != std::string::npos);
    } else {
        CHECK(monitors.content.find("\"primary\"") != std::string::npos);
    }
    const int left = ::GetSystemMetrics(SM_XVIRTUALSCREEN) + 10;
    const int top = ::GetSystemMetrics(SM_YVIRTUALSCREEN) + 10;
    const std::string screenshotArgs =
        R"({"action":"screenshot","target":"region","x":)" +
        std::to_string(left) + R"(,"y":)" + std::to_string(top) +
        R"(,"width":64,"height":64})";
    const auto screenshot = registry.execute("computer", screenshotArgs, context);
    if (!screenshot.ok) {
        CHECK(screenshot.content.find("secure desktop") != std::string::npos ||
              screenshot.content.find("input desktop") != std::string::npos);
    } else {
        CHECK(screenshot.images.size() == 1);
        CHECK(screenshot.images.front().rfind("data:image/png;base64,", 0) == 0);
        CHECK(screenshot.content.find("screenshot saved") != std::string::npos);
    }
    cleanupDirectory(std::filesystem::path(root));
    return 0;
}

int testAgentToolRunnerImages() {
    const std::wstring root = tempDir(L"benben-tool-runner-");
    const std::wstring checkpointRoot = tempDir(L"benben-tool-runner-store-");
    agent::Workspace workspace(root);
    agent::ShellService shell;
    std::atomic<bool> cancelled{false};
    agent::SkillCatalog skills;
    agent::MemoryStore memory;
    domain::TodoList todos;
    const std::string workspaceKey =
        agent::EditCheckpointStore::localWorkspaceKey(core::toUtf8(root));
    agent::EditCheckpointStore checkpoints(
        "runner-test", workspaceKey, nullptr, agent::SshAccessOrigin::Manual,
        checkpointRoot);
    platform::WinHttpTransportFactory transportFactory;
    platform::WinComputerGateway gateway;
    app::ApprovalBroker approval([](const app::ApprovalRequest&) {});
    agent::ToolRegistry::instance().add(agent::Tool{
        "test_image_tool", "test image result", core::Json::makeObject(), false,
        [](const core::Json&, agent::ToolContext&) -> agent::ToolResult {
            return {true, "shot", {"data:image/png;base64,AAAA"}};
        },
        {}, "builtin", "", "core"});
    domain::PersonaToolPolicy policy;
    domain::ComputerUseSettings computerUse;
    app::AgentToolRunContext context{
        workspace,          shell,          cancelled,
        skills,             memory,         nullptr,
        nullptr,            std::filesystem::path(root),
        todos,              checkpoints,    "runner-test",
        transportFactory,   nullptr,        &gateway,
        false,              nullptr,        policy,
        domain::ApprovalMode::Standard, computerUse,
        false,              false,          approval,
        [](const app::ChatEvent&) {}};
    app::AgentToolRunner runner(std::move(context));
    std::vector<domain::Message> messages;
    const std::vector<domain::ToolCall> calls = {
        {"call-1", "test_image_tool", "{}"},
        {"call-2", "test_image_tool", "{}"}};
    CHECK(runner.run(calls, 1, messages) == app::AgentToolRunResult::Completed);
    CHECK(messages.size() == 3);
    CHECK(messages[0].role == "tool");
    CHECK(messages[0].images.empty());
    CHECK(messages[1].role == "tool");
    CHECK(messages[1].images.empty());
    CHECK(messages[2].role == "user");
    CHECK(messages[2].images.size() == 2);
    CHECK(messages[2].content.rfind("[computer observation]", 0) == 0);
    cleanupDirectory(std::filesystem::path(root));
    cleanupDirectory(std::filesystem::path(checkpointRoot));
    return 0;
}

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    if (testWorkspace() != 0) return 1;
    if (testLoadSkill() != 0) return 1;
    if (testBackgroundJobs() != 0) return 1;
    if (testJobLimit() != 0) return 1;
    if (testJobTools() != 0) return 1;
    if (testMemoryTools() != 0) return 1;
    if (testShellTimeout() != 0) return 1;
    if (testLocalPathTools() != 0) return 1;
    if (testHttpFetchGuards() != 0) return 1;
    if (testArchiveExtract() != 0) return 1;
    if (testGitTools() != 0) return 1;
    if (testGitAwareSearch() != 0) return 1;
    if (testProfessionalTools() != 0) return 1;
    if (testImageInput() != 0) return 1;
    if (testVisionTool() != 0) return 1;
    if (testPlanTools() != 0) return 1;
    if (testEditCheckpoints() != 0) return 1;
    if (testDateTimeTool() != 0) return 1;
    if (testShellSelection() != 0) return 1;
    if (testPlugins() != 0) return 1;
    if (testReadBudgetAndOutline() != 0) return 1;
    if (testComputerToolRegistration() != 0) return 1;
    if (testAgentToolRunnerImages() != 0) return 1;
    std::cout << "agent tool tests passed\n";
    return 0;
}
