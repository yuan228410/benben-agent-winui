#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace platform {

bool protectData(const std::string& plain, std::vector<uint8_t>& out, std::string& error);
bool unprotectData(const std::vector<uint8_t>& data, std::string& plain, std::string& error);

}  // namespace platform
