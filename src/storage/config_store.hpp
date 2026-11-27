#pragma once

#include <string>

#include "application/ports/config_repository.hpp"
#include "domain/settings.hpp"

namespace storage {

using domain::AppSettings;
using domain::CloseBehavior;
using domain::ConnectionSettings;
using domain::ProviderModel;
using domain::ProviderProfile;
using domain::ToolSetting;
using domain::WindowState;

class ConfigStore : public application::ConfigRepository {
public:
    explicit ConfigStore(std::wstring directory = {});

    const std::wstring& directory() const override { return directory_; }
    const std::wstring& path() const { return path_; }

    bool load(domain::AppSettings& settings) const override;
    bool save(const domain::AppSettings& settings) const override;

private:
    std::wstring directory_;
    std::wstring path_;
};

}  // namespace storage
