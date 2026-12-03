// Library worker budgets (ported from v1 tests/bench/bench_decode.cpp), Cortex-A9 cycles (1 cycle = 1 ns, the
// harness convention); the unit measures them (HIL: `bench_decode 2` enforces), a host or qemu-arm run ranks and
// guards regressions only.
//
//   decode_wav16_stereo_1s       1 s of 16-bit stereo 44.1 kHz from memory: probe + read + hash + convert;
//                                ≥ 100× real time → 10 ms
//   decode_preview_5s            a 5 s preview at the engine rate ≤ 80 ms (LIB-011)
//   decode_resample_4096         4096 output frames, one channel, 48 → 44.1 kHz: stereo at ≥ 15× real time = 3.1 ms
//   decode_resample_4096_scalar  the same with the scalar reference kernel (reference, same budget)
//   decode_hash_1mb              XXH64 of 1 MB at ≥ 200 MB/s = 5 ms
//   decode_wav16_2s_48k          2 s of 16-bit stereo 48 kHz decoded for 44.1 kHz: ≥ 15× real time = 133 ms
// All audio is generated here.
#include "bench/harness/Bench.h"
#include "unit/services/LibraryTestAudio.h"

#include "services/library/Decoder.h"
#include "services/library/Hash.h"
#include "services/library/Resampler.h"

#include <cstdint>
#include <vector>

using namespace services::library;

namespace
{
std::vector<unsigned char> wav16(double seconds, int channels, double rate)
{
    libtest::Spec s;
    s.channels = channels;
    s.rate = rate;
    const auto frames = static_cast<std::int64_t>(seconds * rate);
    std::vector<std::vector<float>> src;
    for (int c = 0; c < channels; ++c)
        src.push_back(libtest::noise(frames, static_cast<std::uint32_t>(c + 1), 0.7));
    return libtest::encode(s, src);
}

float decodeOnce(const std::vector<unsigned char>& bytes, double rate)
{
    MemorySource in(bytes.data(), bytes.size());
    DecodeReport report;
    auto r = Decoder::decode(in, rate, report, {});
    return r.ok() ? r.value().buffer->sampleAt(0, 1) : 0.0f;
}
} // namespace

BENCH(decode_wav16_stereo_1s, 10'000'000)
{
    const auto bytes = wav16(1.0, 2, 44100);
    state.run([&] { bench::doNotOptimize(decodeOnce(bytes, 44100)); });
}

BENCH(decode_preview_5s, 80'000'000)
{
    const auto bytes = wav16(5.0, 2, 44100);
    state.run([&] { bench::doNotOptimize(decodeOnce(bytes, 44100)); });
}

BENCH(decode_resample_4096, 3'100'000)
{
    const Resampler rs(48000, 44100);
    const auto in = libtest::noise(4500, 3);
    std::vector<float> out(4096);
    state.run([&] {
        rs.process(in.data(), 4500, out.data(), 4096);
        bench::doNotOptimize(out[17]);
    });
}

BENCH(decode_resample_4096_scalar, 3'100'000)
{
    const Resampler rs(48000, 44100);
    const auto in = libtest::noise(4500, 3);
    std::vector<float> out(4096);
    state.run([&] {
        rs.process(in.data(), 4500, out.data(), 4096, Resampler::Kernel::Scalar);
        bench::doNotOptimize(out[17]);
    });
}

BENCH(decode_hash_1mb, 5'000'000)
{
    const auto data = libtest::noise(1 << 18, 5);
    state.run([&] { bench::doNotOptimize(Xxh64::of(data.data(), data.size() * sizeof(float))); });
}

BENCH(decode_wav16_2s_48k, 133'000'000)
{
    const auto bytes = wav16(2.0, 2, 48000);
    state.run([&] { bench::doNotOptimize(decodeOnce(bytes, 44100)); });
}
