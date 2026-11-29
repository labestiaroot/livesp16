// The external audio interface in the application (plan §8.2–§8.5): audio::DeviceManager runs the chosen interface
// (UTILITY › AUDIO DEVICE › AUDIO INTERFACE, the preference "audio.interface") as a secondary of the master device,
// and its bridges sit around the engine in EngineHost::process (BridgeSet: beginPeriod / collectInputs / endPeriod).
//
//   start      always INTERNAL: the saved choice is cleared when the app starts (an interface opened at boot often came
//              up silent); the user chooses the interface again once the app runs. DeviceManager's start-up settle
//              and watchdog therefore never arm now (nothing is wanted at its first setWanted()).
//   choices    INTERNAL, then every device of the platform that can be a secondary (USB interfaces; on the desktop
//              any other sound device except the master and the file / null devices), then the saved one when it
//              is not connected ("<name> (NOT CONNECTED)").
//   inputs     the engine's USB inputs 1 … 32 come from the chosen interface; only the channels the project's THRU
//              tracks use are converted (plus setExtraInputs(): the sampling source; and AUDIO IN SOURCE, the
//              preference "sync.audioSource").
//   outputs    the RoutingMatrix's map of the interface (v1 default: USB 1/2 = MAIN, 3/4 = OUT 3-4, …).
//   frame()    every UI frame: the choice, the input mask, DeviceManager::poll at most every 100 ms (and whenever the
//              system reports a change); the manager's events (connected, running, disconnected, open failed) go to
//              the notice callback (the GUI's toast).
//
// Open (HIL): the AudioFuse / unit tests of the bridge; USB ROUTING editing (the per-interface output map is the
// default or what RoutingMatrix holds); outputs of ports the master device lacks are not rendered (the engine's
// topology is fixed at start).
#pragma once

#include "audio/DeviceManager.h"
#include "audio/bridge/BridgeSet.h"
#include "hal/Audio.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace edit
{
class CommandBus;
}
namespace model
{
struct Project;
}

namespace app
{
class EngineHost;
class SettingsValues;

class ExtAudioHost
{
public:
    using Notice = std::function<void(const std::string&)>;
    static constexpr double kPollMs = 100.0;

    // `masterId`: the master device's id (never offered as an interface).
    ExtAudioHost(hal::AudioSystem& system, EngineHost& engine, SettingsValues& settings, const edit::CommandBus* bus,
                 audio::MasterInfo master, std::string masterId, audio::DeviceManager::Clock clock = {});
    ~ExtAudioHost(); // takes the bridges out of the engine and closes the devices

    void setNotice(Notice n) { notice_ = std::move(n); }
    // USB inputs routed besides the THRU tracks' (the sampler's SOURCE: SAMPLING, LIVE SAMPLING).
    void setExtraInputs(std::uint64_t usbMask) noexcept { extra_ = usbMask; }
    void frame(double nowMs);

    struct Choice
    {
        std::string label, key;
        bool connected = true;
    };
    // AUDIO INTERFACE's options after INTERNAL (the view's `interfaces`).
    std::vector<Choice> choices();
    std::string chosen() const; // the preference ("" = INTERNAL)
    // The chosen interface's name as the user knows it: the device's while it is listed, else the one saved with the
    // choice ("" = INTERNAL).
    std::string chosenName() const;
    // Option a of AUDIO INTERFACE: 0 = INTERNAL, then choices() in order. False: no such option.
    bool select(int option);

    // The master device as UTILITY › AUDIO DEVICE shows it.
    struct Master
    {
        std::string id, name;
        hal::AudioFormat format {};
        bool analogLoop = false; // the unit's filter send / return
    };
    void describeMaster(Master m) { masterDesc_ = std::move(m); }
    const Master& master() const noexcept { return masterDesc_; }

    // The chosen interface's status (nullopt: INTERNAL, or not known to the manager yet).
    std::optional<audio::DeviceStatus> status() const;
    // USB ROUTING of the chosen, running interface: "MAIN 1/2 · OUT 3-4 3/4 · IN 1-2" ("" = none running).
    std::string routingText() const;
    audio::DeviceManager& manager() noexcept { return *manager_; }
    audio::bridge::BridgeSet& bridges() noexcept { return set_; }

    // The USB inputs (bit k = USB k + 1) the project's THRU tracks use.
    static std::uint64_t usbInputsOf(const model::Project& p) noexcept;
    // The USB inputs of one input code (model/InputCodes.h; 0 for LINE and RESAMPLE).
    static std::uint64_t usbInputsOf(int inputCode) noexcept;

private:
    hal::AudioSystem& system_;
    EngineHost& engine_;
    SettingsValues& settings_;
    const edit::CommandBus* bus_;
    std::string masterId_;
    Master masterDesc_;
    audio::bridge::BridgeSet set_;
    std::unique_ptr<audio::DeviceManager> manager_;
    Notice notice_;
    std::uint64_t extra_ = 0;
    std::uint64_t usbMask_ = 0; // the USB inputs last routed (the project's | extra_)
    std::string wanted_ = "\x01"; // what the manager was told (never a real id at first)
    double lastPollMs_ = -1e18;
    std::uint64_t lastChange_ = ~std::uint64_t {0};
    std::vector<hal::AudioDeviceInfo> listed_;
    double listedMs_ = -1e18;
};
} // namespace app
