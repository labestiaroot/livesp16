// SPEC-RED-01A: ExternalProcessor::invertReturn negates return & correlates signedPeak (180 deg DSF polarity).
#include "engine/afs/AnalogFilterSlot.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <vector>

using namespace engine::afs;

TEST_CASE("afs: ExternalProcessor invertReturn negates return and correlates signedPeak", "[afs][red01]")
{
    ExternalProcessor ext;
    ext.prepare(44100.0, 512);

    std::array<float, engine::kBlockFrames> inL{}, inR{}, retL{}, retR{};
    for (int i = 0; i < engine::kBlockFrames; ++i)
    {
        inL[static_cast<std::size_t>(i)] = 0.25f * static_cast<float>(i + 1) / 64.0f;
        inR[static_cast<std::size_t>(i)] = -0.15f * static_cast<float>(i + 1) / 64.0f;
        retL[static_cast<std::size_t>(i)] = -0.5f;
        retR[static_cast<std::size_t>(i)] = 0.25f;
    }

    SECTION("invertReturn=false copies return directly, invertReturn=true negates return")
    {
        ext.invertReturn = false;
        ext.setReturn(retL.data(), retR.data());
        auto l1 = inL;
        auto r1 = inR;
        ext.process(l1.data(), r1.data(), engine::kBlockFrames, {});
        CHECK(l1[0] == Catch::Approx(-0.5f));
        CHECK(r1[0] == Catch::Approx(0.25f));

        ext.invertReturn = true;
        ext.setReturn(retL.data(), retR.data());
        auto l2 = inL;
        auto r2 = inR;
        ext.process(l2.data(), r2.data(), engine::kBlockFrames, {});
        CHECK(l2[0] == Catch::Approx(0.5f));
        CHECK(r2[0] == Catch::Approx(-0.25f));
    }

    SECTION("ping cross-correlation detects negative and positive polarity accurately")
    {
        const auto runPing = [&](bool hardwareInverts, bool enableInvertFix)
        {
            ext.reset();
            ext.invertReturn = enableInvertFix;
            ext.startPing();
            REQUIRE(ext.pinging());

            constexpr int kLoopDelayBlocks = 2; // 128 samples loop delay
            std::array<std::array<float, engine::kBlockFrames>, 4> pipeL{};
            std::array<std::array<float, engine::kBlockFrames>, 4> pipeR{};
            int head = 0;

            for (int b = 0; b < 140 && ext.pinging(); ++b)
            {
                const int tap = (head + 4 - kLoopDelayBlocks) % 4;
                std::array<float, engine::kBlockFrames> delayedL = pipeL[static_cast<std::size_t>(tap)];
                std::array<float, engine::kBlockFrames> delayedR = pipeR[static_cast<std::size_t>(tap)];
                if (hardwareInverts)
                {
                    for (int i = 0; i < engine::kBlockFrames; ++i)
                    {
                        delayedL[static_cast<std::size_t>(i)] = -delayedL[static_cast<std::size_t>(i)];
                        delayedR[static_cast<std::size_t>(i)] = -delayedR[static_cast<std::size_t>(i)];
                    }
                }
                ext.setReturn(delayedL.data(), delayedR.data());
                std::array<float, engine::kBlockFrames> bufL{}, bufR{};
                ext.process(bufL.data(), bufR.data(), engine::kBlockFrames, {});
                std::copy_n(ext.sendL(), engine::kBlockFrames, pipeL[static_cast<std::size_t>(head)].begin());
                std::copy_n(ext.sendR(), engine::kBlockFrames, pipeR[static_cast<std::size_t>(head)].begin());
                head = (head + 1) % 4;
            }
            REQUIRE_FALSE(ext.pinging());
        };

        runPing(true, false);
        CHECK(ext.measuredLatency() >= 64);
        CHECK(ext.measuredPolarity() == -1);
        CHECK(ext.measuredCorrelation() < -0.95f);

        runPing(true, true);
        CHECK(ext.measuredLatency() >= 64);
        CHECK(ext.measuredPolarity() == 1);
        CHECK(ext.measuredCorrelation() > 0.95f);
    }

    SECTION("AnalogFilterSlot forwards setInvertReturn")
    {
        AnalogFilterSlot slot;
        slot.prepare(44100.0, 512);
        CHECK_FALSE(slot.invertReturn());
        slot.setInvertReturn(true);
        CHECK(slot.invertReturn());
        CHECK(slot.external().invertReturn);
    }
}
