#pragma once

#include <string>

namespace core {

std::wstring localAppData();
std::wstring appDataDir();
std::wstring joinPath(const std::wstring& base, const std::wstring& name);
bool ensureDir(const std::wstring& path);
bool fileExists(const std::wstring& path);

}  // namespace core
