#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace core {

enum class LineEnding { None, LF, CRLF, CR, Mixed };

inline LineEnding detectLineEnding(std::string_view text) {
    size_t crlf = 0;
    size_t lf = 0;
    size_t cr = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r') {
            if (i + 1 < text.size() && text[i + 1] == '\n') {
                ++crlf;
                ++i;
            } else {
                ++cr;
            }
        } else if (text[i] == '\n') {
            ++lf;
        }
    }
    const int kinds = (crlf > 0 ? 1 : 0) + (lf > 0 ? 1 : 0) + (cr > 0 ? 1 : 0);
    if (kinds > 1) return LineEnding::Mixed;
    if (crlf > 0) return LineEnding::CRLF;
    if (lf > 0) return LineEnding::LF;
    if (cr > 0) return LineEnding::CR;
    return LineEnding::None;
}

inline const char* lineEndingName(LineEnding ending) {
    switch (ending) {
        case LineEnding::CRLF: return "CRLF";
        case LineEnding::LF: return "LF";
        case LineEnding::CR: return "CR";
        case LineEnding::Mixed: return "mixed";
        case LineEnding::None: return "none";
    }
    return "none";
}

inline std::string normalizeLineEndings(std::string_view text, LineEnding ending) {
    std::string lf;
    lf.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r') {
            if (i + 1 < text.size() && text[i + 1] == '\n') ++i;
            lf.push_back('\n');
        } else {
            lf.push_back(text[i]);
        }
    }
    if (ending == LineEnding::CRLF) {
        std::string out;
        out.reserve(lf.size() + lf.size() / 8);
        for (const char c : lf) {
            if (c == '\n') out += "\r\n";
            else out.push_back(c);
        }
        return out;
    }
    if (ending == LineEnding::CR) {
        std::replace(lf.begin(), lf.end(), '\n', '\r');
    }
    return lf;
}

inline bool hasLineBreak(std::string_view text) {
    return text.find('\n') != std::string_view::npos ||
           text.find('\r') != std::string_view::npos;
}

inline size_t countOccurrences(std::string_view text, std::string_view needle) {
    if (needle.empty()) return 0;
    size_t count = 0;
    size_t position = 0;
    while ((position = text.find(needle, position)) != std::string_view::npos) {
        ++count;
        position += needle.size();
    }
    return count;
}

inline std::string editFailureContext(std::string_view content,
                                      std::string_view oldText) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (start <= content.size()) {
        const size_t end = content.find('\n', start);
        const size_t length =
            end == std::string_view::npos ? content.size() - start : end - start;
        std::string line(content.substr(start, length));
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    std::string firstOldLine;
    for (size_t i = 0; i < oldText.size(); ++i) {
        if (oldText[i] == '\n' || oldText[i] == '\r') break;
        firstOldLine.push_back(oldText[i]);
    }
    size_t match = std::string::npos;
    if (!firstOldLine.empty()) {
        for (size_t i = 0; i < lines.size(); ++i) {
            if (lines[i].find(firstOldLine) != std::string::npos) {
                match = i;
                break;
            }
        }
    }
    std::string out;
    const size_t first = match == std::string::npos
                             ? 0
                             : (match > 2 ? match - 2 : 0);
    const size_t last = std::min(lines.size(), first + (match == std::string::npos ? 8 : 7));
    for (size_t i = first; i < last; ++i) {
        out += std::to_string(i + 1) + " | " + lines[i] + "\n";
    }
    const LineEnding ending = detectLineEnding(content);
    out += "file line endings: ";
    out += lineEndingName(ending);
    if (ending == LineEnding::Mixed) {
        out += " (normalization may require a smaller unique snippet)";
    }
    return out;
}

inline bool replaceTextWithLineEndings(std::string& content,
                                       const std::string& oldText,
                                       const std::string& newText,
                                       bool replaceAll, size_t& replaced,
                                       std::string& error) {
    replaced = 0;
    if (oldText.empty()) {
        error = "old_string must not be empty";
        return false;
    }
    struct Candidate {
        std::string oldText;
        std::string newText;
    };
    std::vector<Candidate> candidates;
    candidates.push_back({oldText, newText});
    if (hasLineBreak(oldText)) {
        const LineEnding ending = detectLineEnding(content);
        if (ending == LineEnding::CRLF || ending == LineEnding::LF ||
            ending == LineEnding::CR) {
            Candidate converted{
                normalizeLineEndings(oldText, ending),
                normalizeLineEndings(newText, ending)};
            if (converted.oldText != oldText || converted.newText != newText) {
                candidates.push_back(std::move(converted));
            }
        } else {
            const LineEnding variants[] = {LineEnding::LF, LineEnding::CRLF,
                                           LineEnding::CR};
            for (const LineEnding variant : variants) {
                Candidate converted{
                    normalizeLineEndings(oldText, variant),
                    normalizeLineEndings(newText, variant)};
                if (converted.oldText != oldText || converted.newText != newText) {
                    bool duplicate = false;
                    for (const auto& existing : candidates) {
                        if (existing.oldText == converted.oldText) {
                            duplicate = true;
                            break;
                        }
                    }
                    if (!duplicate) candidates.push_back(std::move(converted));
                }
            }
        }
    }

    const Candidate* chosen = nullptr;
    size_t matches = 0;
    for (const auto& candidate : candidates) {
        const size_t count = countOccurrences(content, candidate.oldText);
        if (count == 0) continue;
        chosen = &candidate;
        matches = count;
        break;
    }
    if (chosen == nullptr) {
        error = "old_string was not found";
        return false;
    }
    if (!replaceAll && matches > 1) {
        error = "old_string appears " + std::to_string(matches) +
                " times; make it unique or set replace_all";
        return false;
    }
    if (replaceAll) {
        size_t position = 0;
        while ((position = content.find(chosen->oldText, position)) !=
               std::string::npos) {
            content.replace(position, chosen->oldText.size(), chosen->newText);
            position += chosen->newText.size();
            ++replaced;
        }
    } else {
        const size_t position = content.find(chosen->oldText);
        content.replace(position, chosen->oldText.size(), chosen->newText);
        replaced = 1;
    }
    return true;
}

}
