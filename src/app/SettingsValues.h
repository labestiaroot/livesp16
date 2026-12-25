// The UTILITY settings' values in the application (plan §12.2): facade/aggregator over MachinePrefsStore and
// ProjectSettingsStore (S3-SETTINGS). Preserves 100% SettingsValues public API compatibility as a ParamSource the GUI's
// ModelParamSource falls back to. Message thread only.
//
// The keys the project stores (the MIDI switches and channel maps, the touch strip's user ranges:
// domain/SystemSettings) go through ProjectSettingsStore once attachProject() was called. Machine preferences and
// text/list preferences
// ("audio.interface", "library.locations") live in MachinePrefsStore. Subsystems follow machine changes by polling
// revision() (app/MidiHost, app/ExtAudioHost).
#pragma once

#include "app/MachinePrefsStore.h"
#include "app/ProjectSettingsStore.h"
#include "gui/core/ScreenHost.h"
#include "params/Ids.h"

#include <cstdint>
#include <filesystem>
#include <string>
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
    // `file` empty: values live for the process only. `deferWrites`: batch FAT32 writes via flushIfDue()/flush().
    explicit SettingsValues(std::filesystem::path file = {}, bool deferWrites = false);

    // Typed SettingId API (PR-R1).
    const gui::ColumnSpec* spec(params::SettingId id) const;
    float get(params::SettingId id, std::uint16_t scope = 0) const;
    void set(params::SettingId id, std::uint16_t scope, float value);

    // ParamSource string-boundary wrappers (delegate to typed SettingId overloads).
    const gui::ColumnSpec* spec(std::string_view key) const override;
    float get(std::string_view key, std::uint16_t scope) const override;
    void set(std::string_view key, std::uint16_t scope, float value) override;
    bool lockOf(std::string_view, std::uint16_t, int, float&) const override { return false; }
    void setLock(std::string_view, std::uint16_t, int, float) override {}

    // The project-stored keys go to `bus`'s project (null: kept in MachinePrefsStore like the rest).
    void attachProject(edit::CommandBus* bus) noexcept { project_.attach(bus); }

    // Typed global preferences (PR-D2 D-14 / D-16): default OFF (fail-closed for developer mode).
    bool sequenceFollow() const noexcept;
    void setSequenceFollow(bool on);
    bool developerMode() const noexcept;
    void setDeveloperMode(bool on);
    bool masterLimiter() const noexcept;
    void setMasterLimiter(bool on);
    // PR-B4A: touchscreen knob/slider pickup mode (0 = RELATIVE default, 1 = CATCH).
    int touchPickupMode() const noexcept;
    void setTouchPickupMode(int mode);
    // PR-B7B: waveform rendering style (0 = TWO TONE default, 1 = STANDARD) and long-name marquee scrolling (default
    // ON).
    int waveformStyle() const noexcept;
    void setWaveformStyle(int style);
    bool scrollNames() const noexcept;
    void setScrollNames(bool on);
    void setDevModeLockedOff(bool locked) noexcept { devModeLockedOff_ = locked; }
    bool isDevModeLockedOff() const noexcept { return devModeLockedOff_; }

    // Text preferences ("" when not set).
    std::string text(std::string_view key) const;
    void setText(std::string_view key, std::string value);
    // A list preference: lines of one text value.
    std::vector<std::string> list(std::string_view key) const;
    void setList(std::string_view key, const std::vector<std::string>& items);

    // Writes the changed values when there are unsaved ones; false on a write error.
    void setDeferredWrites(bool defer) noexcept { machine_.setDeferredWrites(defer); }
    bool deferredWrites() const noexcept { return machine_.deferredWrites(); }
    bool dirty() const noexcept { return machine_.dirty(); }
    bool flush() { return machine_.flush(); }
    bool flushIfDue(double nowMs) { return machine_.flushIfDue(nowMs); }
    bool save() { return machine_.save(); }
    std::size_t size() const noexcept { return machine_.size(); }
    // Bumped by every change of a preference (not of the project-stored keys: the project has its own changes).
    std::uint64_t revision() const noexcept override { return machine_.revision(); }

    // Direct store accessors (S3-SETTINGS).
    MachinePrefsStore& machinePrefs() noexcept { return machine_; }
    const MachinePrefsStore& machinePrefs() const noexcept { return machine_; }
    ProjectSettingsStore& projectSettings() noexcept { return project_; }
    const ProjectSettingsStore& projectSettings() const noexcept { return project_; }

private:
    MachinePrefsStore machine_;
    ProjectSettingsStore project_;
    bool devModeLockedOff_ = false;
};
} // namespace app
