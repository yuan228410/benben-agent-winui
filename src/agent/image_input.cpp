#include "agent/image_input.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cwctype>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

#include "core/utf8.hpp"

namespace agent {
namespace {

std::wstring lowerWide(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return value;
}

bool pathInside(const std::filesystem::path& parent,
                const std::filesystem::path& candidate) {
    if (parent.empty()) return false;
    const std::wstring parentText = lowerWide(parent.wstring());
    const std::wstring candidateText = lowerWide(candidate.wstring());
    if (candidateText == parentText) return true;
    if (candidateText.size() <= parentText.size()) return false;
    if (candidateText.compare(0, parentText.size(), parentText) != 0) return false;
    const wchar_t next = candidateText[parentText.size()];
    return next == L'\\' || next == L'/';
}

std::filesystem::path canonicalPath(const std::filesystem::path& path) {
    std::error_code error;
    const auto canonical = std::filesystem::weakly_canonical(path, error);
    return error ? path : canonical;
}

std::string extension(const std::filesystem::path& path) {
    std::string value = core::toUtf8(path.extension().wstring());
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

std::string mediaType(const std::filesystem::path& path) {
    const std::string ext = extension(path);
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".gif") return "image/gif";
    if (ext == ".webp") return "image/webp";
    if (ext == ".bmp") return "image/bmp";
    if (ext == ".png") return "image/png";
    return {};
}

std::string encodeBase64(const std::string& bytes) {
    static const char* alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string encoded;
    encoded.reserve(((bytes.size() + 2) / 3) * 4);
    for (size_t i = 0; i < bytes.size(); i += 3) {
        const uint32_t value =
            (static_cast<uint32_t>(static_cast<unsigned char>(bytes[i])) << 16) |
            ((i + 1 < bytes.size()
                  ? static_cast<uint32_t>(static_cast<unsigned char>(bytes[i + 1]))
                  : 0)
             << 8) |
            (i + 2 < bytes.size()
                 ? static_cast<uint32_t>(static_cast<unsigned char>(bytes[i + 2]))
                 : 0);
        encoded.push_back(alphabet[(value >> 18) & 63]);
        encoded.push_back(alphabet[(value >> 12) & 63]);
        encoded.push_back(i + 1 < bytes.size() ? alphabet[(value >> 6) & 63] : '=');
        encoded.push_back(i + 2 < bytes.size() ? alphabet[value & 63] : '=');
    }
    return encoded;
}

bool resolveInside(const std::string& raw, const std::filesystem::path& root,
                   std::filesystem::path& out) {
    if (raw.empty() || root.empty()) return false;
    std::filesystem::path path(core::toWide(raw));
    if (path.is_relative()) path = root / path;
    const std::filesystem::path canonical = canonicalPath(path);
    if (!pathInside(root, canonical)) return false;
    if (!std::filesystem::is_regular_file(canonical)) return false;
    out = canonical;
    return true;
}

}  // namespace

bool imageFileToDataUrl(const std::filesystem::path& path, std::string& dataUrl,
                        std::string& error) {
    dataUrl.clear();
    error.clear();
    const std::string media = mediaType(path);
    if (media.empty()) {
        error = "unsupported image type: " + core::toUtf8(path.extension().wstring());
        return false;
    }
    std::error_code sizeError;
    const uintmax_t size = std::filesystem::file_size(path, sizeError);
    if (sizeError || !std::filesystem::is_regular_file(path)) {
        error = "cannot read image: " + core::toUtf8(path.wstring());
        return false;
    }
    if (size == 0 || size > kMaxVisionImageBytes) {
        error = "image size must be between 1 byte and 10MB";
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "cannot open image: " + core::toUtf8(path.wstring());
        return false;
    }
    std::string bytes((std::istreambuf_iterator<char>(input)),
                      std::istreambuf_iterator<char>());
    if (bytes.empty() || bytes.size() > kMaxVisionImageBytes) {
        error = "image size must be between 1 byte and 10MB";
        return false;
    }
    dataUrl = "data:" + media + ";base64," + encodeBase64(bytes);
    return true;
}

bool loadImageInputs(const std::vector<std::string>& paths,
                     const std::string& workspacePath, const std::string& scratchPath,
                     std::vector<std::string>& dataUrls, std::string& error) {
    dataUrls.clear();
    error.clear();
    if (paths.empty()) {
        error = "paths is required";
        return false;
    }
    if (static_cast<int>(paths.size()) > kMaxVisionImages) {
        error = "at most 4 images are supported";
        return false;
    }
    const std::filesystem::path workspace =
        workspacePath.empty() ? std::filesystem::path()
                              : canonicalPath(std::filesystem::path(core::toWide(workspacePath)));
    const std::filesystem::path scratch =
        scratchPath.empty() ? std::filesystem::path()
                            : canonicalPath(std::filesystem::path(core::toWide(scratchPath)));
    for (const auto& raw : paths) {
        std::filesystem::path candidate;
        bool found = false;
        const std::filesystem::path requested(core::toWide(raw));
        if (requested.empty()) {
            error = "image path is empty";
            return false;
        }
        if (requested.is_absolute()) {
            candidate = canonicalPath(requested);
            found = std::filesystem::is_regular_file(candidate);
        } else {
            found = resolveInside(raw, workspace, candidate) ||
                    resolveInside(raw, scratch, candidate);
        }
        if (!found) {
            error = "image is not readable or outside the workspace: " + raw;
            return false;
        }
        if (!pathInside(workspace, candidate) && !pathInside(scratch, candidate)) {
            error = "image is outside the workspace: " + raw;
            return false;
        }
        std::string dataUrl;
        if (!imageFileToDataUrl(candidate, dataUrl, error)) return false;
        dataUrls.push_back(std::move(dataUrl));
    }
    return true;
}

}  // namespace agent
