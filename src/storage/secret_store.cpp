#include "storage/secret_store.hpp"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <utility>
#include <vector>

#include "core/log.hpp"
#include "core/path.hpp"
#include "core/utf8.hpp"
#include "platform/win/dpapi.hpp"

namespace storage {
namespace {

bool validName(const std::string& name) {
    if (name.empty() || name.size() > 64) return false;
    for (const char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

}  // namespace

SecretStore::SecretStore() : directory_(core::joinPath(core::appDataDir(), L"secrets")) {}

SecretStore::SecretStore(std::wstring directory) : directory_(std::move(directory)) {}

std::wstring SecretStore::filePath(const std::string& name) const {
    if (!validName(name)) return {};
    return core::joinPath(directory_, core::toWide(name) + L".bin");
}

std::string SecretStore::load(const std::string& name) const {
    const std::wstring path = filePath(name);
    if (path.empty()) return {};
    std::ifstream input(std::filesystem::path(path), std::ios::binary);
    if (!input) return {};
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(input)),
                              std::istreambuf_iterator<char>());
    std::string plain;
    std::string error;
    if (!platform::unprotectData(data, plain, error)) {
        core::logWarn("secret decryption failed: " + error);
        return {};
    }
    return plain;
}

bool SecretStore::save(const std::string& name, const std::string& value,
                       std::string& error) const {
    const std::wstring path = filePath(name);
    if (path.empty()) {
        error = "invalid secret name";
        return false;
    }
    core::ensureDir(directory_);
    std::vector<uint8_t> encrypted;
    if (!platform::protectData(value, encrypted, error)) return false;
    const std::wstring temp = path + L".tmp";
    {
        std::ofstream out(std::filesystem::path(temp), std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "cannot write secret file";
            return false;
        }
        out.write(reinterpret_cast<const char*>(encrypted.data()),
                  static_cast<std::streamsize>(encrypted.size()));
        out.flush();
        if (!out) {
            error = "cannot write secret file";
            return false;
        }
    }
    if (!::MoveFileExW(temp.c_str(), path.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ::DeleteFileW(temp.c_str());
        error = "cannot replace secret file";
        return false;
    }
    return true;
}

bool SecretStore::remove(const std::string& name) const {
    const std::wstring path = filePath(name);
    if (path.empty()) return false;
    return ::DeleteFileW(path.c_str()) != FALSE;
}

}  // namespace storage
