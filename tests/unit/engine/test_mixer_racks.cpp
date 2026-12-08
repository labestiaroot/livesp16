// Mixer::processRacks(): Hooks::rackFx[16] chain execution, 0.0 ULPs bit-exact ForkJoin parity,
// Mute/Solo/GainLaw/OutAssign multi-rack isolation, NaN containment, and UiFeed::rackPeak/rackGrDb (MR-03.2, M-MR-02, M-MR-04).
#include "unit/engine/MixerTestUtil.h"

#include "base/rt/RealtimeContract.h"
#include "dsp/GainLaw.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mix/OutputRouterStage.h"
#include "engine/parallel/ForkJoin.h"
#include "fx/EffectRegistryOrder.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <thread>

using mixertest::kN;

namespace
{
struct RackGainFx final : engine::mix::BusInsert
{
    float gainL = 1.0f;
    float gainR = 1.0f;
    int calls = 0;
    RackGainFx() = default;
    RackGainFx(float gl, float gr) : gainL(gl), gainR(gr) {}
    void process(float* l, float* r) noexcept override
    {
        ++calls;
        for (int i = 0; i < kN; ++i)
        {
            l[i] *= gainL;
            r[i] *= gainR;
        }
    }
};

void configureRacks(engine::mix::Mixer& m, int block)
{
    for (int r = 0; r < engine::kRackBuses; ++r)
    {
        engine::mix::RackBusParams rp;
        rp.volume = static_cast<std::uint8_t>((80 + r * 3 + block * 5) % 128);
        rp.pan = static_cast<std::int8_t>(((r * 9 + block * 7) % 129) - 64);
        rp.send = static_cast<std::uint8_t>((r % 2 == 0) ? (30 + r * 5 + block) % 128 : 0);
        rp.mute = (r == 5 && (block % 4 < 2));
        rp.solo = (r == 2 && (block % 6 == 3));
        m.setRackBus(0, r, rp, (r * 3 + block) % kN);
    }
    for (int t = 0; t < engine::kTracks; ++t)
        m.setTrackRackBus(0, t, t % 8); // tracks 0..15 routed into racks 0..7
}

void fillRackRig(engine::BlockBuffers& b, mixertest::Noise& noise, std::uint16_t activeRacks)
{
    b.activeTracks = 0xFFFFu;
    b.activeRacksMask = activeRacks;
    for (int t = 0; t < engine::kTracks; ++t)
        for (int i = 0; i < kN; ++i)
        {
            b.track[static_cast<std::size_t>(t)].l[i] = noise.next(0.5f);
            b.track[static_cast<std::size_t>(t)].r[i] = noise.next(0.5f);
        }
    for (int r = 0; r < engine::kRackBuses; ++r)
        for (int i = 0; i < kN; ++i)
        {
            b.rackBus[static_cast<std::size_t>(r)].l[i] = noise.next(0.3f);
            b.rackBus[static_cast<std::size_t>(r)].r[i] = noise.next(0.3f);
        }
}
} // namespace

TEST_CASE("mixer.racks: Hooks::rackFx[16] execution and 0.0 ULP scalar vs ForkJoin parity",
          "[mixer][racks][forkjoin]")
{
    mixertest::Rig scalarRig, fjRig;
    scalarRig.m().prepare(44100.0, kN);
    fjRig.m().prepare(44100.0, kN);

    std::array<RackGainFx, engine::kRackBuses> scalarFx;
    std::array<RackGainFx, engine::kRackBuses> fjFx;
    for (int r = 0; r < engine::kRackBuses; ++r)
    {
        const float gl = 0.5f + 0.02f * static_cast<float>(r);
        const float gr = 0.4f + 0.03f * static_cast<float>(r);
        scalarFx[static_cast<std::size_t>(r)] = RackGainFx {gl, gr};
        fjFx[static_cast<std::size_t>(r)] = RackGainFx {gl, gr};
        if (r % 2 == 0 || r == 15)
        {
            scalarRig.hooks.rackFx[static_cast<std::size_t>(r)] = &scalarFx[static_cast<std::size_t>(r)];
            fjRig.hooks.rackFx[static_cast<std::size_t>(r)] = &fjFx[static_cast<std::size_t>(r)];
        }
    }

    engine::parallel::ForkJoin fj;
    std::thread worker([&] { fj.workerLoop(); });

    mixertest::Noise na, nb;
    for (int block = 0; block < 32; ++block)
    {
        configureRacks(scalarRig.m(), block);
        configureRacks(fjRig.m(), block);

        const std::uint16_t activeMask = (block % 3 == 0) ? 0x0FFFu : 0xA55Au;
        fillRackRig(*scalarRig.b, na, activeMask);
        fillRackRig(*fjRig.b, nb, activeMask);

        scalarRig.m().processTracks(*scalarRig.b, scalarRig.hooks);
        scalarRig.m().processRacks(*scalarRig.b, scalarRig.hooks, nullptr);
        scalarRig.m().processSend(*scalarRig.b, scalarRig.hooks);
        scalarRig.m().processMaster(*scalarRig.b, scalarRig.hooks);

        fjRig.m().processTracks(*fjRig.b, fjRig.hooks);
        fjRig.m().processRacks(*fjRig.b, fjRig.hooks, &fj);
        fjRig.m().processSend(*fjRig.b, fjRig.hooks);
        fjRig.m().processMaster(*fjRig.b, fjRig.hooks);

        INFO("block " << block);
        REQUIRE(std::memcmp(&scalarRig.b->mainBus, &fjRig.b->mainBus, sizeof(scalarRig.b->mainBus)) == 0);
        REQUIRE(std::memcmp(&scalarRig.b->sendBus, &fjRig.b->sendBus, sizeof(scalarRig.b->sendBus)) == 0);
        REQUIRE(std::memcmp(&scalarRig.b->master, &fjRig.b->master, sizeof(scalarRig.b->master)) == 0);
        REQUIRE(std::memcmp(scalarRig.b->rackBus.data(), fjRig.b->rackBus.data(), sizeof(scalarRig.b->rackBus)) == 0);
        REQUIRE(scalarRig.m().audibleRackMask() == fjRig.m().audibleRackMask());
        REQUIRE(scalarRig.m().rackOutputMask() == fjRig.m().rackOutputMask());
        REQUIRE(std::memcmp(&scalarRig.m().meters(), &fjRig.m().meters(), sizeof(scalarRig.m().meters())) == 0);
    }

    fj.stop();
    worker.join();
    CHECK(fj.forks() > 0);
    CHECK(scalarFx[15].calls == 32);
    CHECK(fjFx[15].calls == 32);
    CHECK(scalarFx[1].calls == 0);
    CHECK(fjFx[1].calls == 0);
}

TEST_CASE("mixer.racks.multirack_mute_solo_nan_gain_outassign: 1 KB StageAScratch, M-MR-02 Mute/Solo, NaN isolation & OutAssign",
          "[mixer][racks][multirack][MR-03.2][M-MR-02]")
{
    STATIC_REQUIRE(sizeof(engine::StageAScratch) <= 1024);

    auto maxAbs = [](const engine::StereoBlock& blk) {
        float m = 0.0f;
        for (int i = 0; i < kN; ++i)
        {
            m = std::max(m, std::fabs(blk.l[i]));
            m = std::max(m, std::fabs(blk.r[i]));
        }
        return m;
    };

    mixertest::Rig rig;
    rig.m().prepare(44100.0, kN);

    // 1. M-MR-02 killer: Rack 3 carrying active signal, Rack 3 muted -> mainBus & sendBus == 0.0f after settle.
    engine::mix::RackBusParams mutedR3 {};
    mutedR3.volume = 100;
    mutedR3.send = 100;
    mutedR3.mute = true;
    rig.m().setRackBus(0, 3, mutedR3, 0);
    for (int blk = 0; blk < 6; ++blk)
    {
        rig.b->mainBus.clear();
        rig.b->sendBus.clear();
        rig.b->activeRacksMask = static_cast<std::uint16_t>(1u << 3);
        for (int i = 0; i < kN; ++i)
            rig.b->rackBus[3].l[i] = rig.b->rackBus[3].r[i] = 0.4f;
        rig.m().processRacks(*rig.b, rig.hooks, nullptr);
        rig.m().processSend(*rig.b, rig.hooks);
    }
    CHECK((rig.m().audibleRackMask() & (1u << 3)) == 0u);
    CHECK(maxAbs(rig.b->mainBus) == 0.0f);
    CHECK(maxAbs(rig.b->sendBus) == 0.0f);

    // 2. Cross-Rack Solo on Rack 7 with GainLaw 127 (+6 dB), Rack 3 unmuted but non-soloed -> only Rack 7 passes.
    mutedR3.mute = false;
    engine::mix::RackBusParams soloR7 {};
    soloR7.volume = 127;
    soloR7.solo = true;
    rig.m().setRackBus(0, 3, mutedR3, 0);
    rig.m().setRackBus(0, 7, soloR7, 0);
    for (int blk = 0; blk < 6; ++blk)
    {
        rig.b->mainBus.clear();
        rig.b->sendBus.clear();
        rig.b->activeRacksMask = static_cast<std::uint16_t>((1u << 3) | (1u << 7));
        for (int i = 0; i < kN; ++i)
        {
            rig.b->rackBus[3].l[i] = rig.b->rackBus[3].r[i] = 0.5f;
            rig.b->rackBus[7].l[i] = rig.b->rackBus[7].r[i] = 0.25f;
        }
        rig.m().processRacks(*rig.b, rig.hooks, nullptr);
    }
    CHECK(rig.m().audibleRackMask() == (1u << 7));
    CHECK(rig.b->mainBus.l[kN - 1] == Catch::Approx(0.25f * static_cast<float>(dsp::GainLaw::gainExact(127))).margin(1e-4f));

    // 3. NaN / +Inf injected into unmuted active Rack 3 never contaminates mainBus.
    soloR7.solo = false;
    rig.m().setRackBus(0, 7, soloR7, 0);
    rig.b->mainBus.clear();
    rig.b->sendBus.clear();
    rig.b->activeRacksMask = static_cast<std::uint16_t>((1u << 3) | (1u << 7));
    for (int i = 0; i < kN; ++i)
    {
        rig.b->rackBus[3].l[i] = (i % 2 == 0) ? std::numeric_limits<float>::quiet_NaN()
                                              : std::numeric_limits<float>::infinity();
        rig.b->rackBus[3].r[i] = -std::numeric_limits<float>::infinity();
        rig.b->rackBus[7].l[i] = rig.b->rackBus[7].r[i] = 0.20f;
    }
    rig.m().processRacks(*rig.b, rig.hooks, nullptr);
    for (int i = 0; i < kN; ++i)
    {
        CHECK(std::isfinite(rig.b->mainBus.l[i]));
        CHECK(std::isfinite(rig.b->mainBus.r[i]));
    }
    CHECK(rig.b->mainBus.l[kN - 1] > 0.1f);

    // 4. Multi-rack OutputRouterStage OutAssign routes Rack 2 & Rack 7 to distinct physical output ports.
    engine::mix::OutputRouterStage router;
    router.prepare(44100.0);
    engine::AudioTopology topo {};
    topo.outputs = static_cast<std::uint8_t>((1u << static_cast<int>(engine::OutPort::Main)) |
                                              (1u << static_cast<int>(engine::OutPort::Out34)) |
                                              (1u << static_cast<int>(engine::OutPort::Out56)));
    router.setTopology(topo);
    REQUIRE(router.set(engine::mix::RoutingParam::AssignMode, base::Scope::ofScene(base::SceneIndex {0}), 0.0f));
    engine::mix::RackBusParams rack2Out {};
    rack2Out.volume = 100;
    rack2Out.outAssign = 2; // OUT 3-4
    engine::mix::RackBusParams rack7Out {};
    rack7Out.volume = 100;
    rack7Out.outAssign = 3; // OUT 5-6
    rig.m().setRackBus(0, 2, rack2Out, 0);
    rig.m().setRackBus(0, 7, rack7Out, 0);

    for (int blk = 0; blk < 4; ++blk)
    {
        rig.b->mainBus.clear();
        rig.b->sendBus.clear();
        rig.b->master.clear();
        rig.b->activeRacksMask = static_cast<std::uint16_t>((1u << 2) | (1u << 7));
        for (int i = 0; i < kN; ++i)
        {
            rig.b->rackBus[2].l[i] = rig.b->rackBus[2].r[i] = 0.30f;
            rig.b->rackBus[7].l[i] = rig.b->rackBus[7].r[i] = 0.45f;
        }
        rig.m().processRacks(*rig.b, rig.hooks, nullptr);
        rig.m().processMaster(*rig.b, rig.hooks);
    }
    router.process(*rig.b, rig.m());
    router.output(*rig.b);
    const float* out34 = rig.b->port[2 * static_cast<int>(engine::OutPort::Out34)];
    const float* out56 = rig.b->port[2 * static_cast<int>(engine::OutPort::Out56)];
    REQUIRE(out34 != nullptr);
    REQUIRE(out56 != nullptr);
    CHECK(out34[kN - 1] > 0.1f);
    CHECK(out56[kN - 1] > 0.1f);
}

TEST_CASE("mixer.racks.uifeed_and_engine_forkjoin_0ulp: UiFeed::rackPeak[16][2], rackGrDb[16] & 0.0 ULP multi-rack ForkJoin",
          "[mixer][racks][forkjoin][uifeed][MR-03.2][M-MR-04]")
{
    auto buildMultiRackEngine = [](engine::parallel::ForkJoin* fj) {
        auto e = std::make_unique<engine::Engine>();
        engine::EngineConfig cfg {};
        e->prepare(cfg);
        if (fj != nullptr)
            e->setForkJoin(fj);

        const int compType = fx::typeIndexOf(e->fx().types(fx::SlotKind::Insert), "studioComp");
        REQUIRE(compType >= 0);

        model::Project proj {};
        // Rack 0 Thru (Line In), Rack 5 Thru (Line In) + studioComp on Rack 5 FX unit 0, Rack 11 Thru (Line In).
        for (int r : {0, 5, 11})
        {
            auto& tr = proj.scenes[static_cast<std::size_t>(r)].tracks[0];
            tr.type = model::TrackType::Thru;
            tr.inputSource = model::input::kCodeLine;
        }

        for (int s : {0, 5, 11})
        {
            const auto im = engine::scene::buildSceneImage(proj, s, e->fx());
            base::rt::ScopedRealtimeThread rt;
            e->installScene(*im);
        }
        const int r5Slot = engine::fxbank::rackSlot(5, 0);
        e->setFxType(5, r5Slot, compType);
        e->setFxKnob(5, r5Slot, compType, 0, 0.70f); // moderate threshold so peak stays > 0.1f while GR > 0 dB
        e->setFxKnob(5, r5Slot, compType, 1, 0.50f);
        e->setFxKnob(5, r5Slot, compType, 2, 0.0f);
        e->setFxKnob(5, r5Slot, compType, 4, 0.25f); // makeup
        e->setFxKnob(5, r5Slot, compType, 5, 1.0f);
        return e;
    };

    engine::parallel::ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();

    auto eScalar = buildMultiRackEngine(nullptr);
    auto eParallel = buildMultiRackEngine(&fj);

    std::array<float, kN> inL {}, inR {};
    inL.fill(0.75f);
    inR.fill(0.75f);
    std::array<const float*, 2> inPtrs {inL.data(), inR.data()};
    std::array<std::array<float, kN>, engine::Engine::kOutputs> outS {}, outP {};
    std::array<float*, engine::Engine::kOutputs> ptrS {}, ptrP {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
    {
        ptrS[static_cast<std::size_t>(c)] = outS[static_cast<std::size_t>(c)].data();
        ptrP[static_cast<std::size_t>(c)] = outP[static_cast<std::size_t>(c)].data();
    }

    for (int blk = 0; blk < 12; ++blk)
    {
        engine::AudioIO ioS {inPtrs.data(), 2, ptrS.data(), engine::Engine::kOutputs, kN};
        engine::AudioIO ioP {inPtrs.data(), 2, ptrP.data(), engine::Engine::kOutputs, kN};
        base::rt::ScopedRealtimeThread rt;
        eScalar->process(ioS);
        eParallel->process(ioP);
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
        {
            REQUIRE(std::memcmp(outS[static_cast<std::size_t>(c)].data(),
                                outP[static_cast<std::size_t>(c)].data(), kN * sizeof(float)) == 0);
        }
    }

    const auto feed = eParallel->uiFeed();
    // Kills M-MR-04: real Rack VU peaks & GR telemetry published for active Racks 0, 5, 11.
    CHECK(feed.rackPeak[0][0] > 0.1f);
    CHECK(feed.rackPeak[5][0] > 0.1f);
    CHECK(feed.rackPeak[11][0] > 0.1f);
    CHECK(feed.rackPeak[1][0] == 0.0f);
    CHECK(feed.rackGrDb[5] > 0.0f);

    // Mute Rack 5 and settle: rackPeak[5] drops to exact 0.0f while Racks 0 and 11 stay active.
    engine::bridge::EngineBridge bridgeP(*eParallel);
    engine::mix::RackBusParams mute5 {};
    mute5.mute = true;
    REQUIRE(bridgeP.setRackBus(0, 5, mute5));
    for (int blk = 0; blk < 8; ++blk)
    {
        engine::AudioIO ioP {inPtrs.data(), 2, ptrP.data(), engine::Engine::kOutputs, kN};
        base::rt::ScopedRealtimeThread rt;
        eParallel->process(ioP);
    }
    const auto mutedFeed = eParallel->uiFeed();
    CHECK(mutedFeed.rackPeak[5][0] == 0.0f);
    CHECK(mutedFeed.rackPeak[5][1] == 0.0f);
    CHECK(mutedFeed.rackPeak[0][0] > 0.1f);
    CHECK(mutedFeed.rackPeak[11][0] > 0.1f);

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
    fj.stop();
    helper.join();
}

TEST_CASE("mixer.racks.bug05: processRacks skips ForkJoin wakeup when < 2 active racks have Rack FX hooks",
          "[mixer][racks][forkjoin][bug-05]")
{
    mixertest::Rig scalarRig, fjRig;
    scalarRig.m().prepare(44100.0, kN);
    fjRig.m().prepare(44100.0, kN);

    RackGainFx sFx2 {0.6f, 0.7f}, sFx5 {0.8f, 0.5f}, sFx10 {0.4f, 0.9f};
    RackGainFx fFx2 {0.6f, 0.7f}, fFx5 {0.8f, 0.5f}, fFx10 {0.4f, 0.9f};

    engine::parallel::ForkJoin fj;
    std::thread worker([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();

    mixertest::Noise na, nb;

    // 1. 0 Rack FX hooks across 16 active racks -> skips worker wakeup (forks() unchanged).
    const auto forks0 = fj.forks();
    for (int b = 0; b < 4; ++b)
    {
        fillRackRig(*scalarRig.b, na, 0xFFFFu);
        fillRackRig(*fjRig.b, nb, 0xFFFFu);
        scalarRig.m().processRacks(*scalarRig.b, scalarRig.hooks, nullptr);
        fjRig.m().processRacks(*fjRig.b, fjRig.hooks, &fj);
        REQUIRE(std::memcmp(&scalarRig.b->mainBus, &fjRig.b->mainBus, sizeof(scalarRig.b->mainBus)) == 0);
    }
    CHECK(fj.forks() == forks0);

    // 2. 1 Rack FX hook (Rack 2 only) across 8 active racks -> still skips worker wakeup!
    scalarRig.hooks.rackFx[2] = &sFx2;
    fjRig.hooks.rackFx[2] = &fFx2;
    const std::uint16_t oneFxActive = 0x00FFu; // Racks 0..7 active
    const auto forks1 = fj.forks();
    for (int b = 0; b < 4; ++b)
    {
        fillRackRig(*scalarRig.b, na, oneFxActive);
        fillRackRig(*fjRig.b, nb, oneFxActive);
        scalarRig.m().processRacks(*scalarRig.b, scalarRig.hooks, nullptr);
        fjRig.m().processRacks(*fjRig.b, fjRig.hooks, &fj);
        REQUIRE(std::memcmp(&scalarRig.b->mainBus, &fjRig.b->mainBus, sizeof(scalarRig.b->mainBus)) == 0);
    }
    CHECK(fj.forks() == forks1);
    CHECK(fFx2.calls == 4);
    CHECK(fFx10.calls == 0);

    // 3. >= 2 Rack FX hooks (Rack 2 active + Rack 10 tail-draining via fxHookMask, and Rack 5 active) -> wakes ForkJoin!
    scalarRig.hooks.rackFx[10] = &sFx10;
    fjRig.hooks.rackFx[10] = &fFx10;
    const auto forksTail = fj.forks();
    for (int b = 0; b < 4; ++b)
    {
        fillRackRig(*scalarRig.b, na, oneFxActive);
        fillRackRig(*fjRig.b, nb, oneFxActive);
        scalarRig.m().processRacks(*scalarRig.b, scalarRig.hooks, nullptr);
        fjRig.m().processRacks(*fjRig.b, fjRig.hooks, &fj);
        REQUIRE(std::memcmp(&scalarRig.b->mainBus, &fjRig.b->mainBus, sizeof(scalarRig.b->mainBus)) == 0);
    }
    CHECK(fj.forks() > forksTail);
    CHECK(fFx10.calls == 4);

    scalarRig.hooks.rackFx[5] = &sFx5;
    fjRig.hooks.rackFx[5] = &fFx5;
    const auto forks2 = fj.forks();
    for (int b = 0; b < 4; ++b)
    {
        fillRackRig(*scalarRig.b, na, oneFxActive);
        fillRackRig(*fjRig.b, nb, oneFxActive);
        scalarRig.m().processRacks(*scalarRig.b, scalarRig.hooks, nullptr);
        fjRig.m().processRacks(*fjRig.b, fjRig.hooks, &fj);
        REQUIRE(std::memcmp(&scalarRig.b->mainBus, &fjRig.b->mainBus, sizeof(scalarRig.b->mainBus)) == 0);
    }
    CHECK(fj.forks() > forks2);
    CHECK(fFx5.calls == 4);

    fj.stop();
    worker.join();
}

TEST_CASE("engine.multirack.bug03: concurrent Track Insert FX + Rack FX across 6 racks under ForkJoin + pendingChainRelease",
          "[engine][fx][multirack][forkjoin][bug-03]")
{
    constexpr std::array<int, 6> kActiveRacks {0, 1, 2, 3, 4, 5};
    auto buildStressEngine = [&](engine::parallel::ForkJoin* fj) {
        auto e = std::make_unique<engine::Engine>();
        e->prepare(engine::EngineConfig {});
        if (fj != nullptr)
            e->setForkJoin(fj);

        const int delayType = fx::typeIndexOf(e->fx().types(fx::SlotKind::Insert), "delay");
        const int compType = fx::typeIndexOf(e->fx().types(fx::SlotKind::Insert), "studioComp");
        const int distType = fx::typeIndexOf(e->fx().types(fx::SlotKind::Insert), "distortion");
        const int filterType = fx::typeIndexOf(e->fx().types(fx::SlotKind::Insert), "filter");
        REQUIRE(delayType >= 0);
        REQUIRE(compType >= 0);
        REQUIRE(distType >= 0);
        REQUIRE(filterType >= 0);

        model::Project proj {};
        for (int r : kActiveRacks)
        {
            for (int t = 0; t < 2; ++t)
            {
                auto& tr = proj.scenes[static_cast<std::size_t>(r)].tracks[static_cast<std::size_t>(t)];
                tr.type = model::TrackType::Thru;
                tr.inputSource = model::input::kCodeLine;
            }
            const auto im = engine::scene::buildSceneImage(proj, r, e->fx());
            base::rt::ScopedRealtimeThread rt;
            e->installScene(*im);
        }

        for (int r : kActiveRacks)
        {
            // Concurrent Track Insert FX on Tracks 0 and 1
            REQUIRE(e->fx().setTrackType(r, 0, 0, delayType));
            REQUIRE(e->fx().setTrackKnob(r, 0, 0, delayType, 0, 0.20f));
            REQUIRE(e->fx().setTrackKnob(r, 0, 0, delayType, 1, 0.25f));
            REQUIRE(e->fx().setTrackKnob(r, 0, 0, delayType, 5, 0.70f));

            REQUIRE(e->fx().setTrackType(r, 1, 0, distType));
            REQUIRE(e->fx().setTrackKnob(r, 1, 0, distType, 0, 0.65f));
            REQUIRE(e->fx().setTrackKnob(r, 1, 0, distType, 5, 0.80f));

            // Concurrent Rack FX on each rack
            const int rackSlot0 = engine::fxbank::rackSlot(r, 0);
            const int rackFxType = (r % 2 == 0) ? compType : filterType;
            e->setFxType(r, rackSlot0, rackFxType);
            e->setFxKnob(r, rackSlot0, rackFxType, 5, 1.0f);
        }
        return e;
    };

    engine::parallel::ForkJoin fj;
    std::thread worker([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();

    auto eScalar = buildStressEngine(nullptr);
    auto eParallel = buildStressEngine(&fj);

    std::array<float, kN> inL {}, inR {};
    std::array<const float*, 2> inPtrs {inL.data(), inR.data()};
    std::array<std::array<float, kN>, engine::Engine::kOutputs> outS {}, outP {};
    std::array<float*, engine::Engine::kOutputs> ptrS {}, ptrP {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
    {
        ptrS[static_cast<std::size_t>(c)] = outS[static_cast<std::size_t>(c)].data();
        ptrP[static_cast<std::size_t>(c)] = outP[static_cast<std::size_t>(c)].data();
    }

    auto stepCompare = [&](float amp) {
        for (int i = 0; i < kN; ++i)
        {
            inL[static_cast<std::size_t>(i)] = amp * std::sin(0.07f * static_cast<float>(i + 1));
            inR[static_cast<std::size_t>(i)] = amp * std::cos(0.05f * static_cast<float>(i + 1));
        }
        engine::AudioIO ioS {inPtrs.data(), 2, ptrS.data(), engine::Engine::kOutputs, kN};
        engine::AudioIO ioP {inPtrs.data(), 2, ptrP.data(), engine::Engine::kOutputs, kN};
        base::rt::ScopedRealtimeThread rt;
        eScalar->process(ioS);
        eParallel->process(ioP);
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
        {
            for (int i = 0; i < kN; ++i)
                REQUIRE(std::isfinite(outP[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)]));
            REQUIRE(std::memcmp(outS[static_cast<std::size_t>(c)].data(),
                                outP[static_cast<std::size_t>(c)].data(), kN * sizeof(float)) == 0);
        }
    };

    // Active multi-rack processing across 6 racks (Track Insert FX + Rack FX concurrently under ForkJoin).
    for (int blk = 0; blk < 24; ++blk)
        stepCompare(0.45f);

    CHECK(fj.forks() > 0);
    for (int r : kActiveRacks)
    {
        CHECK_FALSE(eParallel->fx().rackTracksIdle(r));
        CHECK_FALSE(eParallel->fx().rackIdle(r));
    }

    // Turn off Track Insert FX & Rack FX while active (triggers tail fadeout + pendingChainRelease under ForkJoin).
    for (auto* e : {eScalar.get(), eParallel.get()})
    {
        for (int r : kActiveRacks)
        {
            e->fx().setTrackType(r, 0, 0, -1);
            e->fx().setTrackType(r, 1, 0, -1);
            e->setFxType(r, engine::fxbank::rackSlot(r, 0), -1);
        }
    }

    for (int blk = 0; blk < 128; ++blk)
        stepCompare(0.0f);

    CHECK(eParallel->fx().sparseActiveSlotsMask() == eScalar->fx().sparseActiveSlotsMask());
    CHECK(eParallel->fx().allocatedChainCount() == eScalar->fx().allocatedChainCount());
    for (int r : kActiveRacks)
    {
        CHECK(eParallel->fx().rackTracksIdle(r));
        CHECK(eParallel->fx().rackIdle(r));
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
    fj.stop();
    worker.join();
}
