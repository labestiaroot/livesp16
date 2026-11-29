// A CLAP instance as a PLUGIN track's instrument (engine/sources/InstrumentSource.h, plan §5.2 / §10.2).
//
// Refcounted (the node pattern of PR #16): the plug-in host holds one reference while the plug-in is mounted, the
// engine one while it is installed (EngineBridge::install(InstallKind::Instrument), destroy = release, run by the
// bridge's collect() on the message thread). The instance is destroyed with the last reference, always on the
// message thread, never while the audio thread can still reach it.
#pragma once

#include "engine/sources/InstrumentSource.h"
#include "plugin/clap/Instance.h"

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

    // ---- audio thread ----
    void push(const engine::notes::NoteEvent& e) noexcept override { instance_->pushNote(e); }
    void allNotesOff(int frame) noexcept override;
    bool render(const engine::BlockContext& ctx, float* l, float* r) noexcept override
    {
        return instance_->process(ctx, nullptr, nullptr, l, r);
    }
    bool sounding() const noexcept override { return instance_->sounding(); }

private:
    ~PluginInstrument() override = default;
    std::unique_ptr<clap::Instance> instance_;
    mutable std::atomic<int> refs_ {1};
};
} // namespace plugin::adapters
