#pragma once

#include <string>

#include "domain/persona.hpp"

namespace application {

class PersonaRepository {
public:
    virtual ~PersonaRepository() = default;

    virtual const std::wstring& path() const = 0;
    virtual bool load(domain::PersonaCatalog& catalog, std::string& error) const = 0;
    virtual bool save(const domain::PersonaCatalog& catalog, std::string& error) const = 0;
    virtual bool reset(std::string& error) const = 0;
};

}  // namespace application
