#include "engine/voice/InterpKernels.h"

#include "base/simd/F32x4.h"

#include <cmath>
#include <cstring>


namespace engine::voice::kernels
{
namespace
{
APP_ALWAYS_INLINE float loadSample(float s) noexcept { return s; }
APP_ALWAYS_INLINE float loadSample(std::int16_t s) noexcept { return static_cast<float>(s) * (1.0f / 32768.0f); }

APP_ALWAYS_INLINE base::simd::F32x4 load4(const float* p) noexcept { return base::simd::F32x4::load(p); }
APP_ALWAYS_INLINE base::simd::F32x4 load4(const std::int16_t* p) noexcept { return base::simd::F32x4::loadS16(p); }
} // namespace

namespace scalar
{
namespace
{
template <typename Sample>
void hermite4Impl(const Sample* const* src, int channels, Fixed pos, Fixed step, float* const* dst,
                  int frames) noexcept
{
    for (int c = 0; c < channels; ++c)
    {
        const Sample* s = src[c];
        float* d = dst[c];
        if (s == nullptr || d == nullptr)
            continue;
        Fixed p = pos;
        for (int k = 0; k < frames; ++k, p += step)
        {
            const Sample* t = s + indexOf(p) - 1;
            const HermiteWeights w = hermiteWeights(fractionOf(p));
            d[k] = loadSample(t[0]) * w.wm1 + loadSample(t[1]) * w.w0 + loadSample(t[2]) * w.w1 +
                   loadSample(t[3]) * w.w2;
        }
    }
}

template <typename Sample>
void linearImpl(const Sample* const* src, int channels, Fixed pos, Fixed step, float* const* dst, int frames) noexcept
{
    for (int c = 0; c < channels; ++c)
    {
        const Sample* s = src[c];
        float* d = dst[c];
        if (s == nullptr || d == nullptr)
            continue;
        Fixed p = pos;
        for (int k = 0; k < frames; ++k, p += step)
        {
            const Sample* t = s + indexOf(p);
            const float x = fractionOf(p);
            const float a = loadSample(t[0]), b = loadSample(t[1]);
            d[k] = a + x * (b - a);
        }
    }
}
} // namespace

void hermite4(const float* const* src, int channels, Fixed pos, Fixed step, float* const* dst, int frames) noexcept
{
    hermite4Impl(src, channels, pos, step, dst, frames);
}

void hermite4(const std::int16_t* const* src, int channels, Fixed pos, Fixed step, float* const* dst,
              int frames) noexcept
{
    hermite4Impl(src, channels, pos, step, dst, frames);
}

void linear(const float* const* src, int channels, Fixed pos, Fixed step, float* const* dst, int frames) noexcept
{
    linearImpl(src, channels, pos, step, dst, frames);
}

void linear(const std::int16_t* const* src, int channels, Fixed pos, Fixed step, float* const* dst, int frames) noexcept
{
    linearImpl(src, channels, pos, step, dst, frames);
}
} // namespace scalar

namespace vector
{
namespace
{
using base::simd::F32x4;

// One channel's 4 output frames: rows a…d are the taps of frames 0…3; transposed, row m holds tap m of every frame.
// Summed in the scalar reference's order: ((t0·wm1 + t1·w0) + t2·w1) + t3·w2.
template <typename Sample>
APP_ALWAYS_INLINE F32x4 hermiteGroup(const Sample* s, const std::int64_t (&i)[4], F32x4 wm1, F32x4 w0, F32x4 w1,
                                     F32x4 w2) noexcept
{
    F32x4 t0 = load4(s + i[0] - 1), t1 = load4(s + i[1] - 1);
    F32x4 t2 = load4(s + i[2] - 1), t3 = load4(s + i[3] - 1);
    base::simd::transpose4(t0, t1, t2, t3);
    return t0 * wm1 + t1 * w0 + t2 * w1 + t3 * w2;
}

template <int Channels, typename Sample>
void hermiteBody(const Sample* const* src, Fixed& pos, Fixed step, float* const* dst, int groups) noexcept
{
    const F32x4 half = F32x4::splat(0.5f), one = F32x4::splat(1.0f), two = F32x4::splat(2.0f);
    const F32x4 oneHalf = F32x4::splat(1.5f), twoHalf = F32x4::splat(2.5f);
    const Sample* s0 = src[0];
    const Sample* s1 = Channels == 2 ? src[1] : nullptr;
    float* d0 = dst[0];
    float* d1 = Channels == 2 ? dst[1] : nullptr;
    Fixed p = pos;
    for (int g = 0; g < groups; ++g)
    {
        const Fixed p1 = p + step, p2 = p1 + step, p3 = p2 + step;
        const F32x4 x = F32x4::set(fractionOf(p), fractionOf(p1), fractionOf(p2), fractionOf(p3));
        const std::int64_t i[4] = {indexOf(p), indexOf(p1), indexOf(p2), indexOf(p3)};
        p = p3 + step;
        // hermiteWeights() lane by lane, the same operations in the same order
        const F32x4 x2 = x * x;
        const F32x4 wm1 = ((x * -0.5f + one) * x - half) * x;
        const F32x4 w0 = (oneHalf * x - twoHalf) * x2 + one;
        const F32x4 w1 = ((x * -1.5f + two) * x + half) * x;
        const F32x4 w2 = (half * x - half) * x2;
        hermiteGroup(s0, i, wm1, w0, w1, w2).store(d0 + 4 * g);
        if constexpr (Channels == 2)
            hermiteGroup(s1, i, wm1, w0, w1, w2).store(d1 + 4 * g);
    }
    pos = p;
}

template <typename Sample>
void hermite4VecImpl(const Sample* const* src, int channels, Fixed pos, Fixed step, float* const* dst,
                     int frames) noexcept
{
    if (channels <= 0 || channels > 2)
        return;
    const int groups = frames / 4;
    Fixed p = pos;
    if (channels == 2)
        hermiteBody<2>(src, p, step, dst, groups);
    else
        hermiteBody<1>(src, p, step, dst, groups);
    const int done = groups * 4;
    if (done < frames)
    {
        float* tail[2] = {dst[0] + done, channels == 2 ? dst[1] + done : nullptr};
        scalar::hermite4(src, channels, p, step, tail, frames - done);
    }
}
} // namespace

void hermite4(const float* const* src, int channels, Fixed pos, Fixed step, float* const* dst, int frames) noexcept
{
    hermite4VecImpl(src, channels, pos, step, dst, frames);
}

void hermite4(const std::int16_t* const* src, int channels, Fixed pos, Fixed step, float* const* dst,
              int frames) noexcept
{
    hermite4VecImpl(src, channels, pos, step, dst, frames);
}
} // namespace vector

void copy(const float* const* src, int channels, std::int64_t index, int direction, float* const* dst,
          int frames) noexcept
{
    if (frames <= 0)
        return;
    for (int c = 0; c < channels; ++c)
    {
        const float* s = src[c] + index;
        float* d = dst[c];
        if (direction > 0)
        {
            std::memcpy(d, s, static_cast<std::size_t>(frames) * sizeof(float));
            continue;
        }
        int k = 0;
        for (; k + 4 <= frames; k += 4) // [s−k−3 … s−k] reversed: moves only
            base::simd::swapHalves(base::simd::swapPairs(base::simd::F32x4::load(s - k - 3))).store(d + k);
        for (; k < frames; ++k)
            d[k] = s[-k];
    }
}

void copy(const std::int16_t* const* src, int channels, std::int64_t index, int direction, float* const* dst,
          int frames) noexcept
{
    if (frames <= 0)
        return;
    for (int c = 0; c < channels; ++c)
    {
        const std::int16_t* s = src[c] + index;
        float* d = dst[c];
        int k = 0;
        if (direction > 0)
        {
            for (; k + 4 <= frames; k += 4)
                base::simd::F32x4::loadS16(s + k).store(d + k);
            for (; k < frames; ++k)
                d[k] = loadSample(s[k]);
            continue;
        }
        for (; k + 4 <= frames; k += 4) // [s−k−3 … s−k] reversed
            base::simd::swapHalves(base::simd::swapPairs(base::simd::F32x4::loadS16(s - k - 3))).store(d + k);
        for (; k < frames; ++k)
            d[k] = loadSample(s[-k]);
    }
}

namespace
{
// Splits [0, frames) into runs whose taps idx + lo … idx + hi all lie in the readable range (the fast kernel) and
// single frames that need the zero-outside reader.
template <typename Fast, typename Slow>
void splitRuns(std::int64_t srcFrames, int pad, int lo, int hi, Fixed pos, Fixed step, int frames, Fast&& fast,
               Slow&& slow) noexcept
{
    const std::int64_t first = -static_cast<std::int64_t>(pad) - lo;   // smallest idx with idx + lo >= −pad
    const std::int64_t last = srcFrames + pad - 1 - hi;                // largest idx with idx + hi < srcFrames + pad
    int k = 0;
    Fixed p = pos;
    while (k < frames)
    {
        int m = 0;
        Fixed q = p;
        while (k + m < frames)
        {
            const std::int64_t i = indexOf(q);
            if (i < first || i > last)
                break;
            ++m;
            q += step;
        }
        if (m > 0)
        {
            fast(k, p, m);
            k += m;
            p = q;
        }
        else
        {
            slow(k, p);
            ++k;
            p += step;
        }
    }
}

template <typename Sample>
inline float tapAt(const Sample* s, std::int64_t i, std::int64_t srcFrames, int pad) noexcept
{
    return i >= -pad && i < srcFrames + pad ? loadSample(s[i]) : 0.0f;
}

template <typename Sample>
void hermite4CheckedImpl(const Sample* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos, Fixed step,
                         float* const* dst, int frames) noexcept
{
    if (channels <= 0 || channels > 2)
        return;
    splitRuns(
        srcFrames, pad, -1, 2, pos, step, frames,
        [&](int k, Fixed p, int m) {
            float* d[2] = {dst[0] + k, channels == 2 ? dst[1] + k : nullptr};
            hermite4(src, channels, p, step, d, m);
        },
        [&](int k, Fixed p) {
            const std::int64_t i = indexOf(p);
            const HermiteWeights w = hermiteWeights(fractionOf(p));
            for (int c = 0; c < channels; ++c)
                dst[c][k] = tapAt(src[c], i - 1, srcFrames, pad) * w.wm1 + tapAt(src[c], i, srcFrames, pad) * w.w0
                    + tapAt(src[c], i + 1, srcFrames, pad) * w.w1 + tapAt(src[c], i + 2, srcFrames, pad) * w.w2;
        });
}

template <typename Sample>
void linearCheckedImpl(const Sample* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos, Fixed step,
                       float* const* dst, int frames) noexcept
{
    if (channels <= 0 || channels > 2)
        return;
    splitRuns(
        srcFrames, pad, 0, 1, pos, step, frames,
        [&](int k, Fixed p, int m) {
            float* d[2] = {dst[0] + k, channels == 2 ? dst[1] + k : nullptr};
            scalar::linear(src, channels, p, step, d, m);
        },
        [&](int k, Fixed p) {
            const std::int64_t i = indexOf(p);
            const float x = fractionOf(p);
            for (int c = 0; c < channels; ++c)
            {
                const float a = tapAt(src[c], i, srcFrames, pad), b = tapAt(src[c], i + 1, srcFrames, pad);
                dst[c][k] = a + x * (b - a);
            }
        });
}
} // namespace

void hermite4Checked(const float* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos, Fixed step,
                     float* const* dst, int frames) noexcept
{
    hermite4CheckedImpl(src, channels, srcFrames, pad, pos, step, dst, frames);
}

void hermite4Checked16(const std::int16_t* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos,
                       Fixed step, float* const* dst, int frames) noexcept
{
    hermite4CheckedImpl(src, channels, srcFrames, pad, pos, step, dst, frames);
}

void linearChecked(const float* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos, Fixed step,
                   float* const* dst, int frames) noexcept
{
    linearCheckedImpl(src, channels, srcFrames, pad, pos, step, dst, frames);
}

void linearChecked16(const std::int16_t* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos,
                     Fixed step, float* const* dst, int frames) noexcept
{
    linearCheckedImpl(src, channels, srcFrames, pad, pos, step, dst, frames);
}
namespace
{
// Windowed-sinc tables, one per cutoff band, built once at start-up (static initialisation on the main thread, long
// before the audio thread runs; 5 × 257 × 16 floats = 82 KB). Band b serves |rate| <= kBandRate[b] with cutoff
// 0.92 / kBandRate[b] of Nyquist; faster rates use the last band.
constexpr int kSincPhases = 256;
constexpr int kSincBands = 5;
constexpr double kBandRate[kSincBands] = {1.0, 1.4142135623730951, 2.0, 2.8284271247461903, 4.0};

struct SincTables
{
    alignas(16) float coef[kSincBands][kSincPhases + 1][kSincTaps];

    static double besselI0(double x) noexcept
    {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 40; ++k)
        {
            term *= (x / (2.0 * k)) * (x / (2.0 * k));
            sum += term;
        }
        return sum;
    }

    SincTables() noexcept
    {
        constexpr double beta = 7.0, half = kSincTaps / 2.0, pi = 3.14159265358979323846;
        constexpr int kCenterTap = kSincTaps / 2 - 1;
        const double i0beta = besselI0(beta);
        for (int b = 0; b < kSincBands; ++b)
        {
            const double fc = 0.92 / kBandRate[b];
            for (int ph = 0; ph <= kSincPhases; ++ph)
            {
                const double x = static_cast<double>(ph) / kSincPhases;
                double h[kSincTaps], sum = 0.0;
                for (int j = 0; j < kSincTaps; ++j)
                {
                    const double t = static_cast<double>(j - kCenterTap) - x; // tap idx − 7 + j
                    const double u = fc * t;
                    const double sinc = std::fabs(u) < 1e-12 ? 1.0 : std::sin(pi * u) / (pi * u);
                    const double r = t / half;
                    const double w = r * r < 1.0 ? besselI0(beta * std::sqrt(1.0 - r * r)) / i0beta : 0.0;
                    h[j] = fc * sinc * w;
                    sum += h[j];
                }
                for (int j = 0; j < kSincTaps; ++j)
                    coef[b][ph][j] = static_cast<float>(h[j] / sum); // unity gain at DC for every phase
            }
        }
    }
};
const SincTables gSinc;

int sincBand(Fixed step) noexcept
{
    const double rate = std::fabs(fromFixed(step));
    for (int b = 0; b < kSincBands; ++b)
        if (rate <= kBandRate[b] * 1.000001)
            return b;
    return kSincBands - 1;
}

// One output sample: taps t[0 … 15] = src[idx − 7 … idx + 8], coefficients interpolated between two phases.
template <typename Tap>
inline float sincDot(const Tap* t, const float* c0, const float* c1, float f) noexcept
{
    float acc = 0.0f;
    for (int j = 0; j < kSincTaps; ++j)
        acc += loadSample(t[j]) * (c0[j] + f * (c1[j] - c0[j]));
    return acc;
}

template <typename Sample>
void sinc16CheckedImpl(const Sample* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos, Fixed step,
                       float* const* dst, int frames) noexcept
{
    const auto& table = gSinc.coef[sincBand(step)];
    constexpr int lo = -(kSincTaps / 2 - 1), hi = kSincTaps / 2;
    const auto phaseOf = [](Fixed p, int& ph, float& f) noexcept {
        const std::uint32_t low = static_cast<std::uint32_t>(p);
        ph = static_cast<int>(low >> 24); // 256 phases = the top 8 bits of the fraction
        f = static_cast<float>(low & 0xFFFFFFu) * (1.0f / 16777216.0f);
    };
    splitRuns(
        srcFrames, pad, lo, hi, pos, step, frames,
        [&](int k, Fixed p, int m) {
            for (int i = 0; i < m; ++i, p += step)
            {
                int ph;
                float f;
                phaseOf(p, ph, f);
                const std::int64_t idx = indexOf(p);
                for (int c = 0; c < channels; ++c)
                    dst[c][k + i] = sincDot(src[c] + idx + lo, table[ph], table[ph + 1], f);
            }
        },
        [&](int k, Fixed p) {
            int ph;
            float f;
            phaseOf(p, ph, f);
            const std::int64_t idx = indexOf(p);
            for (int c = 0; c < channels; ++c)
            {
                float t[kSincTaps];
                for (int j = 0; j < kSincTaps; ++j)
                    t[j] = tapAt(src[c], idx + lo + j, srcFrames, pad);
                dst[c][k] = sincDot(t, table[ph], table[ph + 1], f);
            }
        });
}
} // namespace

void sinc16Checked(const float* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos, Fixed step,
                   float* const* dst, int frames) noexcept
{
    sinc16CheckedImpl(src, channels, srcFrames, pad, pos, step, dst, frames);
}

void sinc16Checked16(const std::int16_t* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos,
                     Fixed step, float* const* dst, int frames) noexcept
{
    sinc16CheckedImpl(src, channels, srcFrames, pad, pos, step, dst, frames);
}
} // namespace engine::voice::kernels
