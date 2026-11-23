#pragma once

#include <windows.h>

#include <string>

namespace platform {

bool promptText(HWND owner, const std::wstring& title, const std::wstring& label,
                const std::wstring& initial, std::wstring& out,
                bool secret = false);

}  // namespace platform
