#pragma once

#include <string>

namespace storage {

class SecretStore {
public:
    SecretStore();
    explicit SecretStore(std::wstring directory);

    std::string load(const std::string& name) const;
    bool save(const std::string& name, const std::string& value, std::string& error) const;
    bool remove(const std::string& name) const;

private:
    std::wstring filePath(const std::string& name) const;
    std::wstring directory_;
};

}  // namespace storage
