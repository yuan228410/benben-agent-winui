#include "ui/markdown.hpp"

#include <cwchar>
#include <cwctype>
#include <utility>

namespace ui {
namespace markdown {
namespace {

bool isSpace(wchar_t c) { return c == L' ' || c == L'\t'; }

std::wstring trim(const std::wstring& value) {
    size_t start = 0;
    while (start < value.size() && isSpace(value[start])) ++start;
    size_t end = value.size();
    while (end > start && isSpace(value[end - 1])) --end;
    return value.substr(start, end - start);
}

std::wstring trimLeft(const std::wstring& value) {
    size_t start = 0;
    while (start < value.size() && isSpace(value[start])) ++start;
    return value.substr(start);
}

size_t leadingSpaces(const std::wstring& value) {
    size_t spaces = 0;
    while (spaces < value.size() && isSpace(value[spaces])) ++spaces;
    return spaces;
}

bool endsWithHardBreak(const std::wstring& value) {
    if (value.empty()) return false;
    if (value.back() == L'\\') return true;
    if (value.size() >= 2 && value[value.size() - 1] == L' ' &&
        value[value.size() - 2] == L' ') {
        return true;
    }
    return false;
}

bool isFence(const std::wstring& line, wchar_t& character, std::wstring& language) {
    const std::wstring trimmed = trimLeft(line);
    if (trimmed.empty()) return false;
    const wchar_t c = trimmed[0];
    if (c != L'`' && c != L'~') return false;
    size_t count = 0;
    while (count < trimmed.size() && trimmed[count] == c) ++count;
    if (count < 3) return false;
    language = trim(trimmed.substr(count));
    character = c;
    return true;
}

bool isFenceClose(const std::wstring& line, wchar_t character) {
    const std::wstring trimmed = trim(line);
    size_t count = 0;
    while (count < trimmed.size() && trimmed[count] == character) ++count;
    return count >= 3 && count == trimmed.size();
}

bool isFenceStart(const std::wstring& line) {
    wchar_t character = 0;
    std::wstring language;
    return isFence(line, character, language);
}

int headingLevel(const std::wstring& line, std::wstring& rest) {
    const std::wstring trimmed = trimLeft(line);
    int count = 0;
    while (count < static_cast<int>(trimmed.size()) && count < 6 && trimmed[count] == L'#') {
        ++count;
    }
    if (count == 0) return 0;
    if (count < static_cast<int>(trimmed.size()) && trimmed[count] != L' ') return 0;
    rest = trim(trimmed.substr(static_cast<size_t>(count)));
    return count;
}

bool isRule(const std::wstring& line) {
    const std::wstring trimmed = trim(line);
    if (trimmed.size() < 3) return false;
    const wchar_t c = trimmed[0];
    if (c != L'-' && c != L'*' && c != L'_') return false;
    for (const wchar_t ch : trimmed) {
        if (ch != c && ch != L' ') return false;
    }
    int count = 0;
    for (const wchar_t ch : trimmed) {
        if (ch == c) ++count;
    }
    return count >= 3;
}

bool isQuote(const std::wstring& line, std::wstring& rest) {
    const std::wstring trimmed = trimLeft(line);
    if (trimmed.empty() || trimmed[0] != L'>') return false;
    std::wstring value = trimmed.substr(1);
    if (!value.empty() && value[0] == L' ') value.erase(0, 1);
    rest = value;
    return true;
}

bool isBullet(const std::wstring& line, int& indent, std::wstring& rest) {
    const size_t spaces = leadingSpaces(line);
    if (spaces + 2 > line.size()) return false;
    const wchar_t c = line[spaces];
    if (c != L'-' && c != L'*' && c != L'+') return false;
    if (line[spaces + 1] != L' ') return false;
    indent = static_cast<int>(spaces / 2);
    rest = line.substr(spaces + 2);
    return true;
}

bool isNumbered(const std::wstring& line, int& indent, std::wstring& marker,
                std::wstring& rest) {
    const size_t spaces = leadingSpaces(line);
    size_t index = spaces;
    const size_t digitsStart = index;
    while (index < line.size() && line[index] >= L'0' && line[index] <= L'9') ++index;
    if (index == digitsStart) return false;
    if (index >= line.size() || (line[index] != L'.' && line[index] != L')')) return false;
    const wchar_t ending = line[index];
    ++index;
    if (index >= line.size() || line[index] != L' ') return false;
    marker = line.substr(digitsStart, index - digitsStart);
    if (ending == L')') marker.back() = L'.';
    indent = static_cast<int>(spaces / 2);
    rest = line.substr(index + 1);
    return true;
}

bool isTableRow(const std::wstring& line) {
    int pipes = 0;
    for (const wchar_t c : line) {
        if (c == L'|') ++pipes;
    }
    return pipes >= 2;
}

bool isTableSeparator(const std::wstring& line) {
    const std::wstring trimmed = trim(line);
    if (trimmed.size() < 3) return false;
    bool sawDash = false;
    for (const wchar_t c : trimmed) {
        if (c == L'-') {
            sawDash = true;
        } else if (c != L'|' && c != L':' && c != L' ') {
            return false;
        }
    }
    return sawDash && trimmed.find(L'|') != std::wstring::npos;
}

std::vector<std::wstring> tableCells(const std::wstring& line) {
    std::vector<std::wstring> cells;
    std::wstring current;
    for (const wchar_t c : line) {
        if (c == L'|') {
            cells.push_back(trim(current));
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    cells.push_back(trim(current));
    if (!cells.empty() && cells.front().empty()) cells.erase(cells.begin());
    if (!cells.empty() && cells.back().empty()) cells.pop_back();
    return cells;
}

std::wstring tableRowText(const std::wstring& line) {
    const auto cells = tableCells(line);
    std::wstring out;
    for (const auto& cell : cells) {
        if (cell.empty()) continue;
        if (!out.empty()) out += L"    ";
        out += cell;
    }
    return out;
}

int alignmentForCell(const std::wstring& cell) {
    if (cell.empty()) return 0;
    const bool left = cell.front() == L':';
    const bool right = cell.back() == L':';
    if (left && right) return 1;
    if (right) return 2;
    return 0;
}

bool isBlockStart(const std::wstring& line, std::wstring& rest) {
    if (isFenceStart(line)) return true;
    if (headingLevel(line, rest) > 0) return true;
    if (isRule(line)) return true;
    std::wstring quote;
    if (isQuote(line, quote)) return true;
    int indent = 0;
    std::wstring bullet;
    if (isBullet(line, indent, bullet)) return true;
    std::wstring marker;
    int numberedIndent = 0;
    if (isNumbered(line, numberedIndent, marker, rest)) return true;
    return false;
}

bool beginsWith(const std::wstring& text, size_t index, const wchar_t* value) {
    const size_t length = std::wcslen(value);
    return index + length <= text.size() && text.compare(index, length, value) == 0;
}

bool autoLinkAt(const std::wstring& text, size_t index, size_t& end, std::wstring& url) {
    if (index > 0 && std::iswalnum(text[index - 1]) != 0) return false;
    bool www = false;
    if (beginsWith(text, index, L"http://") || beginsWith(text, index, L"https://")) {
    } else if (beginsWith(text, index, L"www.")) {
        www = true;
    } else {
        return false;
    }
    size_t cursor = index;
    while (cursor < text.size() && !isSpace(text[cursor]) &&
           text[cursor] != L'<' && text[cursor] != L'>' && text[cursor] != L'"') {
        ++cursor;
    }
    while (cursor > index) {
        const wchar_t last = text[cursor - 1];
        if (last == L'.' || last == L',' || last == L';' || last == L':' ||
            last == L'!' || last == L'?' || last == L')' || last == L']' ||
            last == L'}') {
            --cursor;
        } else {
            break;
        }
    }
    if (cursor <= index) return false;
    url = text.substr(index, cursor - index);
    if (www) url = L"http://" + url;
    end = cursor;
    return true;
}

std::vector<RichRun> parseInline(const std::wstring& text) {
    std::vector<RichRun> runs;
    bool bold = false;
    bool italic = false;
    bool strike = false;

    const auto emit = [&runs, &bold, &italic, &strike](const std::wstring& piece,
                                                       bool mono = false,
                                                       const std::wstring& link = {}) {
        if (piece.empty()) return;
        RichRun run;
        run.text = piece;
        run.bold = bold;
        run.italic = italic;
        run.mono = mono;
        run.strike = strike;
        run.link = link;
        if (!runs.empty() && runs.back().bold == run.bold &&
            runs.back().italic == run.italic && runs.back().mono == run.mono &&
            runs.back().strike == run.strike && runs.back().link == run.link) {
            runs.back().text += piece;
        } else {
            runs.push_back(std::move(run));
        }
    };

    size_t index = 0;
    while (index < text.size()) {
        const wchar_t c = text[index];
        if (c == L'\\' && index + 1 < text.size()) {
            if (text[index + 1] == L'\n') {
                emit(L"\n");
                index += 2;
            } else {
                emit(std::wstring(1, text[index + 1]));
                index += 2;
            }
            continue;
        }
        if (c == L'`') {
            size_t ticks = 1;
            while (index + ticks < text.size() && text[index + ticks] == L'`') ++ticks;
            const std::wstring fence(ticks, L'`');
            const size_t end = text.find(fence, index + ticks);
            if (end != std::wstring::npos) {
                emit(text.substr(index + ticks, end - index - ticks), true);
                index = end + ticks;
                continue;
            }
        }
        if (c == L'<' && (beginsWith(text, index + 1, L"http://") ||
                          beginsWith(text, index + 1, L"https://"))) {
            const size_t end = text.find(L'>', index + 1);
            if (end != std::wstring::npos) {
                const std::wstring url = text.substr(index + 1, end - index - 1);
                emit(url, false, url);
                index = end + 1;
                continue;
            }
        }
        size_t autoEnd = 0;
        std::wstring autoUrl;
        if (autoLinkAt(text, index, autoEnd, autoUrl)) {
            emit(autoUrl, false, autoUrl);
            index = autoEnd;
            continue;
        }
        if (c == L'~' && index + 1 < text.size() && text[index + 1] == L'~') {
            strike = !strike;
            index += 2;
            continue;
        }
        if (c == L'*' || c == L'_') {
            const bool doubled = index + 1 < text.size() && text[index + 1] == c;
            if (c == L'_' && !doubled) {
                const bool previousWord = index > 0 && std::iswalnum(text[index - 1]) != 0;
                const bool nextWord =
                    index + 1 < text.size() && std::iswalnum(text[index + 1]) != 0;
                if (previousWord && nextWord) {
                    emit(L"_");
                    ++index;
                    continue;
                }
            }
            if (doubled) {
                bold = !bold;
                index += 2;
            } else {
                italic = !italic;
                ++index;
            }
            continue;
        }
        if (c == L'[') {
            const size_t close = text.find(L']', index + 1);
            if (close != std::wstring::npos && close + 1 < text.size() &&
                text[close + 1] == L'(') {
                const size_t end = text.find(L')', close + 2);
                if (end != std::wstring::npos) {
                    const std::wstring label = text.substr(index + 1, close - index - 1);
                    const std::wstring url = text.substr(close + 2, end - close - 2);
                    emit(label, false, url);
                    index = end + 1;
                    continue;
                }
            }
        }

        const size_t start = index;
        while (index < text.size()) {
            size_t candidateEnd = 0;
            std::wstring candidateUrl;
            if (autoLinkAt(text, index, candidateEnd, candidateUrl)) break;
            const wchar_t d = text[index];
            if (d == L'\\' || d == L'`' || d == L'*' || d == L'_' || d == L'[' ||
                d == L'<' || d == L'~' || d == L'\n') {
                break;
            }
            ++index;
        }
        if (index == start) {
            if (text[index] == L'\n') {
                emit(L"\n");
                ++index;
            } else {
                emit(std::wstring(1, text[index]));
                ++index;
            }
        } else {
            emit(text.substr(start, index - start));
        }
    }
    return runs;
}

std::vector<std::wstring> splitLines(const std::wstring& text,
                                     std::vector<size_t>* offsets = nullptr) {
    std::vector<std::wstring> lines;
    size_t start = 0;
    for (size_t i = 0; i <= text.size(); ++i) {
        if (i != text.size() && text[i] != L'\n') continue;
        if (offsets != nullptr) offsets->push_back(start);
        std::wstring line = text.substr(start, i - start);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        lines.push_back(std::move(line));
        start = i + 1;
    }
    return lines;
}

bool parseImageLine(const std::wstring& line, std::wstring& alt, std::wstring& url,
                    std::wstring& title) {
    const std::wstring trimmed = trim(line);
    if (trimmed.size() < 5 || trimmed.compare(0, 2, L"![") != 0) return false;
    const size_t close = trimmed.find(L"](", 2);
    if (close == std::wstring::npos) return false;
    const size_t end = trimmed.rfind(L')');
    if (end == std::wstring::npos || end <= close + 2) return false;
    alt = trimmed.substr(2, close - 2);
    std::wstring inside = trim(trimmed.substr(close + 2, end - close - 2));
    if (inside.empty()) return false;
    const size_t quote = inside.find_first_of(L"\"'");
    if (quote != std::wstring::npos) {
        const wchar_t q = inside[quote];
        const size_t quoteEnd = inside.find(q, quote + 1);
        if (quoteEnd != std::wstring::npos) {
            title = inside.substr(quote + 1, quoteEnd - quote - 1);
            inside = trim(inside.substr(0, quote));
        }
    }
    const size_t space = inside.find_first_of(L" \t");
    if (space != std::wstring::npos) {
        if (title.empty()) title = trim(inside.substr(space + 1));
        inside = inside.substr(0, space);
    }
    if (inside.empty()) return false;
    url = inside;
    return true;
}

}  // namespace

std::vector<Block> parse(const std::wstring& text) {
    std::vector<size_t> offsets;
    const std::vector<std::wstring> lines = splitLines(text, &offsets);
    std::vector<Block> blocks;
    size_t index = 0;

    while (index < lines.size()) {
        const size_t blockStart = index;
        const std::wstring& line = lines[index];
        if (trim(line).empty()) {
            ++index;
            continue;
        }

        wchar_t fenceChar = 0;
        std::wstring fenceLanguage;
        if (isFence(line, fenceChar, fenceLanguage)) {
            Block block;
            block.type = Block::Type::Code;
            block.language = fenceLanguage;
            ++index;
            std::wstring code;
            while (index < lines.size() && !isFenceClose(lines[index], fenceChar)) {
                code += lines[index];
                code.push_back(L'\n');
                ++index;
            }
            if (index < lines.size()) ++index;
            if (!code.empty() && code.back() == L'\n') code.pop_back();
            block.code = std::move(code);
        block.sourceStart = blockStart < offsets.size() ? offsets[blockStart] : 0;
        block.sourceEnd = index < offsets.size() ? offsets[index] : text.size();
        blocks.push_back(std::move(block));
            continue;
        }

        std::wstring rest;
        const int heading = headingLevel(line, rest);
        if (heading > 0) {
            Block block;
            block.type = Block::Type::Heading;
            block.level = heading;
            block.runs = parseInline(rest);
        block.sourceStart = blockStart < offsets.size() ? offsets[blockStart] : 0;
        block.sourceEnd = index < offsets.size() ? offsets[index] : text.size();
        blocks.push_back(std::move(block));
            ++index;
            continue;
        }

        if (isRule(line)) {
            Block block;
            block.type = Block::Type::Rule;
        block.sourceStart = blockStart < offsets.size() ? offsets[blockStart] : 0;
        block.sourceEnd = index < offsets.size() ? offsets[index] : text.size();
        blocks.push_back(std::move(block));
            ++index;
            continue;
        }

        std::wstring quote;
        if (isQuote(line, quote)) {
            Block block;
            block.type = Block::Type::Quote;
            std::wstring joined = trim(quote);
            ++index;
            while (index < lines.size()) {
                std::wstring nextQuote;
                if (!isQuote(lines[index], nextQuote)) break;
                joined += L"\n";
                joined += trim(nextQuote);
                ++index;
            }
            block.runs = parseInline(joined);
        block.sourceStart = blockStart < offsets.size() ? offsets[blockStart] : 0;
        block.sourceEnd = index < offsets.size() ? offsets[index] : text.size();
        blocks.push_back(std::move(block));
            continue;
        }

        int indent = 0;
        std::wstring bullet;
        if (isBullet(line, indent, bullet)) {
            Block block;
            block.type = Block::Type::Bullet;
            block.level = indent;
            std::wstring body = bullet;
            if (body.size() >= 3 && body[0] == L'[' && body[2] == L']') {
                const wchar_t state = body[1];
                if (state == L' ' || state == L'x' || state == L'X') {
                    block.task = true;
                    block.checked = state == L'x' || state == L'X';
                    body = body.size() > 3 && body[3] == L' ' ? body.substr(4)
                                                              : body.substr(3);
                }
            }
            ++index;
            while (index < lines.size()) {
                const std::wstring& next = lines[index];
                if (trim(next).empty() || leadingSpaces(next) < 2) break;
                std::wstring ignored;
                if (isBlockStart(next, ignored)) break;
                if (!endsWithHardBreak(body)) body += L' ';
                body += trim(next);
                ++index;
            }
            block.runs = parseInline(body);
        block.sourceStart = blockStart < offsets.size() ? offsets[blockStart] : 0;
        block.sourceEnd = index < offsets.size() ? offsets[index] : text.size();
        blocks.push_back(std::move(block));
            continue;
        }

        std::wstring marker;
        std::wstring numbered;
        int numberedIndent = 0;
        if (isNumbered(line, numberedIndent, marker, numbered)) {
            Block block;
            block.type = Block::Type::Numbered;
            block.level = numberedIndent;
            block.marker = marker;
            std::wstring body = numbered;
            ++index;
            while (index < lines.size()) {
                const std::wstring& next = lines[index];
                if (trim(next).empty() || leadingSpaces(next) < 2) break;
                std::wstring ignored;
                if (isBlockStart(next, ignored)) break;
                if (!endsWithHardBreak(body)) body += L' ';
                body += trim(next);
                ++index;
            }
            block.runs = parseInline(body);
        block.sourceStart = blockStart < offsets.size() ? offsets[blockStart] : 0;
        block.sourceEnd = index < offsets.size() ? offsets[index] : text.size();
        blocks.push_back(std::move(block));
            continue;
        }

        if (isTableRow(line) && index + 1 < lines.size() &&
            isTableSeparator(lines[index + 1])) {
            Block block;
            block.type = Block::Type::Table;
            const auto separators = tableCells(lines[index + 1]);
            for (const auto& cell : separators) {
                block.alignments.push_back(alignmentForCell(cell));
            }
            while (index < lines.size() && isTableRow(lines[index])) {
                if (!isTableSeparator(lines[index])) {
                    std::vector<std::wstring> cells = tableCells(lines[index]);
                    std::vector<std::vector<RichRun>> runs;
                    runs.reserve(cells.size());
                    for (const auto& cell : cells) runs.push_back(parseInline(cell));
                    block.table.push_back(std::move(cells));
                    block.tableRuns.push_back(std::move(runs));
                }
                ++index;
            }
            size_t columns = 0;
            for (const auto& row : block.table) columns = std::max(columns, row.size());
            while (block.alignments.size() < columns) block.alignments.push_back(0);
        block.sourceStart = blockStart < offsets.size() ? offsets[blockStart] : 0;
        block.sourceEnd = index < offsets.size() ? offsets[index] : text.size();
        blocks.push_back(std::move(block));
            continue;
        }

        if (isTableSeparator(line)) {
            ++index;
            continue;
        }

        std::wstring imageAlt;
        std::wstring imageUrl;
        std::wstring imageTitle;
        if (parseImageLine(line, imageAlt, imageUrl, imageTitle)) {
            Block block;
            block.type = Block::Type::Image;
            block.alt = std::move(imageAlt);
            block.url = std::move(imageUrl);
            block.title = std::move(imageTitle);
        block.sourceStart = blockStart < offsets.size() ? offsets[blockStart] : 0;
        block.sourceEnd = index < offsets.size() ? offsets[index] : text.size();
        blocks.push_back(std::move(block));
            ++index;
            continue;
        }

        std::wstring paragraph;
        bool first = true;
        bool previousHard = false;
        while (index < lines.size()) {
            const std::wstring& current = lines[index];
            if (trim(current).empty()) break;
            if (isBlockStart(current, rest)) break;
            if (isTableSeparator(current)) {
                ++index;
                continue;
            }
            const bool hard = endsWithHardBreak(current);
            std::wstring piece =
                isTableRow(current) ? tableRowText(current) : trim(current);
            if (hard) {
                while (!piece.empty() && piece.back() == L' ') piece.pop_back();
                if (!piece.empty() && piece.back() == L'\\') piece.pop_back();
            }
            if (!first) paragraph += previousHard ? L"\n" : L" ";
            paragraph += piece;
            first = false;
            previousHard = hard;
            ++index;
        }
        if (!paragraph.empty()) {
            Block block;
            block.type = Block::Type::Paragraph;
            block.runs = parseInline(paragraph);
        block.sourceStart = blockStart < offsets.size() ? offsets[blockStart] : 0;
        block.sourceEnd = index < offsets.size() ? offsets[index] : text.size();
        blocks.push_back(std::move(block));
        }
    }
    return blocks;
}

}  // namespace markdown
}  // namespace ui

