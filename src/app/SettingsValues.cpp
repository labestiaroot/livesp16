#include "app/SettingsValues.h"

#include "gui/screens/utility/SettingsColumns.h"

#include <algorithm>
#include <cmath>

namespace app
{
SettingsValues::SettingsValues(std::filesystem::path file, bool deferWrites) : machine_(std::move(file), deferWrites) {}

const gui::ColumnSpec* SettingsValues::spec(params::SettingId id) const
{
    const auto* s = MachinePrefsStore::resolveSetting(id);
    return s != nullptr ? &s->column : nullptr;
}

const gui::ColumnSpec* SettingsValues::spec(std::string_view key) const
{
    if (const auto id = params::settingIdFromString(key))
        return spec(*id);
    const auto* s = gui::screens::utility::findSetting(key);
    return s != nullptr ? &s->column : nullptr;
}

float SettingsValues::get(params::SettingId id, std::uint16_t scope) const
{
    // PR-D2 D-19: light theme removed; canonical dark TORAIZ PRO STUDIO always maps ui.theme to 0 (dark).
    if (id == params::SettingId::UiTheme)
        return 0.0f;
    // PR-D2 D-16: fail-closed developer mode when locked off by hardware/env policy.
    if (id == params::SettingId::SystemDeveloperMode && devModeLockedOff_)
        return 0.0f;
    const auto* s = MachinePrefsStore::resolveSetting(id);
    if (s == nullptr)
        return 0.0f;
    if (const auto v = project_.get(id, scope))
        return *v;
    return machine_.get(id, scope, s->defaultAt(scope));
}

float SettingsValues::get(std::string_view key, std::uint16_t scope) const
{
    if (const auto id = params::settingIdFromString(key))
        return get(*id, scope);
    const auto* s = gui::screens::utility::findSetting(key);
    if (s == nullptr)
        return 0.0f;
    if (const auto v = project_.get(key, scope))
        return *v;
    return s->defaultAt(scope);
}

void SettingsValues::set(params::SettingId id, std::uint16_t scope, float value)
{
    if (! std::isfinite(value))
        return;
    const auto* s = MachinePrefsStore::resolveSetting(id);
    if (s == nullptr)
        return;
    // PR-D2 D-19: silently normalize any legacy theme write to dark (0).
    if (id == params::SettingId::UiTheme)
        value = 0.0f;
    // PR-D2 D-16: fail-closed when locked off by hardware/env policy.
    if (id == params::SettingId::SystemDeveloperMode && devModeLockedOff_)
        value = 0.0f;
    const float v = s->column.clamp(value);
    if (get(id, scope) == v)
        return;
    if (project_.set(id, scope, v))
        return;
    machine_.setClamped(id, scope, v);
}

void SettingsValues::set(std::string_view key, std::uint16_t scope, float value)
{
    if (! std::isfinite(value))
        return;
    if (const auto id = params::settingIdFromString(key))
    {
        set(*id, scope, value);
        return;
    }
    const auto* s = gui::screens::utility::findSetting(key);
    if (s == nullptr)
        return;
    const float v = s->column.clamp(value);
    if (get(key, scope) == v)
        return;
    project_.set(key, scope, v);
}

bool SettingsValues::sequenceFollow() const noexcept
{
    return get(params::SettingId::PlaybackSequenceFollow, 0) >= 0.5f;
}

void SettingsValues::setSequenceFollow(bool on)
{
    set(params::SettingId::PlaybackSequenceFollow, 0, on ? 1.0f : 0.0f);
}

bool SettingsValues::developerMode() const noexcept
{
    return ! devModeLockedOff_ && get(params::SettingId::SystemDeveloperMode, 0) >= 0.5f;
}

void SettingsValues::setDeveloperMode(bool on)
{
    set(params::SettingId::SystemDeveloperMode, 0, (! devModeLockedOff_ && on) ? 1.0f : 0.0f);
}

bool SettingsValues::masterLimiter() const noexcept
{
    return get(params::SettingId::AudioMasterLimiter, 0) >= 0.5f;
}

void SettingsValues::setMasterLimiter(bool on)
{
    set(params::SettingId::AudioMasterLimiter, 0, on ? 1.0f : 0.0f);
}

int SettingsValues::touchPickupMode() const noexcept
{
    return std::clamp(static_cast<int>(std::lround(get(params::SettingId::TouchPickupMode, 0))), 0, 1);
}

void SettingsValues::setTouchPickupMode(int mode)
{
    set(params::SettingId::TouchPickupMode, 0, static_cast<float>(std::clamp(mode, 0, 1)));
}

int SettingsValues::waveformStyle() const noexcept
{
    return std::clamp(static_cast<int>(std::lround(get(params::SettingId::WaveformStyle, 0))), 0, 1);
}

void SettingsValues::setWaveformStyle(int style)
{
    set(params::SettingId::WaveformStyle, 0, static_cast<float>(std::clamp(style, 0, 1)));
}

bool SettingsValues::scrollNames() const noexcept
{
    return get(params::SettingId::ScrollNames, 0) >= 0.5f;
}

void SettingsValues::setScrollNames(bool on)
{
    set(params::SettingId::ScrollNames, 0, on ? 1.0f : 0.0f);
}

std::string SettingsValues::text(std::string_view key) const
{
    return machine_.text(key);
}

void SettingsValues::setText(std::string_view key, std::string value)
{
    machine_.setText(key, std::move(value));
}

std::vector<std::string> SettingsValues::list(std::string_view key) const
{
    return machine_.list(key);
}

void SettingsValues::setList(std::string_view key, const std::vector<std::string>& items)
{
    machine_.setList(key, items);
}
} // namespace app
