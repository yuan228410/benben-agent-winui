#pragma once

#include <string>
#include <vector>

#include "ui/theme.hpp"

namespace ui {

struct ThemeDefinition {
    std::string id;
    std::wstring name;
    bool dark = false;
    Theme colors;
};

const std::vector<ThemeDefinition>& themeCatalog();
const ThemeDefinition* findTheme(const std::string& id);
const ThemeDefinition& defaultTheme();

}  // namespace ui
