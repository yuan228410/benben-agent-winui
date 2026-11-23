#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace platform {

struct GroupedCheckItem {
    std::wstring label;
    std::string value;
    int parent = -1;
};

bool pickCheckList(HWND owner, const std::wstring& title,
                   const std::vector<std::wstring>& items,
                   std::vector<bool>& checked);
bool pickGroupedCheckList(HWND owner, const std::wstring& title,
                          const std::vector<GroupedCheckItem>& items,
                          std::vector<bool>& checked);

}  // namespace platform
