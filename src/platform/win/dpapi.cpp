#include "platform/win/dpapi.hpp"

#include <windows.h>
#include <wincrypt.h>

#include <cstdio>

namespace platform {
namespace {

std::string errorText(const char* what) {
    const DWORD code = ::GetLastError();
    char buffer[192];
    std::snprintf(buffer, sizeof(buffer), "%s failed (error %lu)", what,
                  static_cast<unsigned long>(code));
    return buffer;
}

const wchar_t* kDescription = L"Benben Agent secret";

}  // namespace

bool protectData(const std::string& plain, std::vector<uint8_t>& out, std::string& error) {
    out.clear();
    DATA_BLOB input{};
    input.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()));
    input.cbData = static_cast<DWORD>(plain.size());
    DATA_BLOB encrypted{};
    if (!::CryptProtectData(&input, kDescription, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &encrypted)) {
        error = errorText("CryptProtectData");
        return false;
    }
    out.assign(encrypted.pbData, encrypted.pbData + encrypted.cbData);
    ::LocalFree(encrypted.pbData);
    return true;
}

bool unprotectData(const std::vector<uint8_t>& data, std::string& plain, std::string& error) {
    plain.clear();
    if (data.empty()) {
        error = "secret is empty";
        return false;
    }
    DATA_BLOB input{};
    input.pbData = reinterpret_cast<BYTE*>(const_cast<uint8_t*>(data.data()));
    input.cbData = static_cast<DWORD>(data.size());
    DATA_BLOB decrypted{};
    if (!::CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr,
                              CRYPTPROTECT_UI_FORBIDDEN, &decrypted)) {
        error = errorText("CryptUnprotectData");
        return false;
    }
    plain.assign(reinterpret_cast<const char*>(decrypted.pbData), decrypted.cbData);
    ::LocalFree(decrypted.pbData);
    return true;
}

}  // namespace platform
