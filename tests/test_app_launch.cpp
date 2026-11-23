#include <windows.h>

#include <iostream>
#include <string>

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::wcerr << L"missing executable path\n";
        return 2;
    }
    const std::wstring suffix = std::to_wstring(::GetCurrentProcessId());
    ::SetEnvironmentVariableW(L"BENBEN_INSTANCE_SUFFIX", suffix.c_str());
    std::wstring command = L"\"" + std::wstring(argv[1]) + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!::CreateProcessW(argv[1], command.data(), nullptr, nullptr, FALSE, 0,
                          nullptr, nullptr, &startup, &process)) {
        std::wcerr << L"CreateProcess failed: " << ::GetLastError() << L"\n";
        return 1;
    }
    const DWORD wait = ::WaitForSingleObject(process.hProcess, 2500);
    if (wait == WAIT_OBJECT_0) {
        DWORD code = 0;
        ::GetExitCodeProcess(process.hProcess, &code);
        std::wcerr << L"application exited early: " << code << L"\n";
        ::CloseHandle(process.hThread);
        ::CloseHandle(process.hProcess);
        return 1;
    }
    ::TerminateProcess(process.hProcess, 0);
    ::WaitForSingleObject(process.hProcess, 3000);
    ::CloseHandle(process.hThread);
    ::CloseHandle(process.hProcess);
    std::cout << "app launch smoke passed\n";
    return 0;
}
