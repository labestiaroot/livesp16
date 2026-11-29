// The mixer's step 9 in three parts (beginTracks / stripTrack / endTracks, plan §7.3): any track order and two
// threads give the bit-identical buses, post-fader blocks, meters and ramp states of processTracks.
#include "unit/engine/MixerTestUtil.h"

#include <catch_amalgamated.hpp>

#include <cstring>
#include <thread>

using mixertest::kN;
using mixertest::strip;

namespace
{
// Two identically configured mixers, ramps running (volume / pan / send moves mid-run), some tracks muted.
void configure(engine::mix::Mixer& m, int block)
{
    for (int t = 0; t < engine::kTracks; ++t)
    {
        const int vol = (t * 7 + block * 13) % 128;
        const int pan = ((t * 11 + block * 5) % 129) - 64;
        const int send = t % 3 == 0 ? (t * 5 + block) % 128 : 0;
        m.setStrip(0, t, strip(vol, pan, send, t == 5 && block % 4 < 2), (t * 3 + block) % kN);
    }
}

void fill(engine::BlockBuffers& b, mixertest::Noise& n)
{
    b.activeTracks = 0xBEEFu;
    for (auto& blk : b.track)
        for (int i = 0; i < kN; ++i)
        {
            blk.l[i] = n.next(0.8f);
            blk.r[i] = n.next(0.8f);
        }
}

bool same(const void* a, const void* b, std::size_t n) { return std::memcmp(a, b, n) == 0; }
} // namespace

TEST_CASE("mixer.split: any track order and two threads equal processTracks bit for bit", "[mixer][forkjoin]")
{
    mixertest::Rig ref, par;
    ref.m().prepare(44100.0, kN);
    par.m().prepare(44100.0, kN);
    mixertest::Noise na, nb;
    for (int block = 0; block < 64; ++block)
    {
        configure(ref.m(), block);
        configure(par.m(), block);
        fill(*ref.b, na);
        fill(*par.b, nb);
        ref.m().processTracks(*ref.b, ref.hooks);

        par.m().beginTracks(*par.b);
        if (block % 2 == 0)
        {
            for (int t = engine::kTracks - 1; t >= 0; --t) // reversed order
                par.m().stripTrack(t, *par.b, par.hooks);
        }
        else
        {
            std::thread other([&] {
                for (int t = engine::kTracks / 2; t < engine::kTracks; ++t)
                    par.m().stripTrack(t, *par.b, par.hooks);
            });
            for (int t = 0; t < engine::kTracks / 2; ++t)
                par.m().stripTrack(t, *par.b, par.hooks);
            other.join();
        }
        par.m().endTracks(*par.b);

        INFO("block " << block);
        REQUIRE(same(&ref.b->mainBus, &par.b->mainBus, sizeof ref.b->mainBus));
        REQUIRE(ref.m().sendBusUsed() == par.m().sendBusUsed());
        if (ref.m().sendBusUsed())
            REQUIRE(same(&ref.b->sendBus, &par.b->sendBus, sizeof ref.b->sendBus));
        REQUIRE(same(ref.b->track.data(), par.b->track.data(), sizeof ref.b->track));
        REQUIRE(same(&ref.m().meters(), &par.m().meters(), sizeof ref.m().meters()));
        REQUIRE(ref.m().stripOutputMask() == par.m().stripOutputMask());
    }
}
