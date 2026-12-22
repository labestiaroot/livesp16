#include "app/ProjectSettingsStore.h"

#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"

namespace app
{
std::optional<float> ProjectSettingsStore::get(params::SettingId id, std::uint16_t scope) const
{
    if (bus_ == nullptr)
        return std::nullopt;
    return domain::system::projectSetting(bus_->project(), params::toString(id), scope);
}

bool ProjectSettingsStore::set(params::SettingId id, std::uint16_t scope, float value)
{
    if (bus_ == nullptr)
        return false;
    return domain::system::setProjectSetting(*bus_, params::toString(id), scope, value);
}

std::optional<float> ProjectSettingsStore::get(std::string_view key, std::uint16_t scope) const
{
    if (bus_ == nullptr)
        return std::nullopt;
    return domain::system::projectSetting(bus_->project(), key, scope);
}

bool ProjectSettingsStore::set(std::string_view key, std::uint16_t scope, float value)
{
    if (bus_ == nullptr)
        return false;
    return domain::system::setProjectSetting(*bus_, key, scope, value);
}
} // namespace app
