#include "core/path.hpp"

#include <windows.h>

#include <filesystem>
#include <system_error>

namespace core {

std::wstring localAppData() {
    wchar_t buffer[4096];
    const DWORD length =
        ::GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, static_cast<DWORD>(std::size(buffer)));
    if (length > 0 && length < std::size(buffer)) {
        return std::wstring(buffer, length);
    }
    wchar_t module[MAX_PATH];
    const DWORD moduleLength = ::GetModuleFileNameW(nullptr, module, MAX_PATH);
    if (moduleLength > 0) {
        std::wstring path(module, moduleLength);
        const size_t slash = path.find_last_of(L"\\/");
        if (slash != std::wstring::npos) path.resize(slash);
        return path;
    }
    return L".";
}

std::wstring appDataDir() {
    return joinPath(localAppData(), L"BenbenAgent");
}

std::wstring joinPath(const std::wstring& base, const std::wstring& name) {
    if (base.empty()) return name;
    if (name.empty()) return base;
    const wchar_t last = base.back();
    if (last == L'\\' || last == L'/') return base + name;
    return base + L"\\" + name;
}

bool ensureDir(const std::wstring& path) {
    if (path.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path), ec);
    return !ec;
}

bool fileExists(const std::wstring& path) {
    const DWORD attrs = ::GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

}  // namespace core
