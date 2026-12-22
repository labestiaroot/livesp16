// Project-scoped settings store (S3-SETTINGS): routes project-owned UTILITY keys (MIDI switches, channel maps,
// touch-strip user ranges — domain/SystemSettings) through the active edit::CommandBus. Message thread only.
#pragma once

#include "params/Ids.h"

#include <cstdint>
#include <optional>
#include <string_view>

namespace edit
{
class CommandBus;
}

namespace app
{
class ProjectSettingsStore final
{
public:
    void attach(edit::CommandBus* bus) noexcept { bus_ = bus; }
    edit::CommandBus* bus() const noexcept { return bus_; }
    bool attached() const noexcept { return bus_ != nullptr; }

    std::optional<float> get(params::SettingId id, std::uint16_t scope) const;
    bool set(params::SettingId id, std::uint16_t scope, float value);
    std::optional<float> get(std::string_view key, std::uint16_t scope) const;
    bool set(std::string_view key, std::uint16_t scope, float value);

private:
    edit::CommandBus* bus_ = nullptr;
};
} // namespace app
