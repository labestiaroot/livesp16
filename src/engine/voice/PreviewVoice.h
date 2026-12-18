// The BROWSE preview voice (LIB-011): plays the SampleBuffer of the preview swap slot
// once, from its first frame, added into BlockContext's aux pair (BlockBuffers::aux, post-master). A different
// buffer (or none) fades the current preview out over 2 ms and starts the new one; installing the same pointer
// again re-triggers it (SSOT-09): a still-playing head moves to the fade pool and a fresh head starts at frame 0,
// and a one-shot that ran to its end clears the installed identity in render(), so posting the same buffer again
// plays it afresh. Gain changes ramp over one block. Real-time: noexcept, no allocation.
#pragma once

#include "base/Limits.h"
#include "engine/Block.h"
#include "engine/voice/VoiceHead.h"

#include <array>

namespace engine::voice
{
class PreviewVoice
{
public:
    static constexpr int kMaxFadingHeads = 4; // rapid-switch fade pool (ADR-DSP-LIFECYCLE §5.3.1)
    static_assert(base::kBlockFrames <= 64, "PreviewVoice scratch assumes kBlockFrames <= 64");

    PreviewVoice() = default;
    ~PreviewVoice();
    PreviewVoice(const PreviewVoice&) = delete;
    PreviewVoice& operator= (const PreviewVoice&) = delete;

    void prepare(double sampleRate); // message thread

    // ---- audio thread, block start ----
    void install(const SampleBuffer*) noexcept;
    void stop() noexcept { fadeHead(head_, fadeFrames_); } // fades out; render() drops the identity once it ends
    void setGain(float) noexcept; // linear, ramped over the next block
    void render(float* auxL, float* auxR) noexcept; // adds 64 frames
    bool active() const noexcept;
    const SampleBuffer* installed() const noexcept { return installed_; }
    int activeFadingCount() const noexcept;
    std::uint64_t forcedSteals() const noexcept { return forcedSteals_; }

private:
    double engineRate_ = 44100.0;
    int fadeFrames_ = 88;
    const SampleBuffer* installed_ = nullptr; // identity only (the heads hold the references)
    Head head_ {};
    std::array<Head, kMaxFadingHeads> fading_ {};
    std::uint64_t forcedSteals_ = 0;
    const void* ownerThread_ = nullptr; // SPSC / single-audio-thread ownership check (APP_RT_CHECKS / Debug)
    float gain_ = 1.0f, target_ = 1.0f;
    alignas(16) float scratch_[2][kBlockFrames] {};
    alignas(16) float seam_[2][kBlockFrames] {};
};
} // namespace engine::voice
