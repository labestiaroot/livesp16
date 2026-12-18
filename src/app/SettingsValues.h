// The UTILITY settings' values in the application (plan §12.2): the keys the UTILITY screens edit that are not model
// parameters (gui::screens::utility::findSetting — machine preferences, ports, channel maps, the touch strip's user
// ranges), as a ParamSource the GUI's ModelParamSource falls back to. Values start at the table's defaults; changed ones
// are kept in a small text file (one "key scope value" per line) written when they change. Message thread only.
//
// The keys the project stores (the MIDI switches and channel maps, the touch strip's user ranges: domain/SystemSettings)
// go to the project through the bus once attachProject() was called. Besides the table's values: a few text
// preferences ("audio.interface", "library.locations"), kept in the same file ("@key text" lines). The subsystems
// follow the values by polling revision() (app/MidiHost, app/ExtAudioHost).
#pragma once

#include "gui/core/ScreenHost.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace edit
{
class CommandBus;
}

namespace app
{
class SettingsValues final : public gui::ParamSource
{
public:
    // `file` empty: values live for the process only.
    explicit SettingsValues(std::filesystem::path file = {});

    const gui::ColumnSpec* spec(std::string_view key) const override;
    float get(std::string_view key, std::uint16_t scope) const override;
    void set(std::string_view key, std::uint16_t scope, float value) override;
    bool lockOf(std::string_view, std::uint16_t, int, float&) const override { return false; }
    void setLock(std::string_view, std::uint16_t, int, float) override {}

    // The project-stored keys go to `bus`'s project (null: kept here like the rest).
    void attachProject(edit::CommandBus* bus) noexcept { bus_ = bus; }

    // Typed global preferences (PR-D2 D-14 / D-16): default OFF (fail-closed for developer mode).
    bool sequenceFollow() const noexcept;
    void setSequenceFollow(bool on);
    bool developerMode() const noexcept;
    void setDeveloperMode(bool on);
    bool masterLimiter() const noexcept;
    void setMasterLimiter(bool on);
    void setDevModeLockedOff(bool locked) noexcept { devModeLockedOff_ = locked; }
    bool isDevModeLockedOff() const noexcept { return devModeLockedOff_; }

    // Text preferences ("" when not set).
    std::string text(std::string_view key) const;
    void setText(std::string_view key, std::string value);
    // A list preference: lines of one text value.
    std::vector<std::string> list(std::string_view key) const;
    void setList(std::string_view key, const std::vector<std::string>& items);

    // Writes the changed values when there are unsaved ones; false on a write error.
    bool save();
    std::size_t size() const noexcept { return values_.size(); }
    // Bumped by every change of a preference (not of the project-stored keys: the project has its own changes).
    std::uint64_t revision() const noexcept override { return revision_; }

private:
    struct SettingKeyLess
    {
        using is_transparent = void;
        static std::string_view keyOf(const std::pair<std::string, std::uint16_t>& p) noexcept { return p.first; }
        static std::string_view keyOf(const std::pair<std::string_view, std::uint16_t>& p) noexcept { return p.first; }
        template <typename A, typename B>
        bool operator()(const A& a, const B& b) const noexcept
        {
            const auto ka = keyOf(a), kb = keyOf(b);
            return ka != kb ? ka < kb : a.second < b.second;
        }
    };

    void load();
    std::filesystem::path file_;
    std::map<std::pair<std::string, std::uint16_t>, float, SettingKeyLess> values_;
    std::map<std::string, std::string, std::less<>> texts_;
    edit::CommandBus* bus_ = nullptr;
    std::uint64_t revision_ = 0;
    bool unsaved_ = false;
    bool devModeLockedOff_ = false;
};
} // namespace app
