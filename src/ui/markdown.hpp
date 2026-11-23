#pragma once

#include <string>
#include <vector>

#include "ui/renderer.hpp"

namespace ui {
namespace markdown {

struct Block {
    enum class Type {
        Paragraph,
        Heading,
        Bullet,
        Numbered,
        Quote,
        Code,
        Rule,
        Table,
        Image
    };

    Type type = Type::Paragraph;
    size_t sourceStart = 0;
    size_t sourceEnd = 0;
    int level = 0;
    std::wstring marker;
    std::vector<RichRun> runs;
    std::wstring code;
    std::wstring language;
    std::vector<std::vector<std::wstring>> table;
    std::vector<std::vector<std::vector<RichRun>>> tableRuns;
    std::vector<int> alignments;
    bool task = false;
    bool checked = false;
    std::wstring url;
    std::wstring alt;
    std::wstring title;
};

std::vector<Block> parse(const std::wstring& text);

}  // namespace markdown
}  // namespace ui
