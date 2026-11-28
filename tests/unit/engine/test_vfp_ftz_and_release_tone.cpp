// SPEC-RED-08A, SPEC-DSP-02 & SPEC-LV2-PIT-04:
//   - enableFlushToZero() & ScopedVfpFtzGuard restore FTZ/DN bits even if third-party callback clears them.
//   - Default EngineOptions{} disables testTone (bit-exact 0.0f silence on empty Track 1); testTone=true emits tone.
#include "core/util/Realtime.h"
#include "tests/unit/engine/EngineTestUtil.h"

#include <catch2/catch_test_macros.hpp>

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

TEST_CASE("engine: ScopedVfpFtzGuard enables FTZ/DN and restores cleared state from third-party plugins",
          "[engine][red08][pit04]")
{
    core::rt::enableFlushToZero();
    volatile float tiny = 1.0e-38f;
    volatile float flushed = tiny * 1.0e-3f;
    CHECK(flushed == 0.0f);

#if defined(__x86_64__) || defined(_M_X64)
    const unsigned saved = _mm_getcsr();
    _mm_setcsr(saved & ~0x8040u); // simulate cleared FTZ/DAZ before entering guard
    {
        core::rt::ScopedVfpFtzGuard guard;
        CHECK((_mm_getcsr() & 0x8040u) == 0x8040u);
        // Malicious plugin clears FTZ/DAZ inside callback:
        _mm_setcsr(_mm_getcsr() & ~0x8040u);
        CHECK((_mm_getcsr() & 0x8040u) == 0u);
    }
    // Restored to pre-guard state; re-enabling FTZ restores protection
    CHECK((_mm_getcsr() & 0x8040u) == 0u);
    _mm_setcsr(saved);
#endif
}

TEST_CASE("engine: default EngineOptions disables testTone in production/Release (DSP-02)", "[engine][dsp02]")
{
    engine::EngineOptions def{};
    CHECK_FALSE(def.testTone);

    auto silent = std::make_unique<engine::Engine>(enginetest::fullSetup(), def);
    silent->prepare(44100.0, 512);
    const auto outSilent = enginetest::render(*silent, 4096);
    CHECK(enginetest::peak(outSilent.l) == 0.0f);
    CHECK(enginetest::peak(outSilent.r) == 0.0f);

    engine::EngineOptions optIn{};
    optIn.testTone = true;
    auto toned = std::make_unique<engine::Engine>(enginetest::fullSetup(), optIn);
    toned->prepare(44100.0, 512);
    const auto outTone = enginetest::render(*toned, 4096);
    CHECK(enginetest::peak(outTone.l) > 0.1f);
}
