// The input stage and the threshold kernel (SMP-002/003/004, MIX-021; ported from v1 test_sampling_input): the
// threshold table, the first crossing, the soft limiter on / off per input channel, the meter and the clip flags.
#include "engine/taps/InputStage.h"
#include "engine/taps/Threshold.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <memory>

using namespace engine::taps;
using engine::kBlockFrames;

namespace
{
using Block = std::array<float, kBlockFrames>;
}

TEST_CASE("taps.threshold: −60…−20 dB in 1 dB steps, OFF and PLAY have no level", "[engine][taps]")
{
    CHECK(thresholdGain(kThresholdOff) == 0.0f);
    CHECK(thresholdGain(kThresholdPlay) == 0.0f);
    CHECK(thresholdDb(1) == -60);
    CHECK(thresholdDb(kThresholdLevels) == -20);
    for (int i = 1; i <= kThresholdLevels; ++i)
        CHECK(static_cast<double>(thresholdGain(i)) == Catch::Approx(std::pow(10.0, (i - 61) / 20.0)).epsilon(1e-5));
}

TEST_CASE("taps.threshold: first frame strictly above the threshold on either channel", "[engine][taps]")
{
    Block l {}, r {};
    const float thr = thresholdGain(21); // −40 dB
    CHECK(firstAbove(l.data(), r.data(), kBlockFrames, thr) == -1);
    l[37] = thr; // equal is not above
    CHECK(firstAbove(l.data(), r.data(), kBlockFrames, thr) == -1);
    r[41] = -1.01f * thr;
    CHECK(firstAbove(l.data(), r.data(), kBlockFrames, thr) == 41);
    l[5] = 0.5f;
    CHECK(firstAbove(l.data(), r.data(), kBlockFrames, thr) == 5);
    CHECK(firstAbove(l.data(), nullptr, kBlockFrames, thr) == 5);
    CHECK(firstAbove(nullptr, nullptr, kBlockFrames, thr) == -1);
    // Odd lengths (the SIMD body and its tail).
    Block t {};
    t[kBlockFrames - 1] = 0.5f;
    CHECK(firstAbove(t.data(), nullptr, kBlockFrames, thr) == kBlockFrames - 1);
    CHECK(firstAbove(t.data(), nullptr, kBlockFrames - 1, thr) == -1);
}

TEST_CASE("taps.input: limiter OFF passes the raw input; ON shapes only above −3 dBFS", "[engine][taps]")
{
    auto b = std::make_unique<engine::BlockBuffers>();
    alignas(16) Block inL {}, inR {};
    for (int i = 0; i < kBlockFrames; ++i)
    {
        inL[static_cast<std::size_t>(i)] = 0.5f * std::sin(0.3f * static_cast<float>(i));
        inR[static_cast<std::size_t>(i)] = -inL[static_cast<std::size_t>(i)];
    }
    auto st = std::make_unique<InputStage>();
    b->inputs[0] = inL.data();
    b->inputs[1] = inR.data();
    st->process(*b);
    CHECK(b->inputs[0] == inL.data()); // OFF: no copy
    CHECK(static_cast<double>(st->peak(0)) == Catch::Approx(0.5).margin(0.01));
    CHECK_FALSE(st->clipped());

    st->setLimiter(true);
    st->process(*b);
    CHECK(b->inputs[0] == inL.data()); // ON, but quiet (−6 dBFS < −3 dBFS): the shaper is identity, no copy

    for (int i = 0; i < kBlockFrames; ++i)
        inL[static_cast<std::size_t>(i)] = inR[static_cast<std::size_t>(i)] = (i % 2 ? 1.0f : -1.0f);
    b->inputs[0] = inL.data();
    b->inputs[1] = inR.data();
    st->process(*b);
    REQUIRE(b->inputs[0] != inL.data());
    const float ceiling = std::pow(10.0f, -0.3f / 20.0f);
    for (int i = 0; i < kBlockFrames; ++i)
    {
        CHECK(std::fabs(b->inputs[0][i]) <= ceiling);
        CHECK(std::fabs(b->inputs[0][i]) > 0.9f);
    }
    CHECK(inL[0] == -1.0f); // the raw block is untouched
    CHECK(st->clipped());
    CHECK(st->clipped(1));
    CHECK(st->peak(0) <= ceiling);

    b->inputs[0] = b->inputs[1] = nullptr;
    st->process(*b);
    CHECK(st->peak(0) == 0.0f);
    CHECK(b->inputs[0] == nullptr);
}

TEST_CASE("taps.input: every input channel is limited and metered on its own (a USB interface's inputs)",
          "[engine][taps]")
{
    namespace in = model::input;
    auto b = std::make_unique<engine::BlockBuffers>();
    alignas(16) Block quiet {}, loud {};
    for (int i = 0; i < kBlockFrames; ++i)
    {
        quiet[static_cast<std::size_t>(i)] = 0.25f;
        loud[static_cast<std::size_t>(i)] = i % 2 ? 1.0f : -1.0f;
    }
    auto st = std::make_unique<InputStage>();
    st->setLimiter(true);
    b->inputs[in::kInUsbFirst] = quiet.data();    // USB 1
    b->inputs[in::kInUsbFirst + 9] = loud.data(); // USB 10
    st->process(*b);
    CHECK(b->inputs[in::kInUsbFirst] == quiet.data()); // below the knee: untouched, no copy
    REQUIRE(b->inputs[in::kInUsbFirst + 9] != loud.data());
    CHECK(static_cast<double>(st->peak(in::kInUsbFirst)) == Catch::Approx(0.25));
    CHECK(st->peak(in::kInUsbFirst + 9) <= std::pow(10.0f, -0.3f / 20.0f));
    CHECK(st->clipped(in::kInUsbFirst + 9));
    CHECK_FALSE(st->clipped(in::kInUsbFirst));
    CHECK(st->peak(0) == 0.0f); // no LINE IN
    CHECK(st->peak(-1) == 0.0f);
    CHECK_FALSE(st->clipped(InputStage::kInputs));
}
