#include "ui/theme_catalog.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace ui {
namespace {

int hexDigit(wchar_t c) {
    if (c >= L'0' && c <= L'9') return static_cast<int>(c - L'0');
    if (c >= L'a' && c <= L'f') return static_cast<int>(c - L'a') + 10;
    if (c >= L'A' && c <= L'F') return static_cast<int>(c - L'A') + 10;
    return 0;
}

D2D1_COLOR_F hex(const wchar_t* value) {
    return rgb((hexDigit(value[0]) << 4) | hexDigit(value[1]),
               (hexDigit(value[2]) << 4) | hexDigit(value[3]),
               (hexDigit(value[4]) << 4) | hexDigit(value[5]));
}

uint32_t packColor(const D2D1_COLOR_F& color) {
    const auto channel = [](float value) {
        return static_cast<uint32_t>(
            std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
    };
    return (channel(color.r) << 16) | (channel(color.g) << 8) | channel(color.b);
}

TerminalPalette terminalFor(const Theme& theme) {
    TerminalPalette palette;
    palette.fg = packColor(theme.text);
    palette.bg = packColor(theme.codeBg);
    palette.cursor = packColor(theme.accent);
    palette.ansi = theme.dark
                       ? std::array<uint32_t, 16>{
                             0x6E7681, 0xFF7B72, 0x3FB950, 0xD29922,
                             0x58A6FF, 0xBC8CFF, 0x39C5CF, 0xB1BAC4,
                             0x6E7681, 0xFF7B72, 0x3FB950, 0xE3B341,
                             0x79C0FF, 0xD2A8FF, 0x56D4DD, 0xF0F6FC}
                       : std::array<uint32_t, 16>{
                             0x57606A, 0xC01C28, 0x1A7F37, 0x9A6700,
                             0x0969DA, 0x8250DF, 0x1B7C83, 0x6E7781,
                             0x8C959F, 0xCF222E, 0x2DA44E, 0xBF8700,
                             0x218BFF, 0xA475F9, 0x3192AA, 0x1F2328};
    palette.ansi[1] = packColor(theme.danger);
    palette.ansi[9] = packColor(theme.dangerHover);
    palette.ansi[2] = packColor(theme.success);
    palette.ansi[10] = packColor(theme.success);
    palette.ansi[3] = packColor(theme.warning);
    palette.ansi[11] = packColor(theme.warning);
    palette.ansi[4] = palette.cursor;
    palette.ansi[12] = packColor(theme.accentHover);
    palette.ansi[15] = palette.fg;
    return palette;
}

Theme lightMist() {
    Theme t;
    t.bg = hex(L"F7F8FA");
    t.surface = hex(L"FFFFFF");
    t.surfaceAlt = hex(L"F9FAFC");
    t.input = hex(L"F5F7FA");
    t.border = hex(L"E2E6ED");
    t.borderStrong = hex(L"D2D8E2");
    t.text = hex(L"1C2028");
    t.subtext = hex(L"848C9A");
    t.faint = hex(L"A8B0BE");
    t.accent = hex(L"2D78F5");
    t.accentHover = hex(L"428AFF");
    t.accentSoft = hex(L"E8F0FE");
    t.onAccent = hex(L"FFFFFF");
    t.hover = hex(L"F0F4FB");
    t.danger = hex(L"E24A4A");
    t.dangerHover = hex(L"EC5C5C");
    t.dangerSoft = hex(L"FDECEC");
    t.dangerBorder = hex(L"F6C8C8");
    t.success = hex(L"1CA862");
    t.warning = hex(L"E6A028");
    t.codeBg = hex(L"F6F8FC");
    t.codeBorder = hex(L"E2E6ED");
    t.link = hex(L"2D78F5");
    t.linkVisited = hex(L"BA522C");
    t.focusRing = hex(L"FFFFFF");
    t.windowCloseHover = hex(L"E81123");
    t.windowCloseText = hex(L"FFFFFF");
    t.terminal = terminalFor(t);
    return t;
}

Theme lightSand() {
    Theme t;
    t.bg = hex(L"F7F3ED");
    t.surface = hex(L"FFFDF9");
    t.surfaceAlt = hex(L"F3ECE3");
    t.input = hex(L"F7F1E9");
    t.border = hex(L"E6DCD0");
    t.borderStrong = hex(L"D4C5B5");
    t.text = hex(L"2B2723");
    t.subtext = hex(L"7E746B");
    t.faint = hex(L"A79B8F");
    t.accent = hex(L"C26A2E");
    t.accentHover = hex(L"D27A3B");
    t.accentSoft = hex(L"F8E6D5");
    t.onAccent = hex(L"FFFFFF");
    t.hover = hex(L"F1E6D9");
    t.danger = hex(L"C84A4A");
    t.dangerHover = hex(L"D95F5F");
    t.dangerSoft = hex(L"FBEAEA");
    t.dangerBorder = hex(L"EFC5C5");
    t.success = hex(L"2E8B57");
    t.warning = hex(L"D18B2C");
    t.codeBg = hex(L"F8F3ED");
    t.codeBorder = hex(L"E6DCD0");
    t.link = hex(L"B85C1D");
    t.linkVisited = hex(L"8C4A20");
    t.focusRing = hex(L"FFFFFF");
    t.windowCloseHover = hex(L"E81123");
    t.windowCloseText = hex(L"FFFFFF");
    t.terminal = terminalFor(t);
    return t;
}

Theme lightMint() {
    Theme t;
    t.bg = hex(L"F1F7F4");
    t.surface = hex(L"FFFFFF");
    t.surfaceAlt = hex(L"EAF4EF");
    t.input = hex(L"EFF8F3");
    t.border = hex(L"D8E8E0");
    t.borderStrong = hex(L"C1D8CD");
    t.text = hex(L"20302A");
    t.subtext = hex(L"6F857C");
    t.faint = hex(L"9CB0A7");
    t.accent = hex(L"1E9A73");
    t.accentHover = hex(L"23B587");
    t.accentSoft = hex(L"DDF2E9");
    t.onAccent = hex(L"FFFFFF");
    t.hover = hex(L"E4F2EB");
    t.danger = hex(L"C74A4A");
    t.dangerHover = hex(L"D95F5F");
    t.dangerSoft = hex(L"FBEAEA");
    t.dangerBorder = hex(L"EFC5C5");
    t.success = hex(L"1E9A73");
    t.warning = hex(L"C98224");
    t.codeBg = hex(L"F0F8F4");
    t.codeBorder = hex(L"D8E8E0");
    t.link = hex(L"157A5A");
    t.linkVisited = hex(L"5A4A8A");
    t.focusRing = hex(L"FFFFFF");
    t.windowCloseHover = hex(L"E81123");
    t.windowCloseText = hex(L"FFFFFF");
    t.terminal = terminalFor(t);
    return t;
}

Theme lightSakura() {
    Theme t;
    t.bg = hex(L"FBF4F6");
    t.surface = hex(L"FFFFFF");
    t.surfaceAlt = hex(L"F7E9EE");
    t.input = hex(L"FCF3F6");
    t.border = hex(L"EED8DF");
    t.borderStrong = hex(L"DDB9C5");
    t.text = hex(L"33252A");
    t.subtext = hex(L"8A737B");
    t.faint = hex(L"B39EA6");
    t.accent = hex(L"D85A8A");
    t.accentHover = hex(L"E56D9A");
    t.accentSoft = hex(L"FBE3EC");
    t.onAccent = hex(L"FFFFFF");
    t.hover = hex(L"F9EAF0");
    t.danger = hex(L"C94A5B");
    t.dangerHover = hex(L"D95F70");
    t.dangerSoft = hex(L"FBEAED");
    t.dangerBorder = hex(L"EFC5CC");
    t.success = hex(L"2E8B57");
    t.warning = hex(L"D18B2C");
    t.codeBg = hex(L"FBF4F6");
    t.codeBorder = hex(L"EED8DF");
    t.codeKeyword = hex(L"A83A68");
    t.codeString = hex(L"9B4A2E");
    t.codeComment = hex(L"6F8A5A");
    t.codeNumber = hex(L"2F7F72");
    t.link = hex(L"B83D6B");
    t.linkVisited = hex(L"8C4A6A");
    t.focusRing = hex(L"FFFFFF");
    t.windowCloseHover = hex(L"E81123");
    t.windowCloseText = hex(L"FFFFFF");
    t.terminal = terminalFor(t);
    return t;
}

Theme darkSpace() {
    Theme t;
    t.dark = true;
    t.bg = hex(L"111418");
    t.surface = hex(L"171C22");
    t.surfaceAlt = hex(L"1E252D");
    t.input = hex(L"1A2028");
    t.border = hex(L"2A323D");
    t.borderStrong = hex(L"3B4654");
    t.text = hex(L"E6EBF2");
    t.subtext = hex(L"98A3B2");
    t.faint = hex(L"6F7B8A");
    t.accent = hex(L"5B9DFF");
    t.accentHover = hex(L"74ADFF");
    t.accentSoft = hex(L"1C2B42");
    t.onAccent = hex(L"0B1220");
    t.hover = hex(L"202A36");
    t.danger = hex(L"FF6B6B");
    t.dangerHover = hex(L"FF8585");
    t.dangerSoft = hex(L"3A1F24");
    t.dangerBorder = hex(L"6B3038");
    t.success = hex(L"4DD18A");
    t.warning = hex(L"F0B44C");
    t.overlay = D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.55f);
    t.toast = D2D1::ColorF(0.04f, 0.06f, 0.08f, 0.96f);
    t.codeBg = hex(L"0F141A");
    t.codeBorder = hex(L"2A323D");
    t.codeKeyword = hex(L"82B1FF");
    t.codeString = hex(L"FFAB91");
    t.codeComment = hex(L"7BC67B");
    t.codeNumber = hex(L"7FD1B0");
    t.link = hex(L"7DB8FF");
    t.linkVisited = hex(L"C08CFF");
    t.focusRing = hex(L"0B1220");
    t.windowCloseHover = hex(L"E81123");
    t.windowCloseText = hex(L"FFFFFF");
    t.terminal = terminalFor(t);
    return t;
}

Theme darkGraphite() {
    Theme t;
    t.dark = true;
    t.bg = hex(L"141414");
    t.surface = hex(L"1B1B1B");
    t.surfaceAlt = hex(L"232323");
    t.input = hex(L"1F1F1F");
    t.border = hex(L"303030");
    t.borderStrong = hex(L"444444");
    t.text = hex(L"EDEDED");
    t.subtext = hex(L"A0A0A0");
    t.faint = hex(L"777777");
    t.accent = hex(L"E0A458");
    t.accentHover = hex(L"EFB66A");
    t.accentSoft = hex(L"33291C");
    t.onAccent = hex(L"1A1208");
    t.hover = hex(L"2A2A2A");
    t.danger = hex(L"FF6B6B");
    t.dangerHover = hex(L"FF8585");
    t.dangerSoft = hex(L"3A2020");
    t.dangerBorder = hex(L"6B3030");
    t.success = hex(L"5BD18A");
    t.warning = hex(L"E0A458");
    t.overlay = D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.58f);
    t.toast = D2D1::ColorF(0.05f, 0.05f, 0.05f, 0.96f);
    t.codeBg = hex(L"101010");
    t.codeBorder = hex(L"303030");
    t.codeKeyword = hex(L"E0A458");
    t.codeString = hex(L"FFAB91");
    t.codeComment = hex(L"8BC34A");
    t.codeNumber = hex(L"9FD3C7");
    t.link = hex(L"E0A458");
    t.linkVisited = hex(L"C08CFF");
    t.focusRing = hex(L"1A1208");
    t.windowCloseHover = hex(L"E81123");
    t.windowCloseText = hex(L"FFFFFF");
    t.terminal = terminalFor(t);
    return t;
}

Theme darkMidnight() {
    Theme t;
    t.dark = true;
    t.bg = hex(L"0D1520");
    t.surface = hex(L"131F2E");
    t.surfaceAlt = hex(L"19283A");
    t.input = hex(L"101A28");
    t.border = hex(L"25384D");
    t.borderStrong = hex(L"36516D");
    t.text = hex(L"DCE8F7");
    t.subtext = hex(L"91A6BF");
    t.faint = hex(L"667C96");
    t.accent = hex(L"4FC3F7");
    t.accentHover = hex(L"73D4FF");
    t.accentSoft = hex(L"163248");
    t.onAccent = hex(L"06121C");
    t.hover = hex(L"1B2B3F");
    t.danger = hex(L"FF6B7A");
    t.dangerHover = hex(L"FF8792");
    t.dangerSoft = hex(L"38202B");
    t.dangerBorder = hex(L"6B3040");
    t.success = hex(L"4DD1A5");
    t.warning = hex(L"F0B44C");
    t.overlay = D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.58f);
    t.toast = D2D1::ColorF(0.03f, 0.06f, 0.10f, 0.96f);
    t.codeBg = hex(L"0B1119");
    t.codeBorder = hex(L"25384D");
    t.codeKeyword = hex(L"82B1FF");
    t.codeString = hex(L"FFAB91");
    t.codeComment = hex(L"8BC34A");
    t.codeNumber = hex(L"9FD3C7");
    t.link = hex(L"70D6FF");
    t.linkVisited = hex(L"C08CFF");
    t.focusRing = hex(L"06121C");
    t.windowCloseHover = hex(L"E81123");
    t.windowCloseText = hex(L"FFFFFF");
    t.terminal = terminalFor(t);
    return t;
}

Theme darkForest() {
    Theme t;
    t.dark = true;
    t.bg = hex(L"0F1712");
    t.surface = hex(L"16221A");
    t.surfaceAlt = hex(L"1D2D23");
    t.input = hex(L"131D17");
    t.border = hex(L"293D30");
    t.borderStrong = hex(L"3B5745");
    t.text = hex(L"E3EFE7");
    t.subtext = hex(L"97AD9F");
    t.faint = hex(L"6C8373");
    t.accent = hex(L"58C98A");
    t.accentHover = hex(L"74DCA0");
    t.accentSoft = hex(L"173525");
    t.onAccent = hex(L"08120C");
    t.hover = hex(L"203328");
    t.danger = hex(L"FF6B6B");
    t.dangerHover = hex(L"FF8585");
    t.dangerSoft = hex(L"342024");
    t.dangerBorder = hex(L"60353C");
    t.success = hex(L"58C98A");
    t.warning = hex(L"F0B44C");
    t.overlay = D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.58f);
    t.toast = D2D1::ColorF(0.03f, 0.07f, 0.05f, 0.96f);
    t.codeBg = hex(L"0B120E");
    t.codeBorder = hex(L"293D30");
    t.codeKeyword = hex(L"82B1FF");
    t.codeString = hex(L"FFAB91");
    t.codeComment = hex(L"8BC34A");
    t.codeNumber = hex(L"9FD3C7");
    t.link = hex(L"7DE0A7");
    t.linkVisited = hex(L"C08CFF");
    t.focusRing = hex(L"08120C");
    t.windowCloseHover = hex(L"E81123");
    t.windowCloseText = hex(L"FFFFFF");
    t.terminal = terminalFor(t);
    return t;
}

}  // namespace

const std::vector<ThemeDefinition>& themeCatalog() {
    static const std::vector<ThemeDefinition> catalog = {
        {"light-mist", L"云雾", false, lightMist()},
        {"light-sand", L"暖沙", false, lightSand()},
        {"light-mint", L"薄荷", false, lightMint()},
        {"light-sakura", L"樱白", false, lightSakura()},
        {"dark-space", L"深空", true, darkSpace()},
        {"dark-graphite", L"石墨", true, darkGraphite()},
        {"dark-midnight", L"午夜蓝", true, darkMidnight()},
        {"dark-forest", L"松林", true, darkForest()},
    };
    return catalog;
}

const ThemeDefinition* findTheme(const std::string& id) {
    const auto& catalog = themeCatalog();
    const auto found = std::find_if(catalog.begin(), catalog.end(),
                                    [&](const ThemeDefinition& theme) {
                                        return theme.id == id;
                                    });
    return found == catalog.end() ? nullptr : &*found;
}

const ThemeDefinition& defaultTheme() { return themeCatalog().front(); }

}  // namespace ui
