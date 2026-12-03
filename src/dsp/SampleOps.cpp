// Pure buffer utilities on dsp::SampleBuffer (SampleOps.h).
#include "dsp/SampleOps.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace dsp
{
namespace
{
constexpr float kDefaultThresholdDb = -48.0f;
constexpr float kDefaultTargetDb = -0.3f;
constexpr float kMinActivePeak = 1e-6f;
constexpr double kDefaultSampleRate = 44100.0;
constexpr double kSnapWindowSeconds = 0.005; // 5 ms zero-crossing search window

bool hasValidData(const SampleBuffer& buf) noexcept
{
    if (buf.frames < 0 || buf.channels < 1 || buf.channels > 2)
        return false;
    if (buf.frames == 0)
        return true;
    if (buf.isInt16())
        return buf.ch16[0] != nullptr && (buf.channels == 1 || buf.ch16[1] != nullptr);
    return buf.ch[0] != nullptr && (buf.channels == 1 || buf.ch[1] != nullptr);
}

bool finiteMonoOrStereoMean(const SampleBuffer& buf, std::int64_t frame, float& out) noexcept
{
    const float l = buf.sampleAt(0, frame);
    if (! std::isfinite(l))
        return false;
    if (buf.channels > 1)
    {
        const float r = buf.sampleAt(1, frame);
        if (! std::isfinite(r))
            return false;
        out = 0.5f * (l + r);
        return true;
    }
    out = l;
    return true;
}

bool isZeroCrossing(float prev, float cur) noexcept
{
    return (prev < 0.0f && cur >= 0.0f) || (prev >= 0.0f && cur < 0.0f);
}

float finiteMaxAbs(const SampleBuffer& buf, std::int64_t frame) noexcept
{
    const float l = buf.sampleAt(0, frame);
    float m = std::isfinite(l) ? std::fabs(l) : 0.0f;
    if (buf.channels > 1)
    {
        const float r = buf.sampleAt(1, frame);
        if (std::isfinite(r))
            m = std::max(m, std::fabs(r));
    }
    return m;
}
} // namespace

std::int64_t snapToZeroCrossing(const SampleBuffer& buf, std::int64_t frame, int windowFrames) noexcept
{
    if (! hasValidData(buf) || buf.frames <= 1)
        return 0;

    const std::int64_t last = buf.frames - 1;
    const std::int64_t at = std::clamp<std::int64_t>(frame, 0, last);
    const std::int64_t w = std::max(windowFrames, 0);
    const std::int64_t lo = std::max<std::int64_t>(at - w, 1);
    const std::int64_t hi = std::min<std::int64_t>(at + w, last);

    std::int64_t best = at;
    std::int64_t bestDist = std::numeric_limits<std::int64_t>::max();
    for (std::int64_t f = lo; f <= hi; ++f)
    {
        float prev = 0.0f;
        float cur = 0.0f;
        if (! finiteMonoOrStereoMean(buf, f - 1, prev) || ! finiteMonoOrStereoMean(buf, f, cur))
            continue;
        if (isZeroCrossing(prev, cur))
        {
            const std::int64_t d = f > at ? f - at : at - f;
            if (d < bestDist)
            {
                best = f;
                bestDist = d;
            }
        }
    }
    return best;
}

TrimBounds autoTrimBounds(const SampleBuffer& buf, float thresholdDb, bool snapZero) noexcept
{
    const std::int64_t total = buf.frames > 0 ? buf.frames : 0;
    if (! hasValidData(buf) || total == 0)
        return {0, total, false};

    const float db = std::isfinite(thresholdDb) ? thresholdDb : kDefaultThresholdDb;
    const float thresholdAmp = std::pow(10.0f, db / 20.0f);

    std::int64_t firstActive = -1;
    std::int64_t lastActive = -1;
    for (std::int64_t f = 0; f < total; ++f)
    {
        if (finiteMaxAbs(buf, f) >= thresholdAmp)
        {
            if (firstActive < 0)
                firstActive = f;
            lastActive = f;
        }
    }

    if (firstActive < 0)
        return {0, total, false};

    std::int64_t start = firstActive;
    std::int64_t end = lastActive + 1;

    if (snapZero && total > 1)
    {
        const double rate = (std::isfinite(buf.sampleRate) && buf.sampleRate > 0.0) ? buf.sampleRate : kDefaultSampleRate;
        const std::int64_t win = std::max<std::int64_t>(0, static_cast<std::int64_t>(std::lround(kSnapWindowSeconds * rate)));

        // Snap start outward first ([max(1, start - win), start]) so attacks are preserved,
        // falling back to nearest inside [start - win, start + win] if none precedes start.
        if (start > 0)
        {
            bool foundOutward = false;
            const std::int64_t lo = std::max<std::int64_t>(start - win, 1);
            for (std::int64_t f = start; f >= lo; --f)
            {
                float prev = 0.0f;
                float cur = 0.0f;
                if (finiteMonoOrStereoMean(buf, f - 1, prev) && finiteMonoOrStereoMean(buf, f, cur) &&
                    isZeroCrossing(prev, cur))
                {
                    start = f;
                    foundOutward = true;
                    break;
                }
            }
            if (! foundOutward)
                start = snapToZeroCrossing(buf, start, static_cast<int>(std::min<std::int64_t>(win, std::numeric_limits<int>::max())));
        }

        // Snap end outward first ([end, min(total - 1, end + win)]) so decays are preserved,
        // falling back to nearest inside [end - win, end + win].
        if (end < total)
        {
            bool foundOutward = false;
            const std::int64_t lo = std::max<std::int64_t>(end, 1);
            const std::int64_t hi = std::min<std::int64_t>(end + win, total - 1);
            for (std::int64_t f = lo; f <= hi; ++f)
            {
                float prev = 0.0f;
                float cur = 0.0f;
                if (finiteMonoOrStereoMean(buf, f - 1, prev) && finiteMonoOrStereoMean(buf, f, cur) &&
                    isZeroCrossing(prev, cur))
                {
                    end = f;
                    foundOutward = true;
                    break;
                }
            }
            if (! foundOutward)
                end = snapToZeroCrossing(buf, end, static_cast<int>(std::min<std::int64_t>(win, std::numeric_limits<int>::max())));
        }
    }

    start = std::clamp<std::int64_t>(start, 0, total);
    end = std::clamp<std::int64_t>(end, start, total);
    if (end <= start)
        return {0, total, false};

    const bool trimmed = (start > 0 || end < total);
    return {start, end, trimmed};
}

float computeNormalizeGain(const SampleBuffer& buf, float targetDb) noexcept
{
    if (! hasValidData(buf) || buf.frames <= 0)
        return 1.0f;

    float peak = 0.0f;
    for (int c = 0; c < buf.channels; ++c)
    {
        for (std::int64_t f = 0; f < buf.frames; ++f)
        {
            const float s = buf.sampleAt(c, f);
            if (std::isfinite(s))
                peak = std::max(peak, std::fabs(s));
        }
    }

    if (! std::isfinite(peak) || peak <= kMinActivePeak)
        return 1.0f;

    const float db = std::isfinite(targetDb) ? targetDb : kDefaultTargetDb;
    const float targetAmp = std::pow(10.0f, db / 20.0f);
    if (! std::isfinite(targetAmp) || targetAmp <= 0.0f)
        return 1.0f;

    const float gain = targetAmp / peak;
    return std::isfinite(gain) && gain > 0.0f ? gain : 1.0f;
}

SampleBuffer* cloneNormalized(const SampleBuffer& src, float targetDb) noexcept
{
    if (! hasValidData(src) || src.frames <= 0)
        return nullptr;

    const float gain = computeNormalizeGain(src, targetDb);
    SampleBuffer* dst = allocateSampleBuffer(src.frames, src.channels, src.sampleRate, src.storage);
    if (dst == nullptr)
        return nullptr;

    if (src.isInt16())
    {
        for (int c = 0; c < src.channels; ++c)
        {
            const std::int16_t* s = src.ch16[c];
            std::int16_t* d = writableChannel16(dst, c);
            for (std::int64_t i = 0; i < src.frames; ++i)
            {
                const long rounded = std::lround(static_cast<float>(s[i]) * gain);
                d[i] = static_cast<std::int16_t>(std::clamp<long>(rounded, -32768L, 32767L));
            }
        }
    }
    else
    {
        for (int c = 0; c < src.channels; ++c)
        {
            const float* s = src.ch[c];
            float* d = writableChannel(dst, c);
            for (std::int64_t i = 0; i < src.frames; ++i)
            {
                const float v = s[i];
                d[i] = std::isfinite(v) ? (v * gain) : 0.0f;
            }
        }
    }
    return dst;
}

SampleBuffer* cloneTrimmed(const SampleBuffer& src, std::int64_t start, std::int64_t end) noexcept
{
    if (! hasValidData(src) || src.frames <= 0)
        return nullptr;

    const std::int64_t clampedStart = std::clamp<std::int64_t>(start, 0, src.frames);
    const std::int64_t clampedEnd = std::clamp<std::int64_t>(end, clampedStart, src.frames);
    const std::int64_t newFrames = clampedEnd - clampedStart;
    if (newFrames <= 0)
        return nullptr;

    SampleBuffer* dst = allocateSampleBuffer(newFrames, src.channels, src.sampleRate, src.storage);
    if (dst == nullptr)
        return nullptr;

    if (src.isInt16())
    {
        const std::size_t bytes = static_cast<std::size_t>(newFrames) * sizeof(std::int16_t);
        for (int c = 0; c < src.channels; ++c)
            std::memcpy(writableChannel16(dst, c), src.ch16[c] + clampedStart, bytes);
    }
    else
    {
        const std::size_t bytes = static_cast<std::size_t>(newFrames) * sizeof(float);
        for (int c = 0; c < src.channels; ++c)
            std::memcpy(writableChannel(dst, c), src.ch[c] + clampedStart, bytes);
    }
    return dst;
}
} // namespace dsp
