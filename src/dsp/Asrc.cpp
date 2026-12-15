#include "dsp/Asrc.h"

#include "base/simd/F32x4.h"
#include "dsp/Interp.h"

#include <cmath>

namespace dsp
{
namespace
{
constexpr double kPi = 3.14159265358979323846;

double besselI0(double x) noexcept
{
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 40; ++k)
    {
        term *= (x / 2.0) / k;
        sum += term * term;
    }
    return sum;
}

struct Design
{
    int taps, phaseBits;
    double beta;
};

constexpr Design designOf(AsrcQuality q) noexcept
{
    switch (q)
    {
    case AsrcQuality::High: return {32, 7, 10.0};
    case AsrcQuality::Standard: return {16, 7, 10.0};
    case AsrcQuality::LowCpu: break;
    }
    return {4, 0, 0.0};
}
} // namespace

void AsrcTable::build(AsrcQuality quality, double cutoff)
{
    quality_ = quality;
    const Design d = designOf(quality);
    taps_ = d.taps;
    phaseBits_ = d.phaseBits;
    if (quality == AsrcQuality::LowCpu)
    {
        coeffs_.clear();
        return;
    }
    cutoff = (! std::isfinite(cutoff) || cutoff < 0.01) ? 0.01 : (cutoff > 0.49 ? 0.49 : cutoff);
    const int phases = 1 << phaseBits_;
    coeffs_.assign(static_cast<std::size_t>((phases + 1) * taps_), 0.0f); // rt-ok: message thread (table build)
    const double i0Beta = besselI0(d.beta);
    const int centre = taps_ / 2 - 1;
    std::vector<double> row(static_cast<std::size_t>(taps_)); // rt-ok: message thread (table build)
    for (int p = 0; p <= phases; ++p)
    {
        double sum = 0.0;
        for (int k = 0; k < taps_; ++k)
        {
            // Tap k reads input frame base + k − centre; the output sits at base + p / phases.
            const double x = static_cast<double>(k - centre) - static_cast<double>(p) / phases;
            const double arg = 2.0 * kPi * cutoff * x;
            const double sinc = x == 0.0 ? 1.0 : std::sin(arg) / arg;
            const double r = x / (taps_ / 2.0);
            const double window = std::fabs(r) >= 1.0 ? 0.0 : besselI0(d.beta * std::sqrt(1.0 - r * r)) / i0Beta;
            row[static_cast<std::size_t>(k)] = 2.0 * cutoff * sinc * window;
            sum += row[static_cast<std::size_t>(k)];
        }
        for (int k = 0; k < taps_; ++k) // unity gain at DC in every phase
            coeffs_[static_cast<std::size_t>(p * taps_ + k)] = static_cast<float>(row[static_cast<std::size_t>(k)] / sum);
    }
}

std::uint64_t Asrc::toFixed(double step) noexcept
{
    if (! std::isfinite(step))
        step = 1.0;
    step = step < 0.0625 ? 0.0625 : (step > 16.0 ? 16.0 : step);
    return static_cast<std::uint64_t>(step * 4294967296.0 + 0.5);
}

void Asrc::prepare(const AsrcTable& table, double step) noexcept
{
    table_ = &table;
    reset(step);
}

void Asrc::reset(double step, double frac) noexcept
{
    step_ = toFixed(step);
    frac = (! std::isfinite(frac) || frac < 0.0 || frac >= 1.0) ? 0.0 : frac;
    pos_ = static_cast<std::uint64_t>(frac * 4294967296.0);
}

// Output i sits at pos_i: pos_0 = pos_, pos_{i+1} = pos_i + s_{i+1}, s_j = s0 + j·δ (δ = (s1 − s0) / n, truncated),
// and the call ends at pos_{n−1} + s1 exactly (so the step is exactly s1 afterwards).
Asrc::Walk Asrc::walk(int n, std::uint64_t s1) const noexcept
{
    const auto s0 = static_cast<std::int64_t>(step_);
    const std::int64_t delta = n > 0 ? (static_cast<std::int64_t>(s1) - s0) / n : 0;
    const auto m = static_cast<std::int64_t>(n > 0 ? n - 1 : 0);
    const std::int64_t span = m * s0 + delta * (m * (m + 1) / 2);
    const std::uint64_t last = pos_ + static_cast<std::uint64_t>(span);
    return {last, last + s1};
}

int Asrc::framesNeeded(int n, double stepEnd) const noexcept
{
    if (n <= 0 || table_ == nullptr)
        return 0;
    return static_cast<int>(walk(n, toFixed(stepEnd)).last >> 32) + table_->lookahead();
}

int Asrc::advance(int n, double stepEnd) const noexcept
{
    if (n <= 0 || table_ == nullptr)
        return 0;
    return static_cast<int>(walk(n, toFixed(stepEnd)).next >> 32);
}

int Asrc::process(const float* const* in, float* const* out, int channels, int n, double stepEnd) noexcept
{
    using base::simd::F32x4;
    if (n <= 0 || channels <= 0 || table_ == nullptr || in == nullptr || out == nullptr)
        return 0;
    channels = channels > kMaxChannels ? kMaxChannels : channels;
    const std::uint64_t s1 = toFixed(stepEnd);
    const auto s0 = static_cast<std::int64_t>(step_);
    const std::int64_t delta = (static_cast<std::int64_t>(s1) - s0) / n;
    std::int64_t s = s0;
    std::uint64_t pos = pos_;
    const AsrcTable& t = *table_;
    const int taps = t.taps();
    const int centre = t.history();

    if (t.quality() == AsrcQuality::LowCpu)
    {
        for (int i = 0; i < n; ++i)
        {
            const auto k = static_cast<std::ptrdiff_t>(pos >> 32);
            const float f = static_cast<float>(static_cast<std::uint32_t>(pos)) * (1.0f / 4294967296.0f);
            for (int c = 0; c < channels; ++c)
                if (out[c] != nullptr)
                {
                    const float* x = in[c] + k;
                    out[c][i] = interp::hermite(x[-1], x[0], x[1], x[2], f);
                }
            s += delta;
            pos += i + 1 < n ? static_cast<std::uint64_t>(s) : s1;
        }
    }
    else
    {
        const int phaseBits = t.phaseBits();
        alignas(16) float h[kMaxTaps];
        for (int i = 0; i < n; ++i)
        {
            const auto k = static_cast<std::ptrdiff_t>(pos >> 32);
            const auto frac = static_cast<std::uint32_t>(pos);
            const auto p = static_cast<int>(frac >> (32 - phaseBits));
            const float a = static_cast<float>(frac << phaseBits) * (1.0f / 4294967296.0f);
            const float* h0 = t.phase(p);
            const float* h1 = h0 + taps;
            const F32x4 va = F32x4::splat(a);
            for (int j = 0; j < taps; j += 4)
            {
                const F32x4 c0 = F32x4::load(h0 + j);
                (c0 + va * (F32x4::load(h1 + j) - c0)).store(h + j);
            }
            for (int c = 0; c < channels; ++c)
            {
                if (out[c] == nullptr)
                    continue;
                const float* x = in[c] + k - centre;
                F32x4 acc = F32x4::zero();
                for (int j = 0; j < taps; j += 4)
                    acc = acc + F32x4::load(h + j) * F32x4::load(x + j);
                out[c][i] = horizontalSum(acc);
            }
            s += delta;
            pos += i + 1 < n ? static_cast<std::uint64_t>(s) : s1;
        }
    }
    step_ = s1;
    const auto whole = static_cast<int>(pos >> 32);
    pos_ = pos & 0xffffffffu;
    return whole;
}
} // namespace dsp
