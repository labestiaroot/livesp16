// Mixer::processRacks(): Hooks::rackFx[16] chain execution and 0.0 ULPs bit-exact parity between scalar and ForkJoin.
#include "unit/engine/MixerTestUtil.h"

#include "engine/parallel/ForkJoin.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstring>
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
