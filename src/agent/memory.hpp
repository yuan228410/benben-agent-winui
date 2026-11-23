#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace agent {

class MemoryStore {
public:
    explicit MemoryStore(std::wstring appDataDirectory = {});

    void reload(const std::wstring& workspaceRoot);

    const std::string& memory() const { return memory_; }
    const std::string& instructions() const { return instructions_; }
    const std::vector<std::string>& instructionFiles() const { return instructionFiles_; }
    const std::wstring& memoryPath() const { return memoryPath_; }
    size_t memoryBytes() const { return memorySize_; }
    int entryCount() const { return entryCount_; }
    std::string prompt() const;

    bool append(const std::string& content, std::string& error);
    bool saveAll(const std::string& content, std::string& error);
    std::vector<std::string> search(const std::string& query, int maxResults) const;

private:
    void refreshStatsLocked();

    std::wstring directory_;
    std::wstring memoryPath_;
    std::string memory_;
    std::string instructions_;
    std::vector<std::string> instructionFiles_;
    size_t memorySize_ = 0;
    int entryCount_ = 0;
};

}  // namespace agent
