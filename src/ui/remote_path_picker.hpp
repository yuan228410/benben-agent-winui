#pragma once

#include <windows.h>

#include <string>

namespace agent {
class SshManager;
}

namespace ui {

bool pickRemoteDirectory(HWND owner, agent::SshManager& ssh,
                         const std::string& hostId,
                         const std::wstring& hostLabel,
                         const std::wstring& initialPath,
                         bool& showHidden,
                         std::wstring& selectedPath);

}
