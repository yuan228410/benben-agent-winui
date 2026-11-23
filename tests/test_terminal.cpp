#include <iostream>
#include <string>

#include "ui/terminal.hpp"

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at line " << __LINE__ << ": "           \
                      << #condition << "\n";                                   \
            return 1;                                                          \
        }                                                                      \
    } while (false)

std::wstring rowText(const ui::TerminalBuffer& terminal, int row) {
    std::wstring text;
    for (int x = 0; x < terminal.columns(); ++x) {
        const auto& cell = terminal.cell(x, row);
        if (!cell.text.empty()) text += cell.text;
    }
    while (!text.empty() && text.back() == L' ') text.pop_back();
    return text;
}

int testTextAndCursor() {
    ui::TerminalBuffer terminal(20, 5);
    terminal.feed("hello");
    CHECK(rowText(terminal, 0) == L"hello");
    CHECK(terminal.cursorX() == 5);
    terminal.feed("\r\nworld");
    CHECK(rowText(terminal, 1) == L"world");
    terminal.feed("\x1b[2J\x1b[H");
    CHECK(rowText(terminal, 0).empty());
    CHECK(terminal.cursorX() == 0);
    CHECK(terminal.cursorY() == 0);
    return 0;
}

int testAnsi() {
    ui::TerminalBuffer terminal(20, 5);
    terminal.feed("abc\rX");
    CHECK(rowText(terminal, 0) == L"Xbc");
    terminal.feed("\x1b[2;3HZ");
    CHECK(rowText(terminal, 1) == L"  Z");
    terminal.feed("\x1b[31mR\x1b[0mN");
    CHECK(terminal.cell(3, 1).fg == 0xCD3131);
    CHECK(terminal.cell(4, 1).fg == 0xD8DEE9);
    terminal.feed("\x1b[?1049hALT");
    CHECK(rowText(terminal, 0) == L"ALT");
    terminal.feed("\x1b[?1049l");
    CHECK(rowText(terminal, 0) == L"Xbc R N" || rowText(terminal, 0).find(L"Xbc") !=
                                                     std::wstring::npos);
    return 0;
}

int testPaletteRemap() {
    ui::TerminalBuffer terminal(20, 5);
    terminal.feed("A\x1b[31mR");
    ui::TerminalPalette palette;
    palette.fg = 0x1F2328;
    palette.bg = 0xFFFFFF;
    palette.cursor = 0x0969DA;
    palette.ansi[1] = 0xC01C28;
    terminal.setPalette(palette);
    CHECK(terminal.cell(0, 0).fg == 0x1F2328);
    CHECK(terminal.cell(0, 0).bg == 0xFFFFFF);
    CHECK(terminal.cell(1, 0).fg == 0xC01C28);
    terminal.feed("\x1b[0mN");
    CHECK(terminal.cell(2, 0).fg == 0x1F2328);
    terminal.feed("\x1b[2J");
    CHECK(terminal.cell(0, 0).bg == 0xFFFFFF);
    CHECK(terminal.cell(0, 0).fg == 0x1F2328);
    terminal.feed("\r\n\r\n\r\n\r\n\r\n\r\n");
    CHECK(terminal.cell(0, 4).bg == 0xFFFFFF);
    return 0;
}

int testResize() {
    ui::TerminalBuffer terminal(20, 5);
    terminal.feed("one\r\ntwo");
    terminal.setSize(30, 8);
    CHECK(terminal.columns() == 30);
    CHECK(terminal.rows() == 8);
    CHECK(rowText(terminal, 0) == L"one");
    CHECK(rowText(terminal, 1) == L"two");

    ui::TerminalBuffer grown(20, 5);
    grown.setSize(20, 10);
    for (int i = 0; i < 12; ++i) {
        grown.feed(std::to_string(i) + (i + 1 < 12 ? "\r\n" : ""));
    }
    CHECK(rowText(grown, 9) == L"11");
    return 0;
}

int testWorkingDirectoryOsc() {
    ui::TerminalBuffer terminal(20, 5);
    terminal.feed("\x1b]7;file://host/home/user%20name/project\x07");
    CHECK(terminal.currentDirectory() == "/home/user name/project");
    terminal.feed("\x1b]7;file:///var/log\x1b\\");
    CHECK(terminal.currentDirectory() == "/var/log");
    terminal.feed("\x1b]9;9;/tmp/build\x07");
    CHECK(terminal.currentDirectory() == "/tmp/build");
    terminal.feed("\x1b]7;file://host\x07");
    CHECK(terminal.currentDirectory() == "/tmp/build");
    terminal.feed("\x1b[2J");
    CHECK(terminal.currentDirectory() == "/tmp/build");
    return 0;
}

int testModesAndHistory() {
    ui::TerminalBuffer terminal(20, 5);
    terminal.feed("\x1b[?2004h\x1b[?1h");
    CHECK(terminal.bracketedPaste());
    CHECK(terminal.applicationCursor());
    terminal.feed("\x1b[?2004l\x1b[?1l");
    CHECK(!terminal.bracketedPaste());
    CHECK(!terminal.applicationCursor());
    terminal.feed("\x1b]0;title\x1b\\OK");
    CHECK(rowText(terminal, 0) == L"OK");
    terminal.feed("\r\nline1\r\nline2\r\nline3\r\nline4\r\nline5\r\nline6");
    CHECK(terminal.historySize() > 0);
    terminal.scrollView(1);
    CHECK(terminal.scrollOffset() == 1);
    terminal.scrollToBottom();
    CHECK(terminal.scrollOffset() == 0);
    return 0;
}

}  // namespace

int main() {
    if (testTextAndCursor() != 0) return 1;
    if (testAnsi() != 0) return 1;
    if (testPaletteRemap() != 0) return 1;
    if (testResize() != 0) return 1;
    if (testWorkingDirectoryOsc() != 0) return 1;
    if (testModesAndHistory() != 0) return 1;
    std::cout << "terminal tests passed\n";
    return 0;
}
