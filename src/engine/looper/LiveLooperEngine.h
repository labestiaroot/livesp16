// Track Machine #4: Live Looper & Internal Resampler (ADR-024 §3.2, WF-13).
//
// Invariants:
//   - Ring/loop arena strictly bounded <= 64 MiB (heap pre-allocated in prepare() or ObjectSwap::LooperBuffer,
//     NEVER on stack, zero RT allocation, rt-lint.py = 0).
//   - QREC (Quantized Recording armed on beat/bar boundary), Overdub, 8-layer O(1) Undo/Redo.
//   - Hard 64 MiB ceiling protection: recording cleanly stops and loops at buffer capacity (limitReached()).
//   - 1-Touch Auto-Slice export (energy onset detection into caller-supplied span).
#pragma once

#include "engine/EngineApi.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace engine::looper
{
constexpr std::size_t kMaxBufferBytes = 64u * 1024u * 1024u; // 64 MiB hard ceiling
constexpr std::int64_t kMaxTotalFrames = static_cast<std::int64_t>(kMaxBufferBytes / (2u * sizeof(float))); // 8,388,608
constexpr int kMaxUndoLayers = 8;

enum class LooperSource : std::uint8_t
{
    LineIn = 0,
    Track,
    FilterReturn,
    Master
};
enum class QrecQuantize : std::uint8_t
{
    Free = 0,
    Beat,
    Bar,
    Bar2,
    Bar4,
    Bar8,
    Bar16
};
enum class LooperState : std::uint8_t
{
    Stopped = 0,
    ArmedQrec,
    Recording,
    Overdubbing,
    Playing
};

// Optional pre-allocated buffer object transferable via SwapSlot::LooperBuffer (message thread allocation).
struct LooperBuffer
{
    std::vector<float> l{};
    std::vector<float> r{};
    std::int64_t capacityFrames = 0;
};

void destroyLooperBuffer(const void* object) noexcept;

class LiveLooperEngine
{
public:
    LiveLooperEngine() = default;
    LiveLooperEngine(const LiveLooperEngine&) = delete;
    LiveLooperEngine& operator=(const LiveLooperEngine&) = delete;

    // Message thread pre-allocation (clamped strictly <= 64 MiB).
    void prepare(double sampleRate, std::size_t maxBytes = kMaxBufferBytes) noexcept;
    void installBuffer(const LooperBuffer* externalBuffer) noexcept;
    void reset() noexcept;

    void setSource(LooperSource s) noexcept { source_ = s; }
    LooperSource source() const noexcept { return source_; }
    void setQrec(QrecQuantize q) noexcept { qrec_ = q; }
    QrecQuantize qrec() const noexcept { return qrec_; }
    void setTargetBars(int bars) noexcept;

    // Transport / recording controls (audio thread).
    void triggerRec(double currentPpq) noexcept;
    void stopRecording() noexcept;
    void triggerPlayStop() noexcept;
    bool undo() noexcept;
    bool redo() noexcept;

    void process(const float* inL, const float* inR, float* outL, float* outR, int frames, double ppqStart,
                 double ppqEnd, double bpm) noexcept;

    // 1-Touch Auto-Slice export into caller buffer (no RT allocation). Returns slice count written.
    int exportAutoSlices(std::int64_t* outFrames, int maxSlices, float thresholdLinear = 0.08f) const noexcept;

    LooperState state() const noexcept { return state_; }
    std::int64_t loopFrames() const noexcept { return loopFrames_; }
    std::int64_t capacityFrames() const noexcept { return capacityFrames_; }
    std::size_t allocatedBytes() const noexcept
    {
        return static_cast<std::size_t>(capacityFrames_) * 2u * sizeof(float);
    }
    int undoCount() const noexcept { return activeLayer_; }
    int redoCount() const noexcept { return std::max(0, topLayer_ - activeLayer_); }
    bool limitReached() const noexcept { return limitReached_; }
    std::int64_t playheadFrame() const noexcept { return playPos_; }

private:
    struct Layer
    {
        std::int64_t offset = 0;
        std::int64_t length = 0;
    };

    static double qrecGridPpq(QrecQuantize q) noexcept;
    const float* bufL() const noexcept;
    const float* bufR() const noexcept;
    float* mutL() noexcept;
    float* mutR() noexcept;
    void beginRecording() noexcept;
    void beginOverdub() noexcept;
    void finishPass() noexcept;

    double fs_ = 44100.0;
    std::vector<float> ownL_{};
    std::vector<float> ownR_{};
    const LooperBuffer* ext_ = nullptr;
    std::int64_t capacityFrames_ = 0;

    LooperSource source_ = LooperSource::LineIn;
    QrecQuantize qrec_ = QrecQuantize::Bar;
    LooperState state_ = LooperState::Stopped;
    int targetBars_ = 0; // 0 = free length up to capacity
    double armAtPpq_ = -1.0;

    std::int64_t loopFrames_ = 0;
    std::int64_t playPos_ = 0;
    std::int64_t writeCursor_ = 0;
    std::int64_t arenaUsed_ = 0;
    bool limitReached_ = false;

    std::array<Layer, kMaxUndoLayers + 1> layers_{};
    int activeLayer_ = 0;
    int topLayer_ = 0;
    std::int64_t overdubWriteOffset_ = 0;
    bool overdubHasCopy_ = false;
    std::int64_t overdubCopied_ = 0;
};
} // namespace engine::looper
