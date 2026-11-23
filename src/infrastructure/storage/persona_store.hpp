#pragma once

#include <string>

#include "application/ports/persona_repository.hpp"

namespace storage {

class PersonaStore : public application::PersonaRepository {
public:
    explicit PersonaStore(std::wstring directory = {});

    const std::wstring& directory() const { return directory_; }
    const std::wstring& path() const override { return path_; }

    bool load(domain::PersonaCatalog& catalog, std::string& error) const override;
    bool save(const domain::PersonaCatalog& catalog, std::string& error) const override;
    bool reset(std::string& error) const override;

private:
    std::wstring directory_;
    std::wstring path_;
};

}  // namespace storage
