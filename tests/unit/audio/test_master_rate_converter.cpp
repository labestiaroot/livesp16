// audio/MasterRateConverter: the fixed-ratio converter that lets a 48 / 88.2 / 96 kHz desktop master run the 44.1 kHz
// engine (plan §8.6). A sine made by the "engine" at 44.1 kHz must come out of the device at the device rate with the
// same frequency and ≤ −84 dB THD+N; a sine at the device's inputs must reach the engine the same way; neither FIFO may
// run dry or over over long runs of irregular device periods.
#include "audio/bridge/MasterRateConverter.h"
#include "base/rt/RealtimeContract.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <vector>

namespace
{
constexpr double kPi = 3.14159265358979323846;

// THD+N (dB) of y against the best-fitting sine of angular frequency w per sample (gain and phase free).
double thdn(const std::vector<float>& y, double w, std::size_t skip)
{
    double ss = 0, cc = 0, sc = 0, ys = 0, yc = 0;
    for (std::size_t k = skip; k < y.size(); ++k)
    {
        const double t = static_cast<double>(k);
        const double s = std::sin(w * t), c = std::cos(w * t), v = static_cast<double>(y[k]);
        ss += s * s, cc += c * c, sc += s * c, ys += v * s, yc += v * c;
    }
    const double det = ss * cc - sc * sc, a = (ys * cc - yc * sc) / det, b = (yc * ss - ys * sc) / det;
    double err = 0, sig = 0;
    for (std::size_t k = skip; k < y.size(); ++k)
    {
        const double t = static_cast<double>(k);
        const double fit = a * std::sin(w * t) + b * std::cos(w * t);
        const double e = static_cast<double>(y[k]) - fit;
        err += e * e;
        sig += fit * fit;
    }
    return 10.0 * std::log10(err / sig);
}

// The "engine": a sine on every output at the rate it was prepared with, and a recording of its first input.
class SineEngine final : public hal::AudioCallback
{
public:
    explicit SineEngine(double freq) : freq_(freq) {}
    void prepare(const hal::AudioFormat& f) override
    {
        format = f;
        prepared = true;
    }
    void process(const hal::AudioIO& io) noexcept override
    {
        maxFrames = std::max(maxFrames, io.frames);
        for (int i = 0; i < io.frames; ++i)
        {
            const auto v = static_cast<float>(0.5 * std::sin(2.0 * kPi * freq_ * static_cast<double>(t_ + i) / format.rate));
            for (auto* out : io.outputs)
                out[i] = v;
            if (! io.inputs.empty())
            {
                base::rt::ScopedAllowAllocation recording; // the test's own vector
                recorded.push_back(io.inputs[0][i]);
            }
        }
        t_ += io.frames;
    }

    hal::AudioFormat format {};
    bool prepared = false;
    int maxFrames = 0;
    std::vector<float> recorded;

private:
    double freq_;
    std::int64_t t_ = 0;
};

struct RunResult
{
    std::vector<float> out;   // device output channel 0
    std::uint64_t engineFrames = 0, deviceFrames = 0;
};

// Drives the converter like a device would: irregular periods (64 … 1500 frames, so some are chunked), inputs a sine of
// `inFreq` at the device rate.
RunResult drive(audio::MasterRateConverter& conv, double rate, int inputs, double seconds, double inFreq = 1000.0)
{
    hal::AudioFormat f;
    f.rate = rate;
    f.periodFrames = 1500;
    f.inputChannels = inputs;
    f.outputChannels = 2;
    conv.prepare(f);
    RunResult r;
    std::vector<float> l(1500), rr(1500), in0(1500), in1(1500);
    float* outs[] = {l.data(), rr.data()};
    const float* ins[] = {in0.data(), in1.data()};
    const int periods[] = {256, 64, 1500, 128, 333, 1024, 1025, 97};
    std::uint64_t index = 0;
    std::int64_t t = 0;
    const auto total = static_cast<std::int64_t>(seconds * rate);
    base::rt::ScopedRealtimeThread realtime; // process() must not allocate
    while (t < total)
    {
        const int n = periods[index % std::size(periods)];
        for (int i = 0; i < n; ++i)
            in0[static_cast<std::size_t>(i)] = in1[static_cast<std::size_t>(i)] =
                static_cast<float>(0.5 * std::sin(2.0 * kPi * inFreq * static_cast<double>(t + i) / rate));
        hal::AudioIO io;
        io.outputs = std::span<float* const>(outs, 2);
        io.inputs = std::span<const float* const>(ins, static_cast<std::size_t>(inputs));
        io.frames = n;
        io.periodIndex = index++;
        conv.process(io);
        {
            base::rt::ScopedAllowAllocation recording; // the test's own vector, not the converter
            r.out.insert(r.out.end(), l.begin(), l.begin() + n);
        }
        t += n;
    }
    r.deviceFrames = static_cast<std::uint64_t>(t);
    r.engineFrames = conv.engineFrames();
    return r;
}
} // namespace

TEST_CASE("the converter is needed only off 44.1 kHz", "[audio][rate]")
{
    CHECK_FALSE(audio::MasterRateConverter::needed(44100.0));
    CHECK(audio::MasterRateConverter::needed(48000.0));
    CHECK(audio::MasterRateConverter::needed(88200.0));
    CHECK(audio::MasterRateConverter::needed(96000.0));
    CHECK_FALSE(audio::MasterRateConverter::needed(0.0));
}

TEST_CASE("the engine runs at 44.1 kHz behind a 48 / 88.2 / 96 kHz device: clean sine at the outputs", "[audio][rate]")
{
    const double rate = GENERATE(48000.0, 88200.0, 96000.0, 44100.0);
    CAPTURE(rate);
    SineEngine engine(1000.0);
    audio::MasterRateConverter conv(engine);
    const auto r = drive(conv, rate, 0, 3.0);
    REQUIRE(engine.prepared);
    CHECK(engine.format.rate == 44100.0);
    CHECK(engine.format.outputChannels == 2);
    CHECK(engine.maxFrames <= engine.format.periodFrames);
    // Same clock: the engine ran exactly the device time, give or take the converter's look-ahead.
    const double expected = static_cast<double>(r.deviceFrames) * 44100.0 / rate;
    CHECK(std::abs(static_cast<double>(r.engineFrames) - expected) < 40.0);
    // 1 kHz at the device rate, gain and phase free; the first 10 ms (the converter's start-up) skipped.
    const double db = thdn(r.out, 2.0 * kPi * 1000.0 / rate, static_cast<std::size_t>(rate / 100));
    CAPTURE(db);
    CHECK(db < -84.0);
}

TEST_CASE("device inputs reach the 44.1 kHz engine converted, and the FIFO never runs dry", "[audio][rate]")
{
    const double rate = GENERATE(48000.0, 96000.0);
    CAPTURE(rate);
    SineEngine engine(1000.0);
    audio::MasterRateConverter conv(engine);
    const auto r = drive(conv, rate, 2, 20.0, 3000.0);
    CHECK(engine.format.inputChannels == 2);
    CHECK(conv.inputUnderruns() == 0);
    CHECK(conv.inputOverruns() == 0);
    REQUIRE(engine.recorded.size() == r.engineFrames);
    const double db = thdn(engine.recorded, 2.0 * kPi * 3000.0 / 44100.0, 4410);
    CAPTURE(db);
    CHECK(db < -84.0);
    CHECK(conv.addedInputLatency() > 0);
    CHECK(conv.addedInputLatency() < 128);
}

TEST_CASE("cheaper qualities still convert (LOW CPU, STANDARD)", "[audio][rate]")
{
    const auto q = GENERATE(dsp::AsrcQuality::LowCpu, dsp::AsrcQuality::Standard);
    SineEngine engine(1000.0);
    audio::MasterRateConverter::Options o;
    o.quality = q;
    audio::MasterRateConverter conv(engine, o);
    const auto r = drive(conv, 48000.0, 2, 2.0);
    CHECK(conv.inputUnderruns() == 0);
    const double db = thdn(r.out, 2.0 * kPi * 1000.0 / 48000.0, 480);
    CAPTURE(db);
    CHECK(db < (q == dsp::AsrcQuality::LowCpu ? -40.0 : -84.0));
}
