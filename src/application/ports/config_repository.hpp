#pragma once

#include <string>

#include "domain/settings.hpp"

namespace application {

class ConfigRepository {
public:
    virtual ~ConfigRepository() = default;

    virtual const std::wstring& directory() const = 0;
    virtual bool load(domain::AppSettings& settings) const = 0;
    virtual bool save(const domain::AppSettings& settings) const = 0;
};

}  // namespace application
