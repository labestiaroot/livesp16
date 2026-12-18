// A CLAP audio effect in an FX slot (plan §10.2 "latency compensated on effects via a per-slot delay"): processes a
// stereo block in place through the plug-in and delays its output so the slot's total latency is a fixed target
// (the engine pads every path to the same latency), and the dry path (bypass, MIX, the plug-in asleep with a silent
// input, detached for a restart) by the same target, so switching between them never shifts the audio. Bypass and
// MIX changes crossfade over one block; MIX is v1's law (dry 1 − v, wet v). One the slot stops running (drop) is reset
// and starts from empty delay lines when it runs again.
//
// Refcounted like PluginInstrument: the host and the engine each hold a reference; the last release deletes on the
// message thread. The FX-slot hookup is engine/fx/FxPlugin.h: this is the hosted effect a PLUGIN slot runs
// (EngineBridge::installRaw(InstallKind::FxPlugin), destroy = release, run by the bridge's collect()); the slot passes
// its MIX and BYPASS, and drops it on the audio thread when it runs it no more.
#pragma once

#include "engine/BlockContext.h"
#include "engine/fx/FxPlugin.h"
#include "engine/mod/StripPluginMod.h"
#include "plugin/clap/Instance.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace engine::bridge
{
class EngineBridge;
}

namespace plugin::adapters
{
class PluginEffect final : public engine::fxbank::FxPlugin
{
public:
    static constexpr std::uint32_t kMaxLatency = 8192; // frames of compensation the slot can add

    // Message thread: an activated Role::Effect instance. Takes one reference (the caller's).
    explicit PluginEffect(std::unique_ptr<clap::Instance> instance);
    PluginEffect(const PluginEffect&) = delete;
    PluginEffect& operator= (const PluginEffect&) = delete;

    void retain() const noexcept { refs_.fetch_add(1, std::memory_order_relaxed); }
    void release() const noexcept;
    int refs() const noexcept { return refs_.load(std::memory_order_acquire); }
    static void releaseFn(const void* p) noexcept; // the bridge's destroy function

    // Hands one new reference to the engine for FX slot `slot` (engine::fxbank order) of `scene`. False = the bridge's
    // queue is full (no reference was taken).
    bool installInto(engine::bridge::EngineBridge& bridge, int scene, int slot);

    clap::Instance& instance() noexcept { return *instance_; }
    const clap::Instance& instance() const noexcept { return *instance_; }

    // ---- message thread ----
    // The slot's total latency: at least the plug-in's own (re-read after a restart, see refresh()).
    void setTarget(std::uint32_t frames) noexcept;
    void refresh() noexcept; // after the instance's idle(): re-reads the plug-in latency
    std::uint32_t latency() const noexcept { return total_.load(std::memory_order_acquire); }

    // ---- any thread ----
    void setBypass(bool on) noexcept override { bypass_.store(on, std::memory_order_release); }
    void setMix(float wet01) noexcept override;
    bool bypassed() const noexcept { return bypass_.load(std::memory_order_acquire); }
    float mix() const noexcept { return mix_.load(std::memory_order_acquire); }

    // ---- audio thread ----
    void process(const engine::BlockContext& ctx, float* l, float* r) noexcept;
    // The FX slot's calls (fx::HostedEffect).
    void process(const ::fx::ProcessContext& ctx, float* l, float* r) noexcept override;
    int latencySamples() const noexcept override { return static_cast<int>(latency()); }
    void drop(const ::fx::ProcessContext& ctx) noexcept override;
    // SSOT-07: queued CLAP parameter edits, a wake request or strip-mod events in the bus — the asleep slot's
    // process() must take them.
    bool pendingWake() const noexcept override;

private:
    ~PluginEffect() = default;
    struct Delay
    {
        std::vector<float> l, r;
        std::uint32_t pos = 0;
        void push(const float* inL, const float* inR, std::uint32_t frames, std::uint32_t delay, float* outL,
                  float* outR) noexcept;
        void clear(std::uint32_t delay) noexcept; // silence for the next `delay` frames read
    };
    void apply() noexcept;
    void drainStripMods() noexcept;
    void applyStripMod(const engine::mod::StripPlugMod& ev) noexcept;
    void releaseActiveStripMods() noexcept;
    static engine::BlockContext blockOf(const ::fx::ProcessContext& ctx) noexcept;

    struct StripModEntry
    {
        clap_id id = 0;
        double baseVal = 0.0;
        bool active = false;
    };

    std::unique_ptr<clap::Instance> instance_;
    mutable std::atomic<int> refs_ {1};
    std::atomic<std::uint32_t> target_ {0}, total_ {0}, wetDelay_ {0};
    std::atomic<bool> bypass_ {false};
    std::atomic<float> mix_{1.0f};
    // SSOT-04: installInto (message thread) resolves the bus and slot and publishes them (release) before the
    // scene bit is OR-ed into the mask; drainStripMods (audio thread) acquire-loads the mask first, so a set bit
    // always comes with the bus and slot it may pop with — never a half-published pair.
    std::atomic<engine::mod::StripPlugModBus*> bus_ {nullptr};
    std::atomic<int> busSlot_ {-1};
    std::atomic<std::uint16_t> busSceneMask_ {0};
    // audio thread
    std::array<StripModEntry, 32> stripModState_ {};
    Delay wet_, dry_;
    std::vector<float> scratch_;
    float wetGain_ = 1.0f; // the wet share heard: MIX while the plug-in runs, 0 bypassed (ramps over a block)
    bool resume_ = false;  // dropped: the next block empties the delay lines first
};
} // namespace plugin::adapters
