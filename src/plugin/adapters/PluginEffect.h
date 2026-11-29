// A CLAP audio effect in an FX slot (plan §10.2 "latency compensated on effects via a per-slot delay"): processes a
// stereo block in place through the plug-in and delays its output so the slot's total latency is a fixed target
// (the engine pads every path to the same latency), and the dry path (bypass, the plug-in asleep with a silent
// input, detached for a restart) by the same target, so switching between them never shifts the audio. Bypass
// changes crossfade over one block.
//
// Refcounted like PluginInstrument: the host and the engine each hold a reference; the last release deletes on the
// message thread. The FX-slot hookup (an engine-side AudioProcessor in engine/fx) is not part of this module.
#pragma once

#include "engine/BlockContext.h"
#include "plugin/clap/Instance.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace plugin::adapters
{
class PluginEffect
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

    clap::Instance& instance() noexcept { return *instance_; }

    // ---- message thread ----
    // The slot's total latency: at least the plug-in's own (re-read after a restart, see refresh()).
    void setTarget(std::uint32_t frames) noexcept;
    void refresh() noexcept; // after the instance's idle(): re-reads the plug-in latency
    std::uint32_t latency() const noexcept { return total_.load(std::memory_order_acquire); }
    void setBypass(bool on) noexcept { bypass_.store(on, std::memory_order_release); }

    // ---- audio thread ----
    void process(const engine::BlockContext& ctx, float* l, float* r) noexcept;

private:
    ~PluginEffect() = default;
    struct Delay
    {
        std::vector<float> l, r;
        std::uint32_t pos = 0;
        void push(const float* inL, const float* inR, std::uint32_t frames, std::uint32_t delay, float* outL,
                  float* outR) noexcept;
    };
    void apply() noexcept;

    std::unique_ptr<clap::Instance> instance_;
    mutable std::atomic<int> refs_ {1};
    std::atomic<std::uint32_t> target_ {0}, total_ {0}, wetDelay_ {0};
    std::atomic<bool> bypass_ {false};
    // audio thread
    Delay wet_, dry_;
    std::vector<float> scratch_;
    float wetGain_ = 1.0f; // 1 = plug-in, 0 = bypassed (ramps over a block)
};
} // namespace plugin::adapters
