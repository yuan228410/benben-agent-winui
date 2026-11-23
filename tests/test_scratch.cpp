#include <windows.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <thread>

#include "app/scratch_store.hpp"
#include "core/utf8.hpp"

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at line " << __LINE__ << ": "           \
                      << #condition << "\n";                                   \
            return 1;                                                          \
        }                                                                      \
    } while (false)

std::filesystem::path tempDirectory(const wchar_t* prefix) {
    wchar_t buffer[MAX_PATH];
    ::GetTempPathW(MAX_PATH, buffer);
    const std::filesystem::path path =
        std::filesystem::path(buffer) / (std::wstring(prefix) +
                                         std::to_wstring(::GetCurrentProcessId()));
    std::error_code error;
    std::filesystem::remove_all(path, error);
    std::filesystem::create_directories(path, error);
    return path;
}

void cleanupDirectory(const std::filesystem::path& path) {
    for (int attempt = 0; attempt < 10; ++attempt) {
        std::error_code error;
        std::filesystem::remove_all(path, error);
        if (!error) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

void writeFile(const std::filesystem::path& path) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << "x";
}

bool setDirectoryAge(const std::filesystem::path& path, int days) {
    HANDLE handle = ::CreateFileW(
        path.c_str(), FILE_WRITE_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    FILETIME now{};
    ::GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER ticks{};
    ticks.LowPart = now.dwLowDateTime;
    ticks.HighPart = now.dwHighDateTime;
    ticks.QuadPart -= static_cast<ULONGLONG>(days) * 24ull * 60ull * 60ull *
                      10000000ull;
    FILETIME old{};
    old.dwLowDateTime = ticks.LowPart;
    old.dwHighDateTime = ticks.HighPart;
    const BOOL ok = ::SetFileTime(handle, nullptr, nullptr, &old);
    ::CloseHandle(handle);
    return ok != FALSE;
}

}  // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    const std::filesystem::path root = tempDirectory(L"benben-scratch-test-");
    app::ScratchStore store(root.wstring());

    const std::string knownId = "aaaaaaaa";
    const std::string emptyId = "bbbbbbbb";
    const std::string orphanId = "cccccccc";
    const std::string orphanEmptyId = "dddddddd";
    const std::string removeId = "eeeeeeee";

    writeFile(std::filesystem::path(core::toWide(store.sessionDir(knownId))) / L"keep.txt");
    std::filesystem::create_directories(
        std::filesystem::path(core::toWide(store.sessionDir(emptyId))));
    writeFile(std::filesystem::path(core::toWide(store.sessionDir(orphanId))) / L"old.txt");
    std::filesystem::create_directories(
        std::filesystem::path(core::toWide(store.sessionDir(orphanEmptyId))));
    writeFile(std::filesystem::path(core::toWide(store.sessionDir(removeId))) / L"remove.txt");
    std::filesystem::create_directories(root / L"not-a-session");
    writeFile(root / L"scheduled" / L"oldtask" / L"old.txt");
    writeFile(root / L"scheduled" / L"newtask" / L"new.txt");
    writeFile(root / L"scheduled" / L"unknowntask" / L"unknown.txt");

    CHECK(setDirectoryAge(root / L"scheduled" / L"oldtask", 8));

    store.cleanupOrphanSessions({knownId, emptyId});
    CHECK(std::filesystem::exists(
        std::filesystem::path(core::toWide(store.sessionDir(knownId))) / L"keep.txt"));
    CHECK(!std::filesystem::exists(
        std::filesystem::path(core::toWide(store.sessionDir(emptyId)))));
    CHECK(!std::filesystem::exists(
        std::filesystem::path(core::toWide(store.sessionDir(orphanId)))));
    CHECK(!std::filesystem::exists(
        std::filesystem::path(core::toWide(store.sessionDir(orphanEmptyId)))));
    CHECK(std::filesystem::exists(root / L"not-a-session"));
    CHECK(std::filesystem::exists(root / L"scheduled"));

    store.cleanupScheduled({"newtask"}, 7, true);
    CHECK(!std::filesystem::exists(root / L"scheduled" / L"oldtask"));
    CHECK(std::filesystem::exists(root / L"scheduled" / L"newtask"));
    CHECK(!std::filesystem::exists(root / L"scheduled" / L"unknowntask"));

    std::string error;
    CHECK(store.removeSession(removeId, error));
    CHECK(!std::filesystem::exists(
        std::filesystem::path(core::toWide(store.sessionDir(removeId)))));
    CHECK(!store.removeSession("../../outside", error));
    CHECK(store.sessionDir("bad").empty());
    CHECK(store.scheduledDir("../bad").empty());
    CHECK(app::ScratchStore::validSessionId("0123abcd"));
    CHECK(!app::ScratchStore::validSessionId("0123abc"));
    CHECK(app::ScratchStore::validTaskId("task-1"));
    CHECK(!app::ScratchStore::validTaskId("../task"));

    cleanupDirectory(root);
    std::cout << "scratch tests passed\n";
    return 0;
}
