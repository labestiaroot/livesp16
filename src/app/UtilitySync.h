// The UTILITY settings the engine follows besides MIDI (app/MidiHost has those): the touch strip's USER sets (the
// project's RibbonSettings: each place's target and BOTTOM / TOP VALUE, TOUCH STRIP SETTING), STRIP ACTS ON
// (ribbon.applyTo), METRONOME VOLUME (transport.metronomeVolume) and RESTART FX LFOS ON PLAY (fx.restartLfoOnPlay).
// Like MidiHost: every frame the wanted state is derived from the settings and the project and only the differences
// are posted to the engine bridge (so undo and a project open take the same path). Message thread.
#pragma once

#include "model/Project.h"

#include <array>
#include <cstdint>
#include <optional>

namespace edit
{
class CommandBus;
}
namespace engine::bridge
{
class EngineBridge;
}

namespace app
{
class SettingsValues;

class UtilitySync
{
public:
    UtilitySync(engine::bridge::EngineBridge& bridge, const SettingsValues& settings, const edit::CommandBus* bus)
        : bridge_(bridge), settings_(settings), bus_(bus)
    {
    }
    void frame();

    struct Place
    {
        int target = -1; // ParamId, −1 = empty
        float bottom = 0.0f, top = 1.0f;
        std::uint8_t kind = 0;
        std::uint8_t ccNo = 0;
        std::uint8_t channel = 0;
        std::uint8_t flags = 0;
        std::uint16_t scope = 0;
        std::uint32_t clapId = 0;
        friend bool operator== (const Place&, const Place&) = default;
    };
    struct Config
    {
        std::array<std::array<Place, model::kRibbonItems>, model::kRibbonUserSets> user {};
        int applyTo = 1, repeatZones = 0, repeatPriority = 0, metronomeVolume = 100, metronomeMonitor = 0;
        bool restartLfos = true;
        int stretchBackend = 0;    // audio.stretchBackend: 0=wsola, 1=pvoc, 2=none
        bool switchContinue = false; // scene.switchMode: 0=RESTART, 1=CONTINUE
        int sceneBpmPolicy = 1;    // scene.bpmPolicy: 0=APPLY, 1=ASK, 2=IGNORE
        bool arrangementLoop = false; // arrangement.loop: 0=STOP, 1=LOOP
        int nudgeAmount = 3;       // transport.nudgeAmount: 1..10%
        int midiCcResend = 0;      // midi.ccResend: 0=EveryTrigger, 1=OnChange
        int outputTrim = 1023;     // audio.outputTrim: 0..1023
        int samplingPreRoll = 0;   // sampling.preRoll: 0..100 ms
        friend bool operator== (const Config&, const Config&) = default;
    };
    Config wanted() const;
    std::uint64_t posts() const noexcept { return posts_; }

private:
    engine::bridge::EngineBridge& bridge_;
    const SettingsValues& settings_;
    const edit::CommandBus* bus_;
    std::optional<Config> applied_;
    std::optional<int> appliedStretchBackend_;
    std::uint64_t posts_ = 0;
};
} // namespace app
