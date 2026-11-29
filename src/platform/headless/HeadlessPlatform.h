// The headless platform (APP_PLATFORM=headless): no window, no sound card, nothing that needs a person — CI, tests,
// batch rendering. Plan §13.
//
//   audio:   null (real-time paced), offline (stepped by the caller), file:<path.wav>
//   midi:    loopback ports loop:1 … loop:4
//   display: offscreen memory surface (setting display=offscreen; default none)
//   input:   a scripted panel (QueuedPanel::inject / tap)
//   clock:   system, or virtual (setting clock=virtual)
//   storage: one tree under data_root (default <temp>/livesp16-headless)
#pragma once

#include "hal/Platform.h"
#include "platform/shared/display/MemorySurface.h"
#include "platform/shared/input/QueuedPanel.h"
#include "platform/shared/midi/LoopbackMidi.h"
#include "platform/shared/system/BasicStorage.h"
#include "platform/shared/system/DesktopTuning.h"

#include <memory>

namespace platform::headless
{
class HeadlessAudioSystem final : public hal::AudioSystem
{
public:
    explicit HeadlessAudioSystem(const base::threads::ThreadMap& map) : map_(map) {}
    std::vector<hal::AudioDeviceInfo> list() override;
    base::Result<std::unique_ptr<hal::AudioDevice>> open(const hal::AudioRequest& request) override;

private:
    const base::threads::ThreadMap& map_;
};

class HeadlessPlatform final : public hal::Platform
{
public:
    explicit HeadlessPlatform(const hal::PlatformSettings& settings);

    std::string_view id() const noexcept override { return "headless"; }
    std::string describe() const override;
    hal::Capabilities caps() const noexcept override;
    const hal::BoardProfile& board() const noexcept override;

    hal::Clock& clock() noexcept override { return *clock_; }
    hal::AudioSystem& audio() noexcept override { return audio_; }
    hal::MidiSystem& midi() noexcept override { return midi_; }
    hal::Storage& storage() noexcept override { return storage_; }
    hal::Power& power() noexcept override { return power_; }
    hal::Sensors& sensors() noexcept override { return sensors_; }
    hal::SystemTuning& tuning() noexcept override { return tuning_; }
    hal::Display* display() noexcept override { return display_.get(); }
    hal::Panel* panel() noexcept override { return &panel_; }

    shared::QueuedPanel& scriptedPanel() noexcept { return panel_; }
    base::threads::ThreadMap& threadMap() noexcept override { return map_; }

private:
    hal::PlatformSettings settings_;
    base::threads::ThreadMap map_;
    std::unique_ptr<hal::Clock> clock_;
    HeadlessAudioSystem audio_;
    shared::LoopbackMidiSystem midi_;
    shared::BasicStorage storage_;
    hal::Power power_;
    hal::Sensors sensors_;
    shared::DesktopTuning tuning_;
    std::unique_ptr<shared::MemoryDisplay> display_;
    shared::QueuedPanel panel_;
};
} // namespace platform::headless
