// Real-time audio contract for hosted plugins (CLAP, LV2, Tier S native engines).
//
// Lives in core/audio/ so engine/ consumes it with zero knowledge of dynamic loading or plugin SDKs,
// while services/plugin/ implements it around dynamically loaded CLAP/LV2 instances or native synths.
//
// Lifetime: intrusive atomic reference count (mirrors core::audio::SampleBuffer).
//   - The plugin service owns one reference while the plugin is mounted on a track / FX / MIDI FX slot.
//   - Posting ObjectSwap{SwapSlot::TrackPlugin / InsertPlugin* / BusPlugin / MidiFxPlugin*, ...} retains one ref.
//   - When replaced or cleared, Engine's RetireQueue invokes releasePluginNode() on the message thread.
//   - The instance is destroyed only when the last reference drops (always on the message thread).
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace core::audio
{
struct PluginProcessContext
{
    double sampleRate = 44100.0;
    double bpm = 120.0;
    double ppqStart = 0.0;
    double ppqEnd = 0.0;
    int frames = 64;
    bool playing = false;
    bool startedThisBlock = false;
    bool stoppedThisBlock = false;
    const float* sidechainL = nullptr;
    const float* sidechainR = nullptr;
};

struct PluginMidiEvent
{
    std::uint8_t frame = 0;
    std::uint8_t status = 0; // 0x90 Note On, 0x80 Note Off, 0xB0 CC, 0xE0 Pitch Bend, 0x00 All Notes Off
    std::uint8_t data1 = 0;
    std::uint8_t data2 = 0;
};

struct PluginMidiBuffer
{
    static constexpr int kMaxEvents = 64;
    std::array<PluginMidiEvent, kMaxEvents> events{};
    int count = 0;

    void clear() noexcept { count = 0; }
    bool push(std::uint8_t frame, std::uint8_t status, std::uint8_t d1, std::uint8_t d2) noexcept
    {
        if (count >= kMaxEvents)
            return false;
        events[static_cast<std::size_t>(count++)] = {frame, status, d1, d2};
        return true;
    }
};

class PluginAudioNode
{
public:
    virtual ~PluginAudioNode() = default;

    void retain() const noexcept { refs_.fetch_add(1, std::memory_order_relaxed); }
    void release() const noexcept
    {
        if (refs_.fetch_sub(1, std::memory_order_acq_rel) == 1)
            delete this;
    }

    // ---- audio thread (strictly real-time: noexcept, no alloc, no locks, no I/O) ----
    virtual void noteOn(int frame, int note, float velocity) noexcept = 0;
    virtual void noteOff(int frame, int note) noexcept = 0;
    virtual void allNotesOff(int frame) noexcept = 0;
    // Renders `ctx.frames` stereo samples into outL / outR (overwriting).
    // Returns false when silent / bypassed / idle (outL / outR left untouched).
    virtual bool process(const PluginProcessContext& ctx, float* outL, float* outR) noexcept = 0;
    virtual void resetEffect() noexcept {}
    virtual int effectLatency() const noexcept { return 0; }
    virtual void processEffect(const PluginProcessContext&, float*, float*) noexcept {}
    // Transforms or generates MIDI events in-place for MidiFxSlot[0..2] before instrument/track rendering.
    virtual void processMidi(const PluginProcessContext&, PluginMidiBuffer&) noexcept {}
    virtual void requestMicroFade() noexcept {}
    virtual bool active() const noexcept = 0;

    // ---- lightweight static capabilities (noexcept, RT-safe) ----
    virtual bool supportsSidechain() const noexcept { return false; }
    virtual bool isMidiEffect() const noexcept { return false; }
    virtual int cpuTierHint() const noexcept { return 0; } // 0=S, 1=A, 2=B, 3=C
    virtual bool allowInRack64() const noexcept { return true; }
    virtual bool isPolyphonic() const noexcept { return true; }

private:
    mutable std::atomic<int> refs_{1};
};

// RetireQueue / SwapTable destroy callback (runs on the message thread).
inline void releasePluginNode(const void* ptr) noexcept
{
    if (ptr != nullptr)
        static_cast<const PluginAudioNode*>(ptr)->release();
}

// Non-const view for TrackSource / FxSlotBank on the audio thread (SwapTable stores type-erased const void*).
inline PluginAudioNode* asPluginNode(const void* ptr) noexcept
{
    return const_cast<PluginAudioNode*>(static_cast<const PluginAudioNode*>(ptr));
}
} // namespace core::audio
