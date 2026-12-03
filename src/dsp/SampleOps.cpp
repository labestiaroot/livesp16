// Pure buffer utilities on dsp::SampleBuffer (SampleOps.h).
#include "dsp/SampleOps.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>

namespace dsp
{
namespace
{
constexpr float kDefaultThresholdDb = -48.0f;
constexpr float kDefaultTargetDb = -0.3f;
constexpr float kMinActivePeak = 1e-6f;
constexpr double kDefaultSampleRate = 44100.0;
constexpr double kSnapWindowSeconds = 0.005; // 5 ms zero-crossing search window
constexpr double kOnsetHopSeconds = 0.005;   // 5 ms RMS analysis hop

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

bool clampRange(const SampleBuffer& src, std::int64_t startFrame, std::int64_t lengthFrames, std::int64_t& outStart,
                std::int64_t& outEnd) noexcept
{
    if (! hasValidData(src) || src.frames <= 0 || startFrame >= src.frames || lengthFrames <= 0)
        return false;
    const std::int64_t rawEnd = (startFrame > src.frames - lengthFrames) ? src.frames : (startFrame + lengthFrames);
    outStart = std::clamp<std::int64_t>(startFrame, 0, src.frames);
    outEnd = std::clamp<std::int64_t>(rawEnd, 0, src.frames);
    return outEnd > outStart;
}

std::int16_t scaleInt16(std::int16_t s, float gain) noexcept
{
    const float scaled = static_cast<float>(s) * gain;
    const long rounded = std::isfinite(scaled) ? std::lround(scaled) : 0L;
    return static_cast<std::int16_t>(std::clamp<long>(rounded, -32768L, 32767L));
}

SampleBuffer* cloneWithFade(const SampleBuffer& src, std::int64_t startFrame, std::int64_t lengthFrames, bool fadeIn,
                            bool linear) noexcept
{
    std::int64_t s = 0;
    std::int64_t e = 0;
    if (! clampRange(src, startFrame, lengthFrames, s, e))
        return nullptr;

    SampleBuffer* dst = allocateSampleBuffer(src.frames, src.channels, src.sampleRate, src.storage);
    if (dst == nullptr)
        return nullptr;

    const std::int64_t len = e - s;
    const auto gainAt = [&](std::int64_t i) noexcept -> float {
        if (len <= 1)
            return 0.0f;
        const float t = static_cast<float>(static_cast<double>(i - s) / static_cast<double>(len - 1));
        if (linear)
            return fadeIn ? t : (1.0f - t);
        const float c = std::cos(std::numbers::pi_v<float> * t);
        return fadeIn ? 0.5f * (1.0f - c) : 0.5f * (1.0f + c);
    };

    if (src.isInt16())
    {
        for (int c = 0; c < src.channels; ++c)
        {
            const std::int16_t* in = src.ch16[c];
            std::int16_t* out = writableChannel16(dst, c);
            if (s > 0)
                std::memcpy(out, in, static_cast<std::size_t>(s) * sizeof(std::int16_t));
            for (std::int64_t i = s; i < e; ++i)
                out[i] = scaleInt16(in[i], gainAt(i));
            if (e < src.frames)
                std::memcpy(out + e, in + e, static_cast<std::size_t>(src.frames - e) * sizeof(std::int16_t));
        }
    }
    else
    {
        for (int c = 0; c < src.channels; ++c)
        {
            const float* in = src.ch[c];
            float* out = writableChannel(dst, c);
            for (std::int64_t i = 0; i < s; ++i)
                out[i] = std::isfinite(in[i]) ? in[i] : 0.0f;
            for (std::int64_t i = s; i < e; ++i)
                out[i] = std::isfinite(in[i]) ? (in[i] * gainAt(i)) : 0.0f;
            for (std::int64_t i = e; i < src.frames; ++i)
                out[i] = std::isfinite(in[i]) ? in[i] : 0.0f;
        }
    }
    return dst;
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
                d[i] = scaleInt16(s[i], gain);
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

SampleBuffer* cloneNormalizedRegion(const SampleBuffer& src, std::int64_t startFrame, std::int64_t lengthFrames,
                                    float targetDb) noexcept
{
    std::int64_t s = 0;
    std::int64_t e = 0;
    if (! clampRange(src, startFrame, lengthFrames, s, e))
        return nullptr;
    if (s == 0 && e == src.frames)
        return cloneNormalized(src, targetDb);

    float peak = 0.0f;
    for (int c = 0; c < src.channels; ++c)
    {
        for (std::int64_t f = s; f < e; ++f)
        {
            const float v = src.sampleAt(c, f);
            if (std::isfinite(v))
                peak = std::max(peak, std::fabs(v));
        }
    }

    float gain = 1.0f;
    if (std::isfinite(peak) && peak > kMinActivePeak)
    {
        const float db = std::isfinite(targetDb) ? targetDb : kDefaultTargetDb;
        const float targetAmp = std::pow(10.0f, db / 20.0f);
        if (std::isfinite(targetAmp) && targetAmp > 0.0f)
        {
            const float candidate = targetAmp / peak;
            if (std::isfinite(candidate) && candidate > 0.0f)
                gain = candidate;
        }
    }

    SampleBuffer* dst = allocateSampleBuffer(src.frames, src.channels, src.sampleRate, src.storage);
    if (dst == nullptr)
        return nullptr;

    if (src.isInt16())
    {
        for (int c = 0; c < src.channels; ++c)
        {
            const std::int16_t* in = src.ch16[c];
            std::int16_t* out = writableChannel16(dst, c);
            if (s > 0)
                std::memcpy(out, in, static_cast<std::size_t>(s) * sizeof(std::int16_t));
            for (std::int64_t i = s; i < e; ++i)
                out[i] = scaleInt16(in[i], gain);
            if (e < src.frames)
                std::memcpy(out + e, in + e, static_cast<std::size_t>(src.frames - e) * sizeof(std::int16_t));
        }
    }
    else
    {
        for (int c = 0; c < src.channels; ++c)
        {
            const float* in = src.ch[c];
            float* out = writableChannel(dst, c);
            for (std::int64_t i = 0; i < s; ++i)
                out[i] = std::isfinite(in[i]) ? in[i] : 0.0f;
            for (std::int64_t i = s; i < e; ++i)
                out[i] = std::isfinite(in[i]) ? (in[i] * gain) : 0.0f;
            for (std::int64_t i = e; i < src.frames; ++i)
                out[i] = std::isfinite(in[i]) ? in[i] : 0.0f;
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

SampleBuffer* cloneFadeIn(const SampleBuffer& src, std::int64_t startFrame, std::int64_t lengthFrames,
                          bool linear) noexcept
{
    return cloneWithFade(src, startFrame, lengthFrames, true, linear);
}

SampleBuffer* cloneFadeOut(const SampleBuffer& src, std::int64_t startFrame, std::int64_t lengthFrames,
                           bool linear) noexcept
{
    return cloneWithFade(src, startFrame, lengthFrames, false, linear);
}

SampleBuffer* cloneReversed(const SampleBuffer& src, std::int64_t startFrame, std::int64_t lengthFrames) noexcept
{
    std::int64_t s = 0;
    std::int64_t e = 0;
    if (! clampRange(src, startFrame, lengthFrames, s, e))
        return nullptr;

    SampleBuffer* dst = allocateSampleBuffer(src.frames, src.channels, src.sampleRate, src.storage);
    if (dst == nullptr)
        return nullptr;

    const std::int64_t len = e - s;
    if (src.isInt16())
    {
        for (int c = 0; c < src.channels; ++c)
        {
            const std::int16_t* in = src.ch16[c];
            std::int16_t* out = writableChannel16(dst, c);
            if (s > 0)
                std::memcpy(out, in, static_cast<std::size_t>(s) * sizeof(std::int16_t));
            for (std::int64_t k = 0; k < len; ++k)
                out[s + k] = in[e - 1 - k];
            if (e < src.frames)
                std::memcpy(out + e, in + e, static_cast<std::size_t>(src.frames - e) * sizeof(std::int16_t));
        }
    }
    else
    {
        for (int c = 0; c < src.channels; ++c)
        {
            const float* in = src.ch[c];
            float* out = writableChannel(dst, c);
            for (std::int64_t i = 0; i < s; ++i)
                out[i] = std::isfinite(in[i]) ? in[i] : 0.0f;
            for (std::int64_t k = 0; k < len; ++k)
            {
                const float v = in[e - 1 - k];
                out[s + k] = std::isfinite(v) ? v : 0.0f;
            }
            for (std::int64_t i = e; i < src.frames; ++i)
                out[i] = std::isfinite(in[i]) ? in[i] : 0.0f;
        }
    }
    return dst;
}

std::vector<std::int64_t> detectTransientSlices(const SampleBuffer& buf, float sensitivity01, int maxSlices,
                                                int minGapMs, bool snapZero)
{
    std::vector<std::int64_t> slices;
    if (! hasValidData(buf) || buf.frames <= 0)
        return slices;

    const int cap = std::clamp(maxSlices, 1, 64);
    slices.push_back(0); // rt-ok: offline transient analysis called on message/worker thread
    if (cap == 1 || buf.frames < 2)
        return slices;

    const double rate = (std::isfinite(buf.sampleRate) && buf.sampleRate > 0.0) ? buf.sampleRate : kDefaultSampleRate;
    const std::int64_t hop = std::max<std::int64_t>(1, static_cast<std::int64_t>(std::lround(kOnsetHopSeconds * rate)));
    const std::int64_t numHops = (buf.frames + hop - 1) / hop;
    if (numHops < 2)
        return slices;

    std::vector<float> rms(static_cast<std::size_t>(numHops), 0.0f);       // rt-ok: offline analysis
    std::vector<float> flux(static_cast<std::size_t>(numHops), 0.0f);      // rt-ok: offline analysis
    float peakRms = 0.0f;

    for (std::int64_t h = 0; h < numHops; ++h)
    {
        const std::int64_t a = h * hop;
        const std::int64_t b = std::min(buf.frames, a + hop);
        double sumSq = 0.0;
        for (std::int64_t f = a; f < b; ++f)
        {
            const float l = buf.sampleAt(0, f);
            const double lf = std::isfinite(l) ? static_cast<double>(l) : 0.0;
            if (buf.channels > 1)
            {
                const float r = buf.sampleAt(1, f);
                const double rf = std::isfinite(r) ? static_cast<double>(r) : 0.0;
                sumSq += 0.5 * (lf * lf + rf * rf);
            }
            else
                sumSq += lf * lf;
        }
        const float rVal = static_cast<float>(std::sqrt(sumSq / static_cast<double>(b - a)));
        rms[static_cast<std::size_t>(h)] = rVal;
        peakRms = std::max(peakRms, rVal);
    }

    if (! std::isfinite(peakRms) || peakRms <= 1e-5f)
        return slices;

    for (std::int64_t h = 1; h < numHops; ++h)
    {
        const float diff = rms[static_cast<std::size_t>(h)] - rms[static_cast<std::size_t>(h - 1)];
        flux[static_cast<std::size_t>(h)] = std::max(0.0f, diff);
    }

    const float sens = std::clamp(std::isfinite(sensitivity01) ? sensitivity01 : 0.5f, 0.0f, 1.0f);
    const float floorThreshold = peakRms * (0.012f + (1.0f - sens) * 0.24f);
    const float adaptiveMult = 1.15f + (1.0f - sens) * 2.4f;
    const std::int64_t minGapFrames =
        std::max<std::int64_t>(1, static_cast<std::int64_t>(std::lround(std::max(0, minGapMs) * 0.001 * rate)));
    constexpr std::int64_t kHalfWin = 16;

    struct Candidate
    {
        std::int64_t frame;
        float strength;
    };
    std::vector<Candidate> candidates;

    for (std::int64_t h = 1; h < numHops; ++h)
    {
        const float cur = flux[static_cast<std::size_t>(h)];
        if (cur < floorThreshold || rms[static_cast<std::size_t>(h)] < peakRms * 0.02f)
            continue;
        if (cur < flux[static_cast<std::size_t>(h - 1)])
            continue;
        if (h + 1 < numHops && cur <= flux[static_cast<std::size_t>(h + 1)])
            continue;

        const std::int64_t lo = std::max<std::int64_t>(1, h - kHalfWin);
        const std::int64_t hi = std::min<std::int64_t>(numHops - 1, h + kHalfWin);
        double avgFlux = 0.0;
        for (std::int64_t j = lo; j <= hi; ++j)
            avgFlux += static_cast<double>(flux[static_cast<std::size_t>(j)]);
        avgFlux /= static_cast<double>(hi - lo + 1);

        if (static_cast<double>(cur) < avgFlux * static_cast<double>(adaptiveMult))
            continue;

        // Refine to the attack edge inside [max(1, (h - 1) * hop), min(frames - 1, (h + 1) * hop - 1)].
        const std::int64_t searchLo = std::max<std::int64_t>(1, (h - 1) * hop);
        const std::int64_t searchHi = std::min<std::int64_t>(buf.frames - 1, (h + 1) * hop - 1);
        const float attackAmp = rms[static_cast<std::size_t>(h)] * 0.25f;
        std::int64_t onsetFrame = h * hop;
        for (std::int64_t f = searchLo; f <= searchHi; ++f)
        {
            if (finiteMaxAbs(buf, f) >= attackAmp)
            {
                onsetFrame = f;
                break;
            }
        }
        if (onsetFrame <= 0 || onsetFrame >= buf.frames)
            continue;

        if (! candidates.empty() && onsetFrame - candidates.back().frame < minGapFrames)
        {
            if (cur > candidates.back().strength)
                candidates.back() = {onsetFrame, cur};
        }
        else if (onsetFrame >= minGapFrames)
        {
            candidates.push_back({onsetFrame, cur}); // rt-ok: offline analysis
        }
    }

    const int maxExtra = cap - 1;
    if (static_cast<int>(candidates.size()) > maxExtra)
    {
        std::partial_sort(candidates.begin(), candidates.begin() + maxExtra, candidates.end(),
                          [](const Candidate& a, const Candidate& b) { return a.strength > b.strength; });
        candidates.resize(static_cast<std::size_t>(maxExtra)); // rt-ok: offline analysis
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& a, const Candidate& b) { return a.frame < b.frame; });

    const int snapWin = std::max(1, static_cast<int>(std::lround(kSnapWindowSeconds * rate)));
    for (const auto& c : candidates)
    {
        std::int64_t pt = snapZero ? snapToZeroCrossing(buf, c.frame, snapWin) : c.frame;
        pt = std::clamp<std::int64_t>(pt, 1, buf.frames - 1);
        if (pt > slices.back() && pt - slices.back() >= minGapFrames)
        {
            slices.push_back(pt); // rt-ok: offline analysis
            if (static_cast<int>(slices.size()) >= cap)
                break;
        }
    }
    return slices;
}
} // namespace dsp
