// MIDI and sync in the application (plan §9.2, §9.3): the platform's MIDI ports in the PortManager's slots, the PRO
// DJ LINK listener, and the UTILITY settings applied to both and to the engine's MIDI stage.
//
//   slots      slot 0 = "DIN", slot 1 = "USB" (the manual's ports: SYNC SOURCE DIN / USB MIDI, MIDI OUT MODE (DIN) /
//              (USB)), 2…7 the further ports. A port with a fixed slot (the unit's DIN and USB-B) takes it; on the
//              desktop every port is assigned: it gets the slot it had last time (the preference "midi.slots", by
//              port id), else the lowest free one. Hot-plug: rescanned when the MIDI system reports a change and
//              every 2 s; a lost port leaves its slot (kept for it in the preference) and comes back to it.
//   settings   every UI frame the wanted configuration is derived from the settings (SettingsValues: the machine
//              preferences, and through the bus the project's MIDI switches and channel maps) and compared with what
//              was applied; only the differences are posted (Midi* ControlIds through the engine bridge, the port
//              routing to the PortManager, a port re-attached when its IN switch or CLOCK OFFSET changed). Undo,
//              project open and the UTILITY screens all land here the same way.
//   sync       SYNC SOURCE: INTERNAL | MIDI CLOCK on SYNC PORT p (1 = DIN, 2 = USB, ≥ 3 a further port) | PRO DJ
//              LINK (the listener runs only then; MASTER PLAYER and SYNC SETTING follow pdjl.master / pdjl.syncMode) |
//              AUDIO IN (v2, midi.syncSource 3: the beat tracker's thread runs only then; AUDIO IN OFFSET follows
//              sync.audioOffset; app/AudioBeatSync). AUDIO IN SOURCE (sync.audioSource) is the input the engine's
//              input tap takes, for the AUDIO IN sync and AUDIO INPUT BPM alike, whatever the SYNC SOURCE.
//
// Open: LINK SETTING (Ableton Link) does not exist. Controller ports (setTapped) bypass the engine's MIDI IN.
// Message thread only; the port and listener threads are the modules'.
#pragma once

#include "app/AudioBeatSync.h"
#include "base/Limits.h"
#include "midi/Merge.h"
#include "midi/PortManager.h"
#include "sync/ProDjLink.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace base::threads
{
class ThreadMap;
}
namespace edit
{
class CommandBus;
}
namespace hal
{
class MidiSystem;
}

namespace app
{
class EngineHost;
class SettingsValues;

class MidiHost
{
public:
    static constexpr int kSlots = midi::PortManager::kSlots;
    static constexpr double kRescanMs = 2000.0;

    // `bus`: the document's (the project's MIDI settings); null = the project's defaults.
    MidiHost(hal::MidiSystem& system, EngineHost& engine, const base::threads::ThreadMap& map, SettingsValues& settings,
             const edit::CommandBus* bus);
    ~MidiHost();
    MidiHost(const MidiHost&) = delete;
    MidiHost& operator=(const MidiHost&) = delete;

    // The UI frame: hot-plug, then the settings.
    void frame(double nowMs);
    void rescan(); // at once (frame() does it on a change and every kRescanMs)

    struct Slot
    {
        std::string id, name;
        bool input = false, output = false, hardwareThru = false;
        bool attached = false;
    };
    const std::array<std::optional<Slot>, kSlots>& slots() const noexcept { return slots_; }
    // MIDI PORTS / SYNC SOURCE: the port names by slot ("" = a free slot), trailing free slots left out.
    std::vector<std::string> portNames() const;
    midi::PortManager& ports() noexcept { return *ports_; }
    pdjl::ProDjLinkListener& proDjLink() noexcept { return *pdjl_; }
    AudioBeatSync& audioSync() noexcept { return *audio_; }
    std::string describe() const; // the console's "midi"
    // The controller ports (bit = slot, app/ControllerHost): their input goes to ports().takeTapped(), not to the
    // engine's MIDI IN. Applied with the settings (the ports are re-attached).
    void setTapped(std::uint32_t slots) noexcept { tapped_ = slots; }
    std::uint32_t tapped() const noexcept { return tapped_; }

    // What the settings say (exposed for tests).
    struct Config
    {
        std::array<bool, 4> in{}, out{}; // midi_rt::Enable order
        std::array<int, base::kTracks> inChannel{}, outChannel{};
        std::uint8_t inMapMode = 0, outMapMode = 0;
        std::array<std::uint8_t, base::kRacks> inRackChannel{}, outRackChannel{};
        std::array<std::array<std::uint8_t, base::kTracks>, base::kRacks> inRackTrackChannel{}, outRackTrackChannel{};
        int syncSource = 0;           // midi_rt::SyncSource
        int dinPort = 0, usbPort = 1; // MidiSyncPorts
        int clockLoss = 0;
        bool clockWhileStopped = false;
        midi::Routing routing{};
        midi::OwnOutput own{};
        std::array<bool, kSlots> portIn{};
        std::array<std::int64_t, kSlots> offsetNs{};
        std::array<bool, kSlots> tap{}; // controller ports (setTapped)
        bool pdjl = false;
        int pdjlMaster = 0, pdjlMode = 2;
        bool pdjlAllowAllPlayers = false;
        int pdjlLatencyMs = 0;
        bool audioSync = false;
        int audioOffsetMs = 0;
        int audioSource = 0;  // AUDIO IN SOURCE (sync.audioSource): the engine's input tap
        int outLatencyMs = 0; // midi.outLatency: outbound MIDI compensation (ms)
        friend bool operator==(const Config&, const Config&) noexcept;
    };
    Config wanted() const;
    std::uint64_t posts() const noexcept { return posts_; } // engine messages sent so far

private:
    void attachSlot(int slot);
    void apply(const Config& c);
    void remember();

    hal::MidiSystem& system_;
    EngineHost& engine_;
    SettingsValues& settings_;
    const edit::CommandBus* bus_;
    std::unique_ptr<midi::PortManager> ports_;
    std::unique_ptr<pdjl::ProDjLinkListener> pdjl_;
    std::unique_ptr<AudioBeatSync> audio_;
    std::array<std::optional<Slot>, kSlots> slots_{};
    std::optional<Config> applied_;
    std::uint64_t lastChange_ = ~std::uint64_t{0};
    double lastScanMs_ = -1e18;
    std::uint64_t posts_ = 0;
    std::uint32_t tapped_ = 0;
};
} // namespace app
