// A CLAP instance as a PLUGIN track's instrument (engine/sources/InstrumentSource.h, plan §5.2 / §10.2).
//
// Refcounted (the node pattern of PR #16): the plug-in host holds one reference while the plug-in is mounted, the
// engine one while it is installed (EngineBridge::install(InstallKind::Instrument), destroy = release, run by the
// bridge's collect() on the message thread). The instance is destroyed with the last reference, always on the
// message thread, never while the audio thread can still reach it.
//
// BYPASS: the plug-in is not heard and gets no notes. The first block under BYPASS chokes every note it holds, after
// that block's own notes and not heard, so nothing is left held when BYPASS ends (PR #16's rule fix: a note sounding
// as BYPASS went on, its note-off never delivered, stayed held). Its parameter edits and requested flushes still
// reach it: it keeps running, unheard, when they wake it.
//
// STOP (sp16plugins 4.5): the block in which the sequencer stops releases every note the plug-in holds (a wildcard
// NOTE_OFF, or CC 123 in MIDI: tails ring); the second STOP chokes them (NOTE_CHOKE, or CC 120).
#pragma once

#include "engine/mod/StripPluginMod.h"
#include "engine/sources/InstrumentSource.h"
#include "plugin/clap/Instance.h"

#include <array>
#include <atomic>
#include <memory>

namespace engine::bridge
{
class EngineBridge;
}

namespace plugin::adapters
{
class PluginInstrument final : public engine::sources::InstrumentSource
{
public:
    // Message thread. Takes one reference (the caller's).
    explicit PluginInstrument(std::unique_ptr<clap::Instance> instance) noexcept;
    PluginInstrument(const PluginInstrument&) = delete;
    PluginInstrument& operator= (const PluginInstrument&) = delete;

    void retain() const noexcept { refs_.fetch_add(1, std::memory_order_relaxed); }
    void release() const noexcept; // the last one deletes (message thread)
    int refs() const noexcept { return refs_.load(std::memory_order_acquire); }
    static void releaseFn(const void* p) noexcept; // the bridge's destroy function

    // Hands one new reference to the engine for (scene, track). False = the bridge's queue is full (no reference
    // was taken).
    bool installInto(engine::bridge::EngineBridge& bridge, int scene, int track);

    clap::Instance& instance() noexcept { return *instance_; }
    const clap::Instance& instance() const noexcept { return *instance_; }

    // ---- message thread (any thread) ----
    void setBypass(bool on) noexcept { bypass_.store(on, std::memory_order_release); }
    bool bypassed() const noexcept { return bypass_.load(std::memory_order_acquire); }
    void requestAllNotesOff() noexcept
    {
        pendingAllOff_.store(true, std::memory_order_release);
        detaching_.store(true, std::memory_order_release);
    }
    void beginDetaching() noexcept { detaching_.store(true, std::memory_order_release); }
    void cancelAllNotesOff() noexcept
    {
        pendingAllOff_.store(false, std::memory_order_release);
        detaching_.store(false, std::memory_order_release);
    }

    // ---- audio thread ----
    void push(const engine::notes::NoteEvent& e) noexcept override;
    void pushStripMod(const engine::mod::StripPlugMod& ev) noexcept override;
    void allNotesOff(int frame) noexcept override;
    bool render(const engine::BlockContext& ctx, float* l, float* r) noexcept override;
    bool sounding() const noexcept override
    {
        return instance_->sounding() || pendingAllOff_.load(std::memory_order_acquire) ||
               (detaching_.load(std::memory_order_acquire) && instance_->processingNow());
    }
    // Pushed out of the engine's fades: this block detaches the instance (the detach block chokes what it holds and
    // stops processing on this thread), unheard, so the host can retire it.
    void drop(const engine::BlockContext& ctx) noexcept override;

private:
    ~PluginInstrument() override = default;
    struct StripModEntry
    {
        clap_id id = 0;
        double baseVal = 0.0;
        bool active = false;
    };
    void drainStripMods() noexcept;
    void applyStripMod(const engine::mod::StripPlugMod& ev) noexcept;
    void releaseActiveStripMods() noexcept;

    std::unique_ptr<clap::Instance> instance_;
    mutable std::atomic<int> refs_ {1};
    std::atomic<bool> bypass_ = false;
    std::atomic<bool> pendingAllOff_ {false};
    std::atomic<bool> detaching_ {false};
    // audio thread
    engine::mod::StripPlugModSpsc<32> stripMods_ {};
    std::array<StripModEntry, 32> stripModState_ {};
    bool choked_ = false; // this BYPASS's release was sent
    float bypassGain_ = 1.0f; // smooth 1-block gain ramp across bypass transitions (matches PluginEffect)
    alignas(16) std::array<float, engine::kBlockFrames> unheardL_ = {}, unheardR_ = {};
};
} // namespace plugin::adapters
