#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace platform {

bool pickFolder(HWND owner, const std::wstring& initial, std::wstring& out);
bool pickImages(HWND owner, std::vector<std::wstring>& out);
bool pickFile(HWND owner, std::wstring& out, const wchar_t* filter = nullptr);
bool pickFiles(HWND owner, std::vector<std::wstring>& out,
               const wchar_t* filter = nullptr);
bool pickSaveFile(HWND owner, const std::wstring& suggestedName, std::wstring& out);

}  // namespace platform
