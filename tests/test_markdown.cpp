#include <windows.h>

#include <iostream>
#include <string>
#include <vector>

#include "ui/markdown.hpp"

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at line " << __LINE__ << ": "           \
                      << #condition << "\n";                                   \
            return 1;                                                          \
        }                                                                      \
    } while (false)

int testBlocks() {
    const std::wstring source =
        L"# 标题\n\n"
        L"这是 **粗体** 和 *斜体* 以及 `code`，还有 [链接](https://example.com)。\n\n"
        L"- 项目一\n"
        L"- 项目二\n\n"
        L"1. 第一\n"
        L"2. 第二\n\n"
        L"> 引用内容\n\n"
        L"```cpp\n"
        L"int main() { return 0; }\n"
        L"```\n\n"
        L"---\n";

    const auto blocks = ui::markdown::parse(source);
    CHECK(blocks.size() >= 8);

    CHECK(blocks[0].type == ui::markdown::Block::Type::Heading);
    CHECK(blocks[0].level == 1);
    CHECK(!blocks[0].runs.empty());
    CHECK(blocks[0].runs[0].text == L"标题");

    CHECK(blocks[1].type == ui::markdown::Block::Type::Paragraph);
    bool sawBold = false;
    bool sawItalic = false;
    bool sawMono = false;
    bool sawLink = false;
    for (const auto& run : blocks[1].runs) {
        if (run.bold) sawBold = true;
        if (run.italic) sawItalic = true;
        if (run.mono) sawMono = true;
        if (!run.link.empty()) {
            sawLink = true;
            CHECK(run.link == L"https://example.com");
        }
    }
    CHECK(sawBold);
    CHECK(sawItalic);
    CHECK(sawMono);
    CHECK(sawLink);

    CHECK(blocks[2].type == ui::markdown::Block::Type::Bullet);
    CHECK(blocks[3].type == ui::markdown::Block::Type::Bullet);
    CHECK(blocks[4].type == ui::markdown::Block::Type::Numbered);
    CHECK(blocks[4].marker == L"1.");
    CHECK(blocks[5].type == ui::markdown::Block::Type::Numbered);
    CHECK(blocks[6].type == ui::markdown::Block::Type::Quote);

    bool sawCode = false;
    bool sawRule = false;
    for (const auto& block : blocks) {
        if (block.type == ui::markdown::Block::Type::Code) {
            sawCode = true;
            CHECK(block.language == L"cpp");
            CHECK(block.code.find(L"int main") != std::wstring::npos);
        }
        if (block.type == ui::markdown::Block::Type::Rule) sawRule = true;
    }
    CHECK(sawCode);
    CHECK(sawRule);
    return 0;
}

int testCommonGfm() {
    const std::wstring source =
        L"- [x] done\n"
        L"- [ ] todo\n\n"
        L"~~gone~~ and https://example.com.\n\n"
        L"> line one\n"
        L"> line two\n\n"
        L"- outer\n"
        L"  - inner\n\n"
        L"| A | B |\n"
        L"| :---: | ---: |\n"
        L"| 1 | 2 |\n\n"
        L"![alt](https://example.com/a.png \"title\")\n\n"
        L"hard one  \n"
        L"hard two\n";

    const auto blocks = ui::markdown::parse(source);
    bool sawTask = false;
    bool sawChecked = false;
    bool sawStrike = false;
    bool sawAutoLink = false;
    bool sawMultiQuote = false;
    bool sawNested = false;
    bool sawAlignedTable = false;
    bool sawImage = false;
    bool sawHardBreak = false;
    for (const auto& block : blocks) {
        if (block.type == ui::markdown::Block::Type::Bullet) {
            if (block.task) {
                sawTask = true;
                if (block.checked) sawChecked = true;
            }
            if (block.level == 1) sawNested = true;
        }
        if (block.type == ui::markdown::Block::Type::Quote) {
            std::wstring text;
            for (const auto& run : block.runs) text += run.text;
            sawMultiQuote = text.find(L"line one\nline two") != std::wstring::npos;
        }
        if (block.type == ui::markdown::Block::Type::Table &&
            block.alignments.size() >= 2 && block.alignments[0] == 1 &&
            block.alignments[1] == 2) {
            sawAlignedTable = true;
        }
        if (block.type == ui::markdown::Block::Type::Image) {
            sawImage = block.alt == L"alt" &&
                       block.url == L"https://example.com/a.png" &&
                       block.title == L"title";
        }
        std::wstring text;
        for (const auto& run : block.runs) {
            text += run.text;
            if (run.strike) sawStrike = true;
            if (run.link == L"https://example.com") sawAutoLink = true;
        }
        if (text.find(L"hard one\nhard two") != std::wstring::npos) {
            sawHardBreak = true;
        }
    }
    CHECK(sawTask);
    CHECK(sawChecked);
    CHECK(sawStrike);
    CHECK(sawAutoLink);
    CHECK(sawMultiQuote);
    CHECK(sawNested);
    CHECK(sawAlignedTable);
    CHECK(sawImage);
    CHECK(sawHardBreak);
    return 0;
}

int testTableAndEscape() {
    const std::wstring source =
        L"| **A** | `B` |\n"
        L"| --- | --- |\n"
        L"| 1 | 2 |\n\n"
        L"转义 \\*不是斜体\\* 结束\n\n"
        L"```\nunclosed fence\n";
    const auto blocks = ui::markdown::parse(source);
    CHECK(!blocks.empty());
    CHECK(blocks[0].type == ui::markdown::Block::Type::Table);
    CHECK(blocks[0].table.size() == 2);
    CHECK(blocks[0].table[0][0] == L"**A**");
    CHECK(blocks[0].table[1][1] == L"2");
    CHECK(blocks[0].tableRuns.size() == 2);
    CHECK(blocks[0].tableRuns[0].size() == 2);
    CHECK(blocks[0].tableRuns[0][0].size() == 1);
    CHECK(blocks[0].tableRuns[0][0][0].text == L"A");
    CHECK(blocks[0].tableRuns[0][0][0].bold);
    CHECK(blocks[0].tableRuns[0][1][0].text == L"B");
    CHECK(blocks[0].tableRuns[0][1][0].mono);

    CHECK(blocks[1].type == ui::markdown::Block::Type::Paragraph);
    std::wstring escaped;
    for (const auto& run : blocks[1].runs) escaped += run.text;
    CHECK(escaped.find(L"*不是斜体*") != std::wstring::npos);

    bool sawCode = false;
    for (const auto& block : blocks) {
        if (block.type == ui::markdown::Block::Type::Code) {
            sawCode = true;
            CHECK(block.code.find(L"unclosed fence") != std::wstring::npos);
        }
    }
    CHECK(sawCode);
    return 0;
}

}  // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);
    if (testBlocks() != 0) return 1;
    if (testCommonGfm() != 0) return 1;
    if (testTableAndEscape() != 0) return 1;
    std::cout << "markdown tests passed\n";
    return 0;
}

