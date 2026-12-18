#include "engine/voice/PreviewVoice.h"

#include "base/rt/RealtimeContract.h"

#include <cassert>
#include <cmath>

namespace engine::voice
{
PreviewVoice::~PreviewVoice()
{
    endHead(head_);
    for (auto& f : fading_)
        endHead(f);
}

void PreviewVoice::prepare(double sampleRate)
{
    engineRate_ = sampleRate > 0.0 ? sampleRate : 44100.0;
    const long n = std::lround(0.002 * engineRate_);
    fadeFrames_ = n < 1 ? 1 : static_cast<int>(n);
    endHead(head_);
    for (auto& f : fading_)
        endHead(f);
    installed_ = nullptr;
    ownerThread_ = nullptr;
    forcedSteals_ = 0; // W1: the counter measures one engine lifetime, prepare() starts the next
    gain_ = target_;
}

bool PreviewVoice::active() const noexcept
{
    if (head_.active)
        return true;
    for (const auto& f : fading_)
        if (f.active)
            return true;
    return false;
}

int PreviewVoice::activeFadingCount() const noexcept
{
    int count = 0;
    for (const auto& f : fading_)
        if (f.active)
            ++count;
    return count;
}

void PreviewVoice::install(const SampleBuffer* buffer) noexcept
{
#if ! defined(NDEBUG) || defined(APP_RT_CHECKS)
    const void* const curThread = base::rt::threadToken();
    if (ownerThread_ == nullptr)
        ownerThread_ = curThread;
    else
        assert(ownerThread_ == curThread && "PreviewVoice::install() must execute on the single RT/audio thread");
#endif
    // SSOT-09 (B1): a redundant stop is a no-op, and the same pointer re-installed while the head is
    // already playing is idempotent (no double-gain overlap). The real re-trigger case is only when the
    // one-shot finished (!head_.active) but installed_ is still stale — that must restart from frame 0.
    if (buffer == installed_ && (buffer == nullptr || head_.active))
        return;
    installed_ = buffer;
    if (head_.active)
    {
        // Preserve active fade-out tails across rapid switches (ADR-DSP-LIFECYCLE §5.3.1).
        int slot = -1;
        for (int i = 0; i < kMaxFadingHeads; ++i)
        {
            if (! fading_[static_cast<std::size_t>(i)].active)
            {
                slot = i;
                break;
            }
        }
        if (slot < 0)
        {
            // Pool full (>4 switches within 2 ms): steal the quietest / closest-to-finished head.
            slot = 0;
            for (int i = 1; i < kMaxFadingHeads; ++i)
                if (fading_[static_cast<std::size_t>(i)].fadeLeft < fading_[static_cast<std::size_t>(slot)].fadeLeft)
                    slot = i;
            endHead(fading_[static_cast<std::size_t>(slot)]);
            ++forcedSteals_;
        }
        auto& dst = fading_[static_cast<std::size_t>(slot)];
        dst = head_;
        head_ = Head {};
        fadeHead(dst, fadeFrames_);
    }
    if (buffer == nullptr || buffer->frames <= 0)
        return;
    const double rate = buffer->sampleRate > 0.0 ? buffer->sampleRate / engineRate_ : 1.0; // 1 after LIB resampled
    Fixed step = kernels::toFixed(rate);
    step = step < 1 ? 1 : step;
    beginHead(head_, buffer, Region {0, 0, buffer->frames, false, false}, step, InterpolatorKind::Hermite4);
}

void PreviewVoice::setGain(float g) noexcept { target_ = g < 0.0f ? 0.0f : g; }

void PreviewVoice::render(float* auxL, float* auxR) noexcept
{
    assert(auxL != nullptr && auxR != nullptr);
    static_assert(kBlockFrames <= 64, "PreviewVoice::render scratch requires kBlockFrames <= 64");
#if ! defined(NDEBUG) || defined(APP_RT_CHECKS)
    const void* const curThread = base::rt::threadToken();
    if (ownerThread_ == nullptr)
        ownerThread_ = curThread;
    else
        assert(ownerThread_ == curThread && "PreviewVoice::render() must execute on the single RT/audio thread");
#endif
    float* aux[2] = {auxL, auxR};
    float* s[2] = {scratch_[0], scratch_[1]};
    float* seam[2] = {seam_[0], seam_[1]};
    const float g0 = gain_, dg = (target_ - gain_) / static_cast<float>(kBlockFrames);
    gain_ = target_;
    auto renderOne = [&](Head& h) noexcept {
        if (! h.active)
            return;
        const int m = h.fadeLeft > 0 && h.fadeLeft < kBlockFrames ? h.fadeLeft : kBlockFrames;
        assert(m <= kBlockFrames);
        renderHead(h, s, m, seam);
        if (dg != 0.0f || g0 != 1.0f) // the preview volume (block ramp) on top of the head's own fade
            for (int c = 0; c < 2; ++c)
                for (int j = 0; j < m; ++j)
                    s[c][j] *= g0 + static_cast<float>(j + 1) * dg;
        const bool finished = h.finished;
        addWithGain(h, aux, s, m);
        if (h.active && finished)
            endHead(h);
    };
    renderOne(head_);
    if (! head_.active && installed_ != nullptr)
        installed_ = nullptr; // SSOT-09 (B1): the one-shot ended — re-arms posting the same buffer as a re-trigger
    for (auto& f : fading_)
        renderOne(f);
}
} // namespace engine::voice
