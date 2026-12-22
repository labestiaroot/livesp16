// StretcherBank (engine/voice/stretch/StretcherBank.h): the per-voice set of the selected backend, the RT-safe swap
// (base::rt::ObjectSwap), the priming budget, the sample tempos, the governor wiring.
#include "base/rt/RealtimeContract.h"
#include "engine/voice/stretch/StretcherBank.h"
#include "unit/dsp/StretchHarness.h"

#include <catch_amalgamated.hpp>

#include <string>
#include <vector>

using engine::voice::stretch::StretcherBank;

TEST_CASE("stretch bank: prepare builds the default backend", "[stretch][bank]")
{
    StretcherBank bank;
    bank.prepare(44100.0, 64);
    CHECK(bank.installedName() == StretcherBank::kDefaultBackend);
    CHECK(bank.selected() == std::string(StretcherBank::kDefaultBackend));
    for (int t = 0; t < StretcherBank::kLanes; ++t)
        CHECK(bank.lane(t) != nullptr);
    CHECK(bank.lane(0) != bank.lane(1));
    CHECK(bank.scratchFrames() >= 64);
    CHECK(bank.scratch(0, 0) != nullptr);
    CHECK(bank.scratch(15, 1) != nullptr);
}

TEST_CASE("stretch bank: select queues a set, the audio thread installs it, collect frees the old one",
          "[stretch][bank]")
{
    StretcherBank bank;
    bank.prepare(44100.0, 64);
    const auto gen = bank.generation();
    std::vector<std::string> lines;
    REQUIRE(bank.select("pvoc", [&](const std::string& l) { lines.push_back(l); }));
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].find("STRETCH backend=pvoc") != std::string::npos);
    CHECK(bank.installedName() == StretcherBank::kDefaultBackend); // not before the next block
    {
        base::rt::ScopedRealtimeThread realtime; // the install allocates and frees nothing
        bank.beginBlock({});
    }
    CHECK(bank.installedName() == "pvoc");
    CHECK(bank.generation() != gen);
    bank.collect();
    // A second select while the first is still queued replaces it.
    REQUIRE(bank.select("wsola"));
    REQUIRE(bank.select("none"));
    {
        base::rt::ScopedRealtimeThread realtime;
        bank.beginBlock({});
    }
    CHECK(bank.installedName() == "none");
    CHECK(bank.lane(3) == nullptr); // "none": MASTER TEMPO plays as RESAMPLE
    bank.collect();
    // Unknown names change nothing.
    lines.clear();
    CHECK_FALSE(bank.select("no-such-backend", [&](const std::string& l) { lines.push_back(l); }));
    CHECK(bank.selected() == "none");
    CHECK(lines.size() == 1);
}

TEST_CASE("stretch bank: two primes per block, sample tempos per scene and track", "[stretch][bank]")
{
    StretcherBank bank;
    bank.prepare(44100.0, 64);
    bank.beginBlock({});
    CHECK(bank.tryPrime());
    CHECK(bank.tryPrime());
    CHECK_FALSE(bank.tryPrime());
    bank.beginBlock({});
    CHECK(bank.tryPrime());
    bank.setSampleTempo(3, 7, 98.5f);
    CHECK(bank.sampleTempo(3, 7) == 98.5f);
    CHECK(bank.sampleTempo(7, 3) == 0.0f);
    bank.setSampleTempo(3, 7, -1.0f);
    CHECK(bank.sampleTempo(3, 7) == 0.0f);
}

TEST_CASE("stretch bank: the governor sees last block's players", "[stretch][bank]")
{
    StretcherBank bank;
    bank.prepare(44100.0, 64);
    bank.beginBlock({1, 33, 0});
    CHECK(bank.decision().tier == 1);
    CHECK(bank.tierNow() == 1);
    for (int i = 0; i < 8; ++i)
        bank.countPlayer();
    bank.beginBlock({1, 33, 0});
    CHECK(bank.decision().score == 8 + 33 + 16);
    CHECK_FALSE(bank.holdNew()); // 697,000 <= 1,445,442-cycle deadline
    // With 86 active inserts (1,343,000 fixed cycles), 0 players fits; 8 counted players crosses the 1,445,442 limit.
    bank.beginBlock({1, 86, 0});
    CHECK_FALSE(bank.holdNew());
    for (int i = 0; i < 8; ++i)
        bank.countPlayer();
    bank.beginBlock({1, 86, 0});
    CHECK(bank.decision().score == 8 + 86 + 16);
    CHECK(bank.holdNew());
    CHECK(bank.holding());
    bank.beginBlock({});
    CHECK_FALSE(bank.holdNew());
    CHECK(bank.tierNow() == 0);
}

TEST_CASE("stretch bank: grain staggering moves the work, not the output", "[stretch][bank]")
{
    for (const char* backend : {"pvoc", "wsola"})
    {
        INFO("backend " << backend);
        StretcherBank bank;
        bank.select(backend);
        bank.prepare(44100.0, 64);
        const auto in = stretchtest::sine(100000, 523.25);
        auto* a = bank.lane(0);
        auto* b = bank.lane(5);
        for (auto* s : {a, b})
        {
            s->setRatios(1.3, 0.9);
            s->reset();
        }
        const auto oa = stretchtest::run(*a, in, in, 20000);
        const auto ob = stretchtest::run(*b, in, in, 20000);
        CHECK(oa.l == ob.l);
        CHECK(oa.r == ob.r);
        CHECK(oa.consumedAt != ob.consumedAt); // lane 5 pulls its grains' input earlier
    }
}

TEST_CASE("stretch bank: setExternalHold blocks new MasterTempo lane leases while active lanes keep playing",
          "[stretch][bank][governor]")
{
    StretcherBank bank;
    bank.select("wsola");
    bank.prepare(44100.0, 64);
    bank.beginBlock({});

    // Lease an active lane before engaging external hold.
    const int activeLane = bank.acquireLane();
    REQUIRE(activeLane >= 0);
    auto* stretcher = bank.lane(activeLane);
    REQUIRE(stretcher != nullptr);
    stretcher->setRatios(1.25, 1.0);
    stretcher->reset();

    const auto in = stretchtest::sine(120000, 440.0);
    const auto preHold = stretchtest::run(*stretcher, in, in, 8192);
    CHECK_FALSE(preHold.allocated);
    CHECK(stretchtest::finite(preHold.l));
    CHECK(stretchtest::rms(preHold.l, 4096, 8192) > 0.2);

    // Engaging external hold blocks any NEW lane admission, even across subsequent beginBlock() calls.
    bank.setExternalHold(true);
    CHECK(bank.holdNew());
    CHECK(bank.holding());
    CHECK(bank.acquireLane() == -1);

    bank.beginBlock({});
    CHECK(bank.holdNew());
    CHECK(bank.holding());
    CHECK(bank.acquireLane() == -1);

    // Existing leased lane remains leased and continues rendering without dropouts or glitches.
    CHECK((bank.leasedLanesMask() & (std::uint32_t{1} << activeLane)) != 0u);
    const auto duringHold = stretchtest::run(*stretcher, in, in, 8192);
    CHECK_FALSE(duringHold.allocated);
    CHECK(stretchtest::finite(duringHold.l));
    CHECK(stretchtest::finite(duringHold.r));
    CHECK(stretchtest::rms(duringHold.l, 2048, 8192) > 0.2);

    // Clearing external hold restores new lane admission.
    bank.setExternalHold(false);
    CHECK_FALSE(bank.holdNew());
    CHECK_FALSE(bank.holding());
    const int nextLane = bank.acquireLane();
    CHECK(nextLane >= 0);
    CHECK(nextLane != activeLane);

    bank.releaseLane(activeLane);
    bank.releaseLane(nextLane);
    CHECK(bank.leasedLanesMask() == 0u);
}
