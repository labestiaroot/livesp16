// The PLUGIN tracks of a project (plan §10.2 / ADR-TWL-05 Multi-Rack): which plug-in each (scene, track) holds, and
// which of them are live. Under concurrent Multi-Rack, every populated slot across Racks 0..15 stays live (created,
// state restored, activated, installed into the engine through the bridge) so UI focus / scene switches never tear
// down or silence mounted CLAP instruments. Explicit unmount() / replace() takes a live slot down in atomic steps
// driven by idle() (save the state when replaced; detach so the audio thread stops processing; uninstall; release).
// Message thread.
#pragma once

#include "plugin/adapters/PluginInstrument.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/Instance.h"
#include "plugin/host/PluginRef.h"

#include "base/Limits.h"
#include "base/Result.h"

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace engine::bridge
{
class EngineBridge;
}
namespace plugin::clap
{
class StateStore;
}
namespace plugin::scan
{
class Scanner;
}

namespace plugin::host
{
class PluginTracks
{
public:
    static constexpr std::uint32_t kTailWaitMs = 2000; // how long a leaving slot's voices may ring before it detaches

    PluginTracks(clap::DsoRegistry& registry, engine::bridge::EngineBridge& bridge, double sampleRate,
                 clap::HostInfo info = {});
    ~PluginTracks(); // releases every live slot (the engine must no longer render them)
    PluginTracks(const PluginTracks&) = delete;
    PluginTracks& operator= (const PluginTracks&) = delete;

    // Puts plug-in `pluginId` of `path` on (scene, track) with `state` (empty = its defaults) and `bypass`; live at
    // once when the scene is in the window (bypassed from its first block). Replaces what the slot held.
    base::Result<void> mount(int scene, int track, const std::string& path, const std::string& pluginId,
                             std::span<const std::byte> state = {}, bool bypass = false);
    // A project's slot: the binary from the scanner (resolveBinary), the state from `store` (else `held`, the bytes
    // of a state the project named before it had a store to put them in; a missing or damaged state file mounts the
    // plug-in with its defaults and sets lastError()). A slot without a state but with a preset reference (a plug-in
    // that cannot save its state) loads that preset when it comes up.
    base::Result<void> mount(int scene, int track, const PluginRef& ref, const scan::Scanner& scanner,
                             const clap::StateStore& store, const std::vector<std::byte>* held = nullptr);
    // A preset load (app/PluginPresets): `fresh`, an inited, inactive instance of the slot's plug-in holding `state`
    // (stored as `stateFile`, "" = not yet), takes the live instance's place, which comes down as for an unmount; the
    // slot keeps its plug-in, BYPASS and scene. A slot whose scene is not live keeps the state only.
    base::Result<void> replace(int scene, int track, std::unique_ptr<clap::Instance> fresh,
                               std::vector<std::byte> state, const std::string& stateFile,
                               const std::string& presetRef);
    // The project's preset reference of the slot changed alone (its state did not): kept for ref().
    void setPresetRef(int scene, int track, const std::string& presetRef);
    void unmount(int scene, int track);
    // BYPASS of the slot (PluginRef::bypass): the live plug-in is not heard and gets no notes (PluginInstrument).
    void setBypass(int scene, int track, bool on);
    bool bypassed(int scene, int track) const noexcept;
    // What the project stores for the slot (stateFile: the state saveDirty() last wrote, empty = defaults).
    std::optional<PluginRef> ref(int scene, int track) const;
    // Autosave: writes the states changed since they were last written (live plug-ins that marked themselves dirty
    // or were edited, slots taken down since) into `store`. The number written; the first failure stops it. A live
    // state taken while host edits were still queued for the audio thread is written and stays dirty, so the next
    // autosave writes it again with them; `settle` (a user SAVE) saves it with them now (Instance::saveSettledState).
    base::Result<int> saveDirty(const clap::StateStore& store, bool settle = false);
    // The engine's current scene and the queued one (−1 = none).
    void setScenes(int current, int queued);
    // The UI frame: instance pumps, the steps of taking slots down, the bridge's collect; a live slot's instrument the
    // engine dropped from its fades is attached again.
    void idle(std::uint32_t nowMs);

    bool mounted(int scene, int track) const noexcept;
    bool live(int scene, int track) const noexcept;
    // Mounted, but its bring-up gave up (logged; lastError()): not retried until it is mounted again or its scene
    // leaves the window and comes back.
    bool failed(int scene, int track) const noexcept;
    bool busy() const noexcept; // slots still being taken down
    int liveCount() const noexcept; // slots currently holding a live or detaching instance
    adapters::PluginInstrument* node(int scene, int track) noexcept;
    std::uint64_t generation(int scene, int track) const noexcept; // bumps whenever the slot's live instance changes
    // The slot's state: the live instance's (saved now, with the edits still queued) or the stored bytes.
    base::Result<std::vector<std::byte>> state(int scene, int track);
    // What a save would record for the slot now, without writing it (a render's copy): a live plug-in that changed is
    // saved now (those bytes become the slot's unsaved state, which saveDirty() still writes), any other slot gives the
    // state it holds (empty = its defaults).
    base::Result<std::vector<std::byte>> stateNow(int scene, int track);
    const std::string& lastError() const noexcept { return lastError_; }
    std::uint64_t busyRetries() const noexcept { return busyRetries_; }
    bool transientBusy(int scene, int track) const noexcept
    {
        return valid(scene, track) && at(scene, track).busyTries > 0 && ! at(scene, track).failed;
    }

private:
    enum class Phase : std::uint8_t { Empty, Stored, Live, Detaching };
    struct Slot
    {
        Phase phase = Phase::Empty;
        std::string path, pluginId;
        std::vector<std::byte> state;
        std::string stateFile, presetRef; // the project's reference (PluginRef)
        bool bypass = false;
        bool stateUnsaved = false;        // `state` is newer than stateFile
        adapters::PluginInstrument* node = nullptr;
        std::unique_ptr<clap::Instance> waiting; // replace(): the instance bringUp() takes instead of creating one
        bool unmountWhenDown = false;
        bool failed = false;         // bringUp() gave up (logged): not retried until the slot is mounted again
        std::uint16_t busyTries = 0; // bringUp()s the engine's install queue refused in a row
        std::uint16_t busyBackoff = 0; // frames to wait before retrying transient bridge backpressure
        bool ringOut = true;          // a scene leaving the window: wait for its voices; an unmount: not
        bool downTimed = false;       // downSinceMs is set
        bool detachAsked = false;     // past the ring-out: the audio side was asked to let go
        std::uint32_t downSinceMs = 0;
        std::uint64_t generation = 0;
    };
    static bool valid(int scene, int track) noexcept;
    static void reset(Slot& s); // back to Empty, the generation kept
    base::Result<void> place(int scene, int track, const std::string& path, const std::string& pluginId,
                             std::span<const std::byte> state, bool bypass, const std::string& presetRef);
    bool wanted(int scene) const noexcept { return scene >= 0 && scene < base::kScenes; }
    void bringUp(int scene, int track);
    void beginDown(int scene, int track, bool ringOut);
    bool stepDown(int scene, int track, std::uint32_t nowMs); // true when finished
    Slot& at(int s, int t) { return slots_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]; }
    const Slot& at(int s, int t) const { return slots_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]; }

    clap::DsoRegistry& registry_;
    engine::bridge::EngineBridge& bridge_;
    double sampleRate_;
    clap::HostInfo info_;
    int current_ = 0, queued_ = -1;
    std::array<std::array<Slot, base::kTracks>, base::kScenes> slots_ {};
    std::string lastError_;
    std::uint64_t busyRetries_ = 0;
};
} // namespace plugin::host
