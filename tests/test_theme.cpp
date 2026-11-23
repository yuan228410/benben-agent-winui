#include <windows.h>

#include <iostream>
#include <set>
#include <string>

#include "ui/theme_catalog.hpp"

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at line " << __LINE__ << ": "           \
                      << #condition << "\n";                                   \
            return 1;                                                          \
        }                                                                      \
    } while (false)

int testThemeCatalog() {
    const auto& catalog = ui::themeCatalog();
    CHECK(catalog.size() == 8);
    int light = 0;
    int dark = 0;
    std::set<std::string> ids;
    for (const auto& theme : catalog) {
        CHECK(!theme.id.empty());
        CHECK(!theme.name.empty());
        CHECK(ids.insert(theme.id).second);
        if (theme.dark) {
            ++dark;
        } else {
            ++light;
        }
        CHECK(theme.colors.dark == theme.dark);
        CHECK(theme.colors.bg.a > 0.0f);
        CHECK(theme.colors.surface.a > 0.0f);
        CHECK(theme.colors.text.a > 0.0f);
        CHECK(theme.colors.accent.a > 0.0f);
        CHECK(theme.colors.terminal.fg != theme.colors.terminal.bg);
        CHECK(theme.colors.terminal.ansi[15] == theme.colors.terminal.fg);
    }
    CHECK(light == 4);
    CHECK(dark == 4);

    CHECK(ui::findTheme("light-mist") != nullptr);
    CHECK(ui::findTheme("dark-space") != nullptr);
    CHECK(ui::findTheme("missing-theme") == nullptr);
    CHECK(ui::defaultTheme().id == "light-mist");
    return 0;
}

}  // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    if (testThemeCatalog() != 0) return 1;
    std::cout << "theme tests passed\n";
    return 0;
}
