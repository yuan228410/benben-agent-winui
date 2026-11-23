#include "ui/terminal.hpp"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

namespace ui {
namespace {

uint32_t remapColor(uint32_t value, const TerminalPalette& oldPalette,
                    const TerminalPalette& newPalette) {
    if (value == oldPalette.fg) return newPalette.fg;
    if (value == oldPalette.bg) return newPalette.bg;
    for (size_t i = 0; i < oldPalette.ansi.size(); ++i) {
        if (value == oldPalette.ansi[i]) return newPalette.ansi[i];
    }
    return value;
}

void remapCells(std::vector<TerminalCell>& cells, const TerminalPalette& oldPalette,
                const TerminalPalette& newPalette) {
    for (auto& cell : cells) {
        cell.fg = remapColor(cell.fg, oldPalette, newPalette);
        cell.bg = remapColor(cell.bg, oldPalette, newPalette);
    }
}

std::vector<int> parseParams(const std::string& body) {
    std::vector<int> values;
    int current = -1;
    for (const char c : body) {
        if (c >= '0' && c <= '9') {
            current = (current < 0 ? 0 : current) * 10 + (c - '0');
        } else if (c == ';') {
            values.push_back(current < 0 ? 0 : current);
            current = -1;
        } else if (c == '?') {
            continue;
        }
    }
    if (current >= 0) values.push_back(current);
    if (values.empty()) values.push_back(0);
    return values;
}

bool isWide(wchar_t ch) {
    const uint32_t code = static_cast<uint32_t>(ch);
    return (code >= 0x1100 && code <= 0x115F) ||
           (code >= 0x2E80 && code <= 0xA4CF) ||
           (code >= 0xAC00 && code <= 0xD7AF) ||
           (code >= 0xF900 && code <= 0xFAFF) ||
           (code >= 0xFE30 && code <= 0xFE4F) ||
           (code >= 0xFF00 && code <= 0xFF60) ||
           (code >= 0xFFE0 && code <= 0xFFE6);
}

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string percentDecode(const std::string& value) {
    std::string result;
    result.reserve(value.size());
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '%' && i + 2 < value.size()) {
            const int high = hexValue(value[i + 1]);
            const int low = hexValue(value[i + 2]);
            if (high >= 0 && low >= 0) {
                result.push_back(static_cast<char>((high << 4) | low));
                i += 2;
                continue;
            }
        }
        result.push_back(value[i]);
    }
    return result;
}

}  // namespace

TerminalBuffer::TerminalBuffer(int columns, int rows) {
    setSize(columns, rows);
}

TerminalCell TerminalBuffer::blankCell() const {
    TerminalCell cell;
    cell.fg = palette_.fg;
    cell.bg = palette_.bg;
    return cell;
}

void TerminalBuffer::setPalette(const TerminalPalette& palette) {
    const TerminalPalette old = palette_;
    palette_ = palette;
    remapCells(primary_, old, palette_);
    remapCells(alternate_, old, palette_);
    for (auto& line : history_) remapCells(line, old, palette_);
    fg_ = remapColor(fg_, old, palette_);
    bg_ = remapColor(bg_, old, palette_);
}

void TerminalBuffer::resetAttributes() {
    fg_ = palette_.fg;
    bg_ = palette_.bg;
    bold_ = false;
    underline_ = false;
    reverse_ = false;
}

void TerminalBuffer::clearRow(int y) {
    if (y < 0 || y >= rows_) return;
    auto& cells = alternateActive_ ? alternate_ : primary_;
    for (int x = 0; x < columns_; ++x) {
        cells[static_cast<size_t>(y * columns_ + x)] = blankCell();
    }
}

void TerminalBuffer::reset() {
    primary_.assign(static_cast<size_t>(columns_ * rows_), blankCell());
    alternate_.assign(static_cast<size_t>(columns_ * rows_), blankCell());
    alternateActive_ = false;
    cursorX_ = 0;
    cursorY_ = 0;
    savedX_ = 0;
    savedY_ = 0;
    scrollTop_ = 0;
    scrollBottom_ = std::max(0, rows_ - 1);
    scrollOffset_ = 0;
    history_.clear();
    cursorVisible_ = true;
    bracketedPaste_ = false;
    applicationCursor_ = false;
    lastChar_ = L' ';
    wrapPending_ = false;
    state_ = 0;
    csi_.clear();
    osc_.clear();
    currentDirectory_.clear();
    pendingUtf8_.clear();
    resetAttributes();
}

void TerminalBuffer::setSize(int columns, int rows) {
    const int oldColumns = columns_;
    const int oldRows = rows_;
    const bool fullScrollRegion = scrollTop_ == 0 && scrollBottom_ == oldRows - 1;
    std::vector<TerminalCell> oldPrimary = std::move(primary_);
    std::vector<TerminalCell> oldAlternate = std::move(alternate_);
    columns_ = std::clamp(columns, 20, 400);
    rows_ = std::clamp(rows, 5, 200);
    primary_.assign(static_cast<size_t>(columns_ * rows_), blankCell());
    alternate_.assign(static_cast<size_t>(columns_ * rows_), blankCell());
    const auto copyCells = [&](const std::vector<TerminalCell>& source,
                               std::vector<TerminalCell>& target) {
        if (source.empty()) return;
        const int copyRows = std::min(oldRows, rows_);
        const int copyColumns = std::min(oldColumns, columns_);
        for (int y = 0; y < copyRows; ++y) {
            for (int x = 0; x < copyColumns; ++x) {
                target[static_cast<size_t>(y * columns_ + x)] =
                    source[static_cast<size_t>(y * oldColumns + x)];
            }
        }
    };
    copyCells(oldPrimary, primary_);
    copyCells(oldAlternate, alternate_);
    for (auto& line : history_) {
        line.resize(static_cast<size_t>(columns_), blankCell());
    }
    cursorX_ = std::clamp(cursorX_, 0, columns_ - 1);
    cursorY_ = std::clamp(cursorY_, 0, rows_ - 1);
    if (fullScrollRegion) {
        scrollTop_ = 0;
        scrollBottom_ = rows_ - 1;
    } else {
        scrollTop_ = std::clamp(scrollTop_, 0, rows_ - 1);
        scrollBottom_ = std::clamp(scrollBottom_, scrollTop_, rows_ - 1);
        if (scrollBottom_ < scrollTop_) scrollBottom_ = rows_ - 1;
    }
    scrollOffset_ = std::clamp(scrollOffset_, 0, static_cast<int>(history_.size()));
}

void TerminalBuffer::ensureCursor() {
    cursorX_ = std::clamp(cursorX_, 0, std::max(0, columns_ - 1));
    cursorY_ = std::clamp(cursorY_, 0, std::max(0, rows_ - 1));
}

void TerminalBuffer::scrollView(int delta) {
    scrollOffset_ = std::clamp(scrollOffset_ + delta, 0,
                               static_cast<int>(history_.size()));
}

void TerminalBuffer::setScrollOffset(int offset) {
    scrollOffset_ = std::clamp(offset, 0, static_cast<int>(history_.size()));
}

void TerminalBuffer::scrollToBottom() { scrollOffset_ = 0; }

void TerminalBuffer::carriageReturn() {
    cursorX_ = 0;
    wrapPending_ = false;
}

void TerminalBuffer::lineFeed() {
    if (cursorY_ >= scrollBottom_) {
        scrollUp(scrollTop_, scrollBottom_, 1);
    } else if (cursorY_ < rows_ - 1) {
        ++cursorY_;
    }
    wrapPending_ = false;
}

void TerminalBuffer::scrollUp(int top, int bottom, int count) {
    top = std::clamp(top, 0, rows_ - 1);
    bottom = std::clamp(bottom, top, rows_ - 1);
    auto& cells = alternateActive_ ? alternate_ : primary_;
    for (int i = 0; i < count; ++i) {
        if (!alternateActive_ && top == 0 && bottom == rows_ - 1) {
            std::vector<TerminalCell> line(
                cells.begin(), cells.begin() + static_cast<std::ptrdiff_t>(columns_));
            history_.push_back(std::move(line));
            while (history_.size() > kMaxHistory) history_.pop_front();
            if (scrollOffset_ > 0 &&
                scrollOffset_ < static_cast<int>(history_.size())) {
                ++scrollOffset_;
            }
        }
        for (int y = top; y < bottom; ++y) {
            for (int x = 0; x < columns_; ++x) {
                cells[static_cast<size_t>(y * columns_ + x)] =
                    cells[static_cast<size_t>((y + 1) * columns_ + x)];
            }
        }
        for (int x = 0; x < columns_; ++x) {
            cells[static_cast<size_t>(bottom * columns_ + x)] = blankCell();
        }
    }
}

void TerminalBuffer::scrollDown(int top, int bottom, int count) {
    top = std::clamp(top, 0, rows_ - 1);
    bottom = std::clamp(bottom, top, rows_ - 1);
    auto& cells = alternateActive_ ? alternate_ : primary_;
    for (int i = 0; i < count; ++i) {
        for (int y = bottom; y > top; --y) {
            for (int x = 0; x < columns_; ++x) {
                cells[static_cast<size_t>(y * columns_ + x)] =
                    cells[static_cast<size_t>((y - 1) * columns_ + x)];
            }
        }
        for (int x = 0; x < columns_; ++x) {
            cells[static_cast<size_t>(top * columns_ + x)] = blankCell();
        }
    }
}

void TerminalBuffer::putChar(wchar_t ch, bool wide) {
    if (wrapPending_) {
        carriageReturn();
        lineFeed();
    }
    const int width = wide ? 2 : 1;
    if (cursorX_ + width > columns_) {
        carriageReturn();
        lineFeed();
    }
    auto& cells = alternateActive_ ? alternate_ : primary_;
    if (cursorY_ >= 0 && cursorY_ < rows_ && cursorX_ >= 0 &&
        cursorX_ < columns_) {
        TerminalCell cell;
        cell.text.assign(1, ch);
        cell.fg = fg_;
        cell.bg = bg_;
        cell.bold = bold_;
        cell.underline = underline_;
        cell.reverse = reverse_;
        cell.wide = wide;
        cells[static_cast<size_t>(cursorY_ * columns_ + cursorX_)] = cell;
        if (wide && cursorX_ + 1 < columns_) {
            TerminalCell continuation;
            continuation.text.clear();
            continuation.fg = fg_;
            continuation.bg = bg_;
            cells[static_cast<size_t>(cursorY_ * columns_ + cursorX_ + 1)] =
                continuation;
        }
    }
    cursorX_ += width;
    if (cursorX_ >= columns_) {
        cursorX_ = columns_ - 1;
        wrapPending_ = true;
    }
    lastChar_ = ch;
}

void TerminalBuffer::eraseLine(int mode) {
    auto& cells = alternateActive_ ? alternate_ : primary_;
    int start = 0;
    int end = columns_ - 1;
    if (mode == 0) start = cursorX_;
    else if (mode == 1) end = cursorX_;
    for (int x = start; x <= end; ++x) {
        cells[static_cast<size_t>(cursorY_ * columns_ + x)] = blankCell();
    }
}

void TerminalBuffer::eraseDisplay(int mode) {
    auto& cells = alternateActive_ ? alternate_ : primary_;
    if (mode == 2 || mode == 3) {
        for (auto& cell : cells) cell = blankCell();
        return;
    }
    if (mode == 0) {
        for (int x = cursorX_; x < columns_; ++x) {
            cells[static_cast<size_t>(cursorY_ * columns_ + x)] = blankCell();
        }
        for (int y = cursorY_ + 1; y < rows_; ++y) clearRow(y);
    } else if (mode == 1) {
        for (int y = 0; y < cursorY_; ++y) clearRow(y);
        for (int x = 0; x <= cursorX_; ++x) {
            cells[static_cast<size_t>(cursorY_ * columns_ + x)] = blankCell();
        }
    }
}

void TerminalBuffer::switchScreen(bool alternate) {
    alternateActive_ = alternate;
    cursorX_ = 0;
    cursorY_ = 0;
    scrollOffset_ = 0;
    wrapPending_ = false;
    if (alternate) {
        alternate_.assign(static_cast<size_t>(columns_ * rows_), blankCell());
    }
}

void TerminalBuffer::applySgr(const std::vector<int>& values) {
    for (size_t i = 0; i < values.size(); ++i) {
        const int value = values[i];
        if (value == 0) {
            resetAttributes();
        } else if (value == 1) {
            bold_ = true;
        } else if (value == 4) {
            underline_ = true;
        } else if (value == 7) {
            reverse_ = true;
        } else if (value == 22) {
            bold_ = false;
        } else if (value == 24) {
            underline_ = false;
        } else if (value == 27) {
            reverse_ = false;
        } else if (value >= 30 && value <= 37) {
            fg_ = palette_.ansi[static_cast<size_t>(value - 30)];
        } else if (value >= 90 && value <= 97) {
            fg_ = palette_.ansi[static_cast<size_t>(value - 90 + 8)];
        } else if (value >= 40 && value <= 47) {
            bg_ = palette_.ansi[static_cast<size_t>(value - 40)];
        } else if (value >= 100 && value <= 107) {
            bg_ = palette_.ansi[static_cast<size_t>(value - 100 + 8)];
        } else if (value == 39) {
            fg_ = palette_.fg;
        } else if (value == 49) {
            bg_ = palette_.bg;
        } else if ((value == 38 || value == 48) && i + 1 < values.size()) {
            uint32_t color = palette_.fg;
            if (values[i + 1] == 5 && i + 2 < values.size()) {
                const int index = values[i + 2];
                color = index >= 0 && index < 16
                            ? palette_.ansi[static_cast<size_t>(index)]
                            : palette_.fg;
                i += 2;
            } else if (values[i + 1] == 2 && i + 4 < values.size()) {
                color = (static_cast<uint32_t>(values[i + 2]) << 16) |
                        (static_cast<uint32_t>(values[i + 3]) << 8) |
                        static_cast<uint32_t>(values[i + 4]);
                i += 4;
            }
            if (value == 38) fg_ = color;
            else bg_ = color;
        }
    }
}

void TerminalBuffer::handleOsc(const std::string& payload) {
    std::string value;
    if (payload.rfind("7;", 0) == 0) {
        value = payload.substr(2);
    } else if (payload.rfind("9;9;", 0) == 0) {
        value = payload.substr(4);
    } else {
        return;
    }
    if (value.rfind("file://", 0) == 0) {
        value.erase(0, 7);
        const size_t slash = value.find('/');
        if (slash == std::string::npos) return;
        value.erase(0, slash);
    }
    value = percentDecode(value);
    if (value.empty() || value.front() != '/') return;
    currentDirectory_ = std::move(value);
}

void TerminalBuffer::handleCsi(char final, const std::string& body) {
    const bool privateMode = !body.empty() && body.front() == '?';
    const std::vector<int> values = parseParams(body);
    const int first = values.empty() ? 0 : values[0];
    switch (final) {
        case 'A': cursorY_ = std::max(0, cursorY_ - std::max(1, first)); break;
        case 'B': cursorY_ = std::min(rows_ - 1, cursorY_ + std::max(1, first)); break;
        case 'C': cursorX_ = std::min(columns_ - 1, cursorX_ + std::max(1, first)); break;
        case 'D': cursorX_ = std::max(0, cursorX_ - std::max(1, first)); break;
        case 'I': {
            const int count = std::max(1, first);
            for (int i = 0; i < count; ++i) {
                cursorX_ = std::min(columns_ - 1, (cursorX_ / 8 + 1) * 8);
            }
            break;
        }
        case 'Z': {
            const int count = std::max(1, first);
            for (int i = 0; i < count; ++i) {
                cursorX_ = std::max(0, ((cursorX_ - 1) / 8) * 8);
            }
            break;
        }
        case 'b': {
            const int count = std::max(1, first);
            for (int i = 0; i < count; ++i) putChar(lastChar_);
            break;
        }
        case 'E':
            cursorY_ = std::min(rows_ - 1, cursorY_ + std::max(1, first));
            carriageReturn();
            break;
        case 'F':
            cursorY_ = std::max(0, cursorY_ - std::max(1, first));
            carriageReturn();
            break;
        case 'G': cursorX_ = std::clamp(std::max(1, first) - 1, 0, columns_ - 1); break;
        case 'd': cursorY_ = std::clamp(std::max(1, first) - 1, 0, rows_ - 1); break;
        case 'H':
        case 'f': {
            const int row = values.size() > 0 ? std::max(1, values[0]) : 1;
            const int col = values.size() > 1 ? std::max(1, values[1]) : 1;
            cursorY_ = std::clamp(row - 1, 0, rows_ - 1);
            cursorX_ = std::clamp(col - 1, 0, columns_ - 1);
            wrapPending_ = false;
            break;
        }
        case 'J': eraseDisplay(first); break;
        case 'K': eraseLine(first); break;
        case 'm': applySgr(values); break;
        case 'h':
        case 'l': {
            if (privateMode) {
                for (int value : values) {
                    if (value == 1) {
                        applicationCursor_ = final == 'h';
                    } else if (value == 25) {
                        cursorVisible_ = final == 'h';
                    } else if (value == 1049 || value == 1047 || value == 47) {
                        switchScreen(final == 'h');
                    } else if (value == 2004) {
                        bracketedPaste_ = final == 'h';
                    } else if (value == 7) {
                        // auto-wrap is always enabled
                    }
                }
            }
            break;
        }
        case 'r': {
            const int top = values.size() > 0 ? std::max(1, values[0]) : 1;
            const int bottom = values.size() > 1 ? std::max(1, values[1]) : rows_;
            scrollTop_ = std::clamp(top - 1, 0, rows_ - 1);
            scrollBottom_ = std::clamp(bottom - 1, scrollTop_, rows_ - 1);
            cursorX_ = 0;
            cursorY_ = 0;
            break;
        }
        case 'L':
            scrollDown(cursorY_, scrollBottom_, std::max(1, first));
            break;
        case 'M':
            scrollUp(cursorY_, scrollBottom_, std::max(1, first));
            break;
        case 'P': {
            auto& cells = alternateActive_ ? alternate_ : primary_;
            const int count = std::max(1, first);
            for (int x = cursorX_; x < columns_; ++x) {
                const int source = x + count;
                cells[static_cast<size_t>(cursorY_ * columns_ + x)] =
                    source < columns_
                        ? cells[static_cast<size_t>(cursorY_ * columns_ + source)]
                        : blankCell();
            }
            break;
        }
        case '@': {
            auto& cells = alternateActive_ ? alternate_ : primary_;
            const int count = std::max(1, first);
            for (int x = columns_ - 1; x >= cursorX_; --x) {
                const int source = x - count;
                cells[static_cast<size_t>(cursorY_ * columns_ + x)] =
                    source >= cursorX_
                        ? cells[static_cast<size_t>(cursorY_ * columns_ + source)]
                        : blankCell();
            }
            break;
        }
        case 'X': {
            auto& cells = alternateActive_ ? alternate_ : primary_;
            for (int x = cursorX_; x < std::min(columns_, cursorX_ + std::max(1, first));
                 ++x) {
                cells[static_cast<size_t>(cursorY_ * columns_ + x)] = blankCell();
            }
            break;
        }
        case 'S': scrollUp(scrollTop_, scrollBottom_, std::max(1, first)); break;
        case 'T': scrollDown(scrollTop_, scrollBottom_, std::max(1, first)); break;
        case 's':
            savedX_ = cursorX_;
            savedY_ = cursorY_;
            break;
        case 'u':
            cursorX_ = savedX_;
            cursorY_ = savedY_;
            break;
        default: break;
    }
    ensureCursor();
}

void TerminalBuffer::feed(const std::string& bytes) {
    for (const char byte : bytes) {
        const unsigned char c = static_cast<unsigned char>(byte);
        if (state_ == 2) {
            if (c >= 0x40 && c <= 0x7e) {
                const char final = static_cast<char>(c);
                handleCsi(final, csi_);
                csi_.clear();
                state_ = 0;
            } else {
                csi_.push_back(byte);
            }
            continue;
        }
        if (state_ == 1) {
            if (c == '[') {
                csi_.clear();
                state_ = 2;
            } else if (c == ']') {
                osc_.clear();
                state_ = 3;
            } else if (c == 'P' || c == '^' || c == '_') {
                osc_.clear();
                state_ = 3;
            } else if (c == '(' || c == ')' || c == '*' || c == '+') {
                state_ = 4;
            } else if (c == '7') {
                savedX_ = cursorX_;
                savedY_ = cursorY_;
                state_ = 0;
            } else if (c == '8') {
                cursorX_ = savedX_;
                cursorY_ = savedY_;
                state_ = 0;
            } else if (c == 'D') {
                lineFeed();
                state_ = 0;
            } else if (c == 'E') {
                carriageReturn();
                lineFeed();
                state_ = 0;
            } else if (c == 'M') {
                if (cursorY_ == scrollTop_) scrollDown(scrollTop_, scrollBottom_, 1);
                else if (cursorY_ > 0) --cursorY_;
                state_ = 0;
            } else if (c == 'c') {
                reset();
            } else {
                state_ = 0;
            }
            continue;
        }
        if (state_ == 3) {
            if (c == 0x07) {
                handleOsc(osc_);
                osc_.clear();
                state_ = 0;
            } else if (c == 0x1b) {
                state_ = 5;
            } else if (osc_.size() < 8192) {
                osc_.push_back(byte);
            }
            continue;
        }
        if (state_ == 5) {
            if (c == '\\' || c == 0x07) {
                handleOsc(osc_);
                osc_.clear();
                state_ = 0;
            } else {
                state_ = 3;
                if (c == 0x1b) {
                    state_ = 5;
                } else if (osc_.size() < 8192) {
                    osc_.push_back(byte);
                }
            }
            continue;
        }
        if (state_ == 4) {
            state_ = 0;
            continue;
        }
        if (c == 0x1b) {
            state_ = 1;
            continue;
        }
        if (c < 0x20 || c == 0x7f) {
            if (c == 0x08) {
                if (cursorX_ > 0) --cursorX_;
                wrapPending_ = false;
            } else if (c == 0x09) {
                const int next = (cursorX_ / 8 + 1) * 8;
                cursorX_ = std::min(columns_ - 1, next);
            } else if (c == 0x0a || c == 0x0b || c == 0x0c) {
                lineFeed();
            } else if (c == 0x0d) {
                carriageReturn();
            }
            continue;
        }
        if (c < 0x80) {
            putChar(static_cast<wchar_t>(c));
            continue;
        }
        if (pendingUtf8_.empty()) {
            const int need = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3
                              : (c & 0xF8) == 0xF0 ? 4 : 1;
            if (need == 1) {
                putChar(static_cast<wchar_t>(c));
                continue;
            }
            pendingUtf8_.assign(1, byte);
            if (static_cast<int>(pendingUtf8_.size()) >= need) pendingUtf8_.clear();
        } else {
            pendingUtf8_.push_back(byte);
            const unsigned char lead = static_cast<unsigned char>(pendingUtf8_[0]);
            const int need = (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : 4;
            if (static_cast<int>(pendingUtf8_.size()) >= need) {
                uint32_t code = lead & (need == 2 ? 0x1F : need == 3 ? 0x0F : 0x07);
                for (size_t i = 1; i < pendingUtf8_.size(); ++i) {
                    code = (code << 6) |
                           (static_cast<unsigned char>(pendingUtf8_[i]) & 0x3F);
                }
                if (code <= 0xFFFF) putChar(static_cast<wchar_t>(code), isWide(static_cast<wchar_t>(code)));
                else putChar(L'?');
                pendingUtf8_.clear();
            }
        }
    }
}

const TerminalCell& TerminalBuffer::cell(int x, int y) const {
    static const TerminalCell blank;
    if (x < 0 || x >= columns_ || y < 0 || y >= rows_) return blank;
    const auto& cells = alternateActive_ ? alternate_ : primary_;
    return cells[static_cast<size_t>(y * columns_ + x)];
}

const TerminalCell& TerminalBuffer::viewCell(int x, int y) const {
    static const TerminalCell blank;
    if (x < 0 || x >= columns_ || y < 0 || y >= rows_) return blank;
    if (scrollOffset_ > 0 && !history_.empty()) {
        const int available = std::min(scrollOffset_, static_cast<int>(history_.size()));
        if (y < available) {
            const size_t index =
                history_.size() - static_cast<size_t>(available) + static_cast<size_t>(y);
            return history_[index][static_cast<size_t>(x)];
        }
        y -= available;
    }
    const auto& cells = alternateActive_ ? alternate_ : primary_;
    return cells[static_cast<size_t>(y * columns_ + x)];
}

std::vector<std::wstring> TerminalBuffer::plainLines() const {
    std::vector<std::wstring> lines;
    lines.reserve(static_cast<size_t>(rows_));
    for (int y = 0; y < rows_; ++y) {
        std::wstring line;
        for (int x = 0; x < columns_; ++x) {
            const auto& value = cell(x, y);
            if (value.text.empty()) continue;
            line += value.text;
        }
        while (!line.empty() && line.back() == L' ') line.pop_back();
        lines.push_back(std::move(line));
    }
    return lines;
}

}  // namespace ui
