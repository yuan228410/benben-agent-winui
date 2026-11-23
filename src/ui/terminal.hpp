#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace ui {

struct TerminalPalette {
    uint32_t fg = 0xD8DEE9;
    uint32_t bg = 0x10151C;
    uint32_t cursor = 0x428AFF;
    std::array<uint32_t, 16> ansi = {
        0x000000, 0xCD3131, 0x0DBC79, 0xE5E510, 0x2472C8, 0xBC3FBC,
        0x11A8CD, 0xE5E5E5, 0x666666, 0xF14C4C, 0x23D18B, 0xF5F543,
        0x3B8EEA, 0xD670D6, 0x29B8DB, 0xFFFFFF};
};

struct TerminalCell {
    std::wstring text = L" ";
    uint32_t fg = 0xD8DEE9;
    uint32_t bg = 0x10151C;
    bool bold = false;
    bool underline = false;
    bool reverse = false;
    bool wide = false;
};

class TerminalBuffer {
public:
    TerminalBuffer(int columns = 80, int rows = 24);

    void setSize(int columns, int rows);
    void reset();
    void feed(const std::string& bytes);

    int columns() const { return columns_; }
    int rows() const { return rows_; }
    int cursorX() const { return cursorX_; }
    int cursorY() const { return cursorY_; }
    bool cursorVisible() const { return cursorVisible_; }
    bool bracketedPaste() const { return bracketedPaste_; }
    bool applicationCursor() const { return applicationCursor_; }
    int scrollOffset() const { return scrollOffset_; }
    int historySize() const { return static_cast<int>(history_.size()); }
    void scrollView(int delta);
    void setScrollOffset(int offset);
    void scrollToBottom();
    const TerminalPalette& palette() const { return palette_; }
    void setPalette(const TerminalPalette& palette);
    const std::string& currentDirectory() const { return currentDirectory_; }
    const TerminalCell& cell(int x, int y) const;
    const TerminalCell& viewCell(int x, int y) const;

    std::vector<std::wstring> plainLines() const;

private:
    void putChar(wchar_t ch, bool wide = false);
    void lineFeed();
    void carriageReturn();
    void scrollUp(int top, int bottom, int count = 1);
    void scrollDown(int top, int bottom, int count = 1);
    void eraseLine(int mode);
    void eraseDisplay(int mode);
    void handleCsi(char final, const std::string& body);
    void applySgr(const std::vector<int>& values);
    void clearRow(int y);
    TerminalCell blankCell() const;
    void resetAttributes();
    void switchScreen(bool alternate);
    void ensureCursor();
    void handleOsc(const std::string& payload);

    int columns_ = 80;
    int rows_ = 24;
    std::vector<TerminalCell> primary_;
    std::vector<TerminalCell> alternate_;
    bool alternateActive_ = false;
    int cursorX_ = 0;
    int cursorY_ = 0;
    int savedX_ = 0;
    int savedY_ = 0;
    int scrollTop_ = 0;
    int scrollBottom_ = 23;
    int scrollOffset_ = 0;
    std::deque<std::vector<TerminalCell>> history_;
    static constexpr size_t kMaxHistory = 4000;
    bool cursorVisible_ = true;
    bool bracketedPaste_ = false;
    bool applicationCursor_ = false;
    wchar_t lastChar_ = L' ';
    bool wrapPending_ = false;
    std::string pendingUtf8_;
    std::string csi_;
    std::string osc_;
    std::string currentDirectory_;
    int state_ = 0;

    TerminalPalette palette_;
    uint32_t fg_ = palette_.fg;
    uint32_t bg_ = palette_.bg;
    bool bold_ = false;
    bool underline_ = false;
    bool reverse_ = false;
};

}  // namespace ui
