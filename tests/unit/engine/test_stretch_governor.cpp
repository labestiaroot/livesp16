// The MASTER TEMPO governor (engine/voice/stretch/StretchGovernor.h; the cycle budget, FX-864, FX-051 worst case).
#include "engine/voice/stretch/StretchGovernor.h"

#include <catch_amalgamated.hpp>

using namespace engine::voice::stretch;

TEST_CASE("stretch governor: FX-864 score and the low-quality tier", "[stretch][governor]")
{
    CHECK(govern({0, 0, 0}).score == 0);
    CHECK(govern({1, 5, 4}).score == 8 + 5 + 8);
    CHECK(govern({1, 24, 0}).tier == 0); // 32
    CHECK(govern({1, 25, 0}).tier == 1); // 33
    CHECK(govern({0, 1, 16}).tier == 1); // 33: sixteen stretched players alone are "heavy"
    CHECK(govern({0, 0, 16}).tier == 0);
}

TEST_CASE("stretch governor: 8 MASTER TEMPO voices with a typical FX load fit", "[stretch][governor]")
{
    // Typical: Reverb on the send, 6 inserts, 8 stretched voices.
    const auto d = govern({1, 6, 8});
    CHECK_FALSE(d.holdNew);
    CHECK(d.predictedCycles < GovernorConfig{}.deadlineCycles);
}

TEST_CASE("stretch governor: FX-051 worst case holds new MASTER TEMPO voices under the deadline", "[stretch][governor]")
{
    // 32 inserts on Distortion, Reverb, Send Delay (counted as the send — the Reverb is the send here, so the delay
    // runs as an insert-class load) and a Master Compressor: 8 + 32 + 1 = 41 → tier 1.
    const GovernorConfig cfg;
    GovernorInput in{1, 33, 0};
    int admitted = 0;
    // Voices start one after the other until the 1,445,442-cycle deadline engages holdNew.
    for (int v = 0; v < 80; ++v)
    {
        in.masterTempoVoices = admitted;
        const auto d = govern(in, cfg);
        CHECK(d.tier == 1);
        if (! d.holdNew)
            ++admitted;
    }
    in.masterTempoVoices = admitted;
    const auto d = govern(in, cfg);
    INFO("admitted " << admitted << " predicted " << d.predictedCycles);
    CHECK(admitted > 0);
    CHECK(admitted < 80);
    CHECK(d.holdNew);
    CHECK(d.predictedCycles <= cfg.deadlineCycles);
    // Without the FX the governor admits all 16 and switches to the cheaper tier (score 32 + … ≥ 33 at 16 voices +).
    GovernorInput light{0, 2, 0};
    int all = 0;
    for (int v = 0; v < 16; ++v)
    {
        light.masterTempoVoices = all;
        if (! govern(light, cfg).holdNew)
            ++all;
    }
    CHECK(all == 16);
}

TEST_CASE("stretch governor: cortexA9Calibrated profile invariants and tier/hold decisions", "[stretch][governor]")
{
    constexpr auto cfg = GovernorConfig::cortexA9Calibrated();
    CHECK(cfg.deadlineCycles == 1445442.0);
    CHECK(cfg.voiceCycles[0] < 16000.0);
    CHECK(cfg.voiceCycles[1] < 12000.0);
    CHECK(cfg.lowQualityScore == 33);

    const auto light = govern({0, 6, 8}, cfg);
    CHECK(light.score == 22);
    CHECK(light.tier == 0);
    CHECK_FALSE(light.holdNew);
    CHECK(light.predictedCycles < cfg.deadlineCycles);

    CHECK(govern({1, 24, 0}, cfg).tier == 0);
    CHECK(govern({1, 25, 0}, cfg).tier == 1);

    GovernorInput heavy{1, 33, 0};
    int admitted = 0;
    for (int v = 0; v < 80; ++v)
    {
        heavy.masterTempoVoices = admitted;
        const auto d = govern(heavy, cfg);
        CHECK(d.tier == 1);
        if (! d.holdNew)
            ++admitted;
    }
    CHECK(admitted > 0);
    CHECK(admitted < 80);
    heavy.masterTempoVoices = admitted;
    const auto atLimit = govern(heavy, cfg);
    CHECK(atLimit.holdNew);
    CHECK(atLimit.predictedCycles <= cfg.deadlineCycles);
}

TEST_CASE("stretch governor: postE1DCalibrated() invariants, light fit and heavy hold", "[stretch][governor]")
{
    constexpr auto cfg = GovernorConfig::postE1DCalibrated();
    CHECK(GovernorConfig::kPostE1DInsertCycles == 14000.0);
    CHECK(GovernorConfig::kPostE1DReverbCycles == 19000.0);
    CHECK(cfg.lowQualityScore == 33);
    CHECK(cfg.deadlineCycles == 1445442.0);
    CHECK(cfg.baseCycles == 120000.0);
    CHECK(cfg.insertCycles == 14000.0);
    CHECK(cfg.reverbCycles == 19000.0);
    CHECK(cfg.voiceCycles[0] == 15200.0);
    CHECK(cfg.voiceCycles[1] == 11400.0);

    const auto light = govern({0, 6, 8}, cfg);
    CHECK(light.score == 22);
    CHECK(light.tier == 0);
    CHECK_FALSE(light.holdNew);
    CHECK(light.predictedCycles < cfg.deadlineCycles);

    GovernorInput heavy{1, 33, 0};
    int admitted = 0;
    for (int v = 0; v < 80; ++v)
    {
        heavy.masterTempoVoices = admitted;
        const auto d = govern(heavy, cfg);
        CHECK(d.tier == 1);
        if (! d.holdNew)
            ++admitted;
    }
    CHECK(admitted > 0);
    CHECK(admitted < 80);
    heavy.masterTempoVoices = admitted;
    const auto atLimit = govern(heavy, cfg);
    CHECK(atLimit.holdNew);
    CHECK(atLimit.predictedCycles <= cfg.deadlineCycles);
}
