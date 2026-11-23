#pragma once

#include <string>
#include <string_view>

namespace core {

std::string toUtf8(std::wstring_view text);
std::wstring toWide(std::string_view text);

}  // namespace core
