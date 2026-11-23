#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace agent {

constexpr int kMaxVisionImages = 4;
constexpr size_t kMaxVisionImageBytes = 10u * 1024u * 1024u;

bool imageFileToDataUrl(const std::filesystem::path& path, std::string& dataUrl,
                        std::string& error);
bool loadImageInputs(const std::vector<std::string>& paths,
                     const std::string& workspacePath, const std::string& scratchPath,
                     std::vector<std::string>& dataUrls, std::string& error);

}  // namespace agent
