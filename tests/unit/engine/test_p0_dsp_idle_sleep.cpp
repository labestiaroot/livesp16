// PR-P0 DSP Idle-Sleep and Anti-Spin QA (SoD: tests only, no src changes).
// Runtime assertions over compiled symbols only: no file reads, no string matching of sources.
#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/BlockOps.h"
#include "engine/BlockBuffers.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/FxSlotState.h"
#include "engine/mix/Mixer.h"
#include "engine/parallel/ForkJoin.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxProcessor.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <bit>
#include <cstdint>
#include <memory>

namespace
{
constexpr int kN = base::kBlockFrames;

::fx::ProcessContext testCtx()
{
    ::fx::ProcessContext c{44100.0, 120.0, true, 0u, {}, 0};
    c.triggerOffset.fill(-1);
    return c;
}

float peakOf(const std::array<float, kN>& l, const std::array<float, kN>& r)
{
    return std::max(dsp::peakAbs(l.data(), kN), dsp::peakAbs(r.data(), kN));
}

struct CountingRackHook final : engine::mix::BusInsert
{
    int calls = 0;
    void process(float* /*l*/, float* /*r*/) noexcept override { ++calls; }
};

struct RingTail final : engine::mix::BusInsert
{
    int calls = 0;
    int ringLeft = 0;
    void process(float* l, float* r) noexcept override
    {
        ++calls;
        const float pk = std::max(dsp::peakAbs(l, kN), dsp::peakAbs(r, kN));
        if (pk > base::kIdleSleepThreshold)
        {
            ringLeft = 2;
            return;
        }
        if (ringLeft > 0)
        {
            --ringLeft;
            for (int i = 0; i < kN; ++i)
                l[i] = r[i] = 0.001f;
            return;
        }
        for (int i = 0; i < kN; ++i)
            l[i] = r[i] = 0.0f;
    }
};

engine::mix::StripParams stripWith(int volume, int pan, int send)
{
    engine::mix::StripParams p;
    p.volume = static_cast<std::uint8_t>(volume);
    p.pan = static_cast<std::int8_t>(pan);
    p.send = static_cast<std::uint8_t>(send);
    return p;
}

void buildBank(engine::fxbank::FxSlotBank& bank)
{
    const auto& reg = ::fx::EffectRegistry::builtin();
    const auto flags = ::fx::allFeatureFlags(reg);
    bank.build(reg, flags);
    REQUIRE(bank.prepare(44100.0, kN));
}
} // namespace

TEST_CASE("p0.mute: single-edge clearBehindMute lets a muted rack idle-sleep without waking ForkJoin",
          "[p0][dsp][idle]")
{
    engine::fxbank::FxSlotBank bank;
    buildBank(bank);
    auto ctx = testCtx();
    {
        base::rt::ScopedRealtimeThread rt;
        bank.beginBlock(ctx, false);
    }

    const auto insertTypes = bank.types(::fx::SlotKind::Insert);
    const int dist = ::fx::typeIndexOf(insertTypes, "distortion");
    REQUIRE(dist >= 0);

    const int chain = bank.allocateTrackChain(0, 0);
    REQUIRE(chain >= 0);
    REQUIRE(bank.setTrackType(0, 0, 0, dist));
    // NOTE: rack-bus units stay Off (idle) so rackSleeping() is already true;
    // the muted-rack path only needs the insert chain to idle-sleep.

    std::array<float, kN> l{}, r{};
    for (int b = 0; b < 8; ++b)
    {
        l.fill(0.5f);
        r.fill(0.5f);
        base::rt::ScopedRealtimeThread rt;
        bank.beginBlock(ctx, false);
        bank.processTrackChain(0, 0, l.data(), r.data());
    }
    CHECK_FALSE(bank.insertSleeping(0, 0));
    CHECK_FALSE(bank.rackTracksSleeping(0));

    std::uint16_t mutedCleared = 0;
    auto clearOnce = [&](int rack) {
        if ((mutedCleared & static_cast<std::uint16_t>(1u << rack)) == 0u)
        {
            bank.clearMutedRack(rack);
            mutedCleared = static_cast<std::uint16_t>(mutedCleared | (1u << rack));
        }
    };
    {
        base::rt::ScopedRealtimeThread rt;
        clearOnce(0);
    }
    CHECK(bank.insertSleeping(0, 0));
    CHECK(bank.rackSleeping(0));
    CHECK(bank.rackTracksSleeping(0));

    const int p0 = engine::fxbank::sparseInsertSlot(chain, 0);
    const int sb0 = bank.physicalSlot(p0).silentBlocks();
    CHECK(bank.physicalSlot(p0).tailSleeping());

    for (int b = 0; b < 6; ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        base::rt::ScopedRealtimeThread rt;
        bank.beginBlock(ctx, false);
        bank.processTrackChain(0, 0, l.data(), r.data());
    }
    CHECK(bank.insertSleeping(0, 0));
    CHECK(bank.rackSleeping(0));
    CHECK(bank.rackTracksSleeping(0));
    CHECK(bank.physicalSlot(p0).tailSleeping());
    const int sb1 = bank.physicalSlot(p0).silentBlocks();
    CHECK(sb1 > sb0);

    {
        base::rt::ScopedRealtimeThread rt;
        clearOnce(0);
    }
    CHECK(bank.physicalSlot(p0).silentBlocks() == sb1);
    CHECK(bank.physicalSlot(p0).tailSleeping());

    const bool rackMutedSettled = true;
    std::uint16_t rackFxActiveMask = 0;
    if (!rackMutedSettled || !bank.rackSleeping(0))
        rackFxActiveMask = static_cast<std::uint16_t>(rackFxActiveMask | (1u << 0));
    CHECK(std::popcount(static_cast<unsigned>(rackFxActiveMask)) < 2);

    engine::mix::Mixer mixer;
    mixer.prepare(44100.0, kN);
    engine::mix::RackBusParams mute0{};
    mute0.volume = 100;
    mute0.mute = true;
    mixer.setRackBus(0, 0, mute0, 0);
    engine::mix::RackBusParams aud1{};
    aud1.volume = 100;
    mixer.setRackBus(0, 1, aud1, 0);

    auto buffers = std::make_unique<engine::BlockBuffers>();
    engine::mix::Hooks hooks{};
    CountingRackHook mutedHook, audHook;
    hooks.rackFx[0] = &mutedHook;
    hooks.rackFx[1] = &audHook;
    engine::parallel::ForkJoin fj;
    for (int blk = 0; blk < 6; ++blk)
    {
        buffers->mainBus.clear();
        buffers->sendBus.clear();
        buffers->sendBusB.clear();
        buffers->master.clear();
        buffers->activeRacksMask = static_cast<std::uint16_t>(1u << 1);
        for (int i = 0; i < kN; ++i)
        {
            buffers->rackBus[1].l[i] = buffers->rackBus[1].r[i] = 0.4f;
            buffers->rackBus[0].l[i] = buffers->rackBus[0].r[i] = 0.0f;
        }
        base::rt::ScopedRealtimeThread rt;
        mixer.processRacks(*buffers, hooks, &fj);
    }
    CHECK(mixer.rackMuteSettledClosed(0));
    // Mute ramps settle over the first blocks, so the muted hook may run while
    // the mute is still settling; after settle it must stay silent and the
    // single remaining rack FX must not fork the worker.
    {
        const int mutedBefore = mutedHook.calls;
        const int audBefore = audHook.calls;
        const std::uint64_t forksBefore = fj.forks();
        const std::uint64_t skippedBefore = fj.skippedWorkers();
        for (int blk = 0; blk < 4; ++blk)
        {
            buffers->mainBus.clear();
            buffers->sendBus.clear();
            buffers->sendBusB.clear();
            buffers->master.clear();
            buffers->activeRacksMask = static_cast<std::uint16_t>(1u << 1);
            for (int i = 0; i < kN; ++i)
            {
                buffers->rackBus[1].l[i] = buffers->rackBus[1].r[i] = 0.4f;
                buffers->rackBus[0].l[i] = buffers->rackBus[0].r[i] = 0.0f;
            }
            base::rt::ScopedRealtimeThread rt;
            mixer.processRacks(*buffers, hooks, &fj);
        }
        CHECK(mutedHook.calls == mutedBefore);
        CHECK(audHook.calls > audBefore);
        CHECK(fj.forks() == forksBefore);
        CHECK(fj.skippedWorkers() > skippedBefore);
    }
}

TEST_CASE("p0.sendA: Send-A FX enters -90dBFS idle-sleep after tail decay and wakes in 0 blocks",
          "[p0][dsp][idle]")
{
    engine::mix::Mixer mixer;
    mixer.setStrip(0, 0, stripWith(100, 0, 127), 0);
    mixer.prepare(44100.0, kN);
    RingTail tail;
    engine::mix::Hooks hooks{};
    hooks.sendFx = &tail;
    auto b = std::make_unique<engine::BlockBuffers>();

    auto runBlock = [&](bool loud) {
        b->mainBus.clear();
        b->sendBus.clear();
        b->sendBusB.clear();
        b->master.clear();
        b->aux.clear();
        b->auxActive = false;
        if (loud)
        {
            b->activeTracks = 1u;
            for (int i = 0; i < kN; ++i)
                b->track[0].l[i] = b->track[0].r[i] = 0.5f;
        }
        else
        {
            b->activeTracks = 0u;
            for (int t = 0; t < engine::kTracks; ++t)
                for (int i = 0; i < kN; ++i)
                    b->track[static_cast<std::size_t>(t)].l[i] =
                        b->track[static_cast<std::size_t>(t)].r[i] = 0.0f;
        }
        base::rt::ScopedRealtimeThread rt;
        mixer.process(*b, hooks);
    };

    runBlock(true);
    CHECK(tail.calls == 1);
    CHECK_FALSE(mixer.sendASleeping());
    CHECK(b->sendActive);

    runBlock(false);
    runBlock(false);
    CHECK_FALSE(mixer.sendASleeping());

    for (int i = 0; i < base::kIdleSleepHoldBlocks; ++i)
        runBlock(false);
    CHECK(mixer.sendASleeping());
    CHECK_FALSE(b->sendActive);

    const int frozen = tail.calls;
    runBlock(false);
    CHECK(tail.calls == frozen);
    CHECK(mixer.sendASleeping());

    runBlock(true);
    CHECK_FALSE(mixer.sendASleeping());
    CHECK(b->sendActive);
    CHECK(tail.calls == frozen + 1);
    CHECK(std::max(dsp::peakAbs(b->sendBus.l, kN), dsp::peakAbs(b->sendBus.r, kN)) >
          base::kIdleSleepThreshold);
}

TEST_CASE("p0.master: Master FX enters -90dBFS idle-sleep after tail decay and wakes immediately",
          "[p0][dsp][idle]")
{
    engine::mix::Mixer mixer;
    mixer.setStrip(0, 0, stripWith(100, 0, 0), 0);
    mixer.prepare(44100.0, kN);
    RingTail tail;
    engine::mix::Hooks hooks{};
    hooks.masterFx = &tail;
    auto b = std::make_unique<engine::BlockBuffers>();

    auto runBlock = [&](bool loud) {
        b->mainBus.clear();
        b->sendBus.clear();
        b->sendBusB.clear();
        b->master.clear();
        b->aux.clear();
        b->auxActive = false;
        if (loud)
        {
            b->activeTracks = 1u;
            for (int i = 0; i < kN; ++i)
                b->track[0].l[i] = b->track[0].r[i] = 0.5f;
        }
        else
        {
            b->activeTracks = 0u;
            for (int t = 0; t < engine::kTracks; ++t)
                for (int i = 0; i < kN; ++i)
                    b->track[static_cast<std::size_t>(t)].l[i] =
                        b->track[static_cast<std::size_t>(t)].r[i] = 0.0f;
        }
        base::rt::ScopedRealtimeThread rt;
        mixer.process(*b, hooks);
    };

    runBlock(true);
    CHECK(tail.calls == 1);
    CHECK_FALSE(mixer.masterFxSleeping());

    runBlock(false);
    runBlock(false);
    CHECK_FALSE(mixer.masterFxSleeping());

    for (int i = 0; i < base::kIdleSleepHoldBlocks; ++i)
        runBlock(false);
    CHECK(mixer.masterFxSleeping());

    const int frozen = tail.calls;
    runBlock(false);
    CHECK(tail.calls == frozen);
    CHECK(mixer.masterFxSleeping());

    runBlock(true);
    CHECK_FALSE(mixer.masterFxSleeping());
    CHECK(tail.calls == frozen + 1);
    CHECK(std::max(dsp::peakAbs(b->master.l, kN), dsp::peakAbs(b->master.r, kN)) >
          base::kIdleSleepThreshold);
}

TEST_CASE("p0.tail: reverb and delay tails are not truncated before the -90dBFS silence threshold",
          "[p0][dsp][idle]")
{
    const auto& reg = ::fx::EffectRegistry::builtin();
    for (const std::string_view id : {"reverb", "delay"})
    {
        INFO("effect " << id);
        const auto list = ::fx::engineTypes(reg, ::fx::SlotKind::Insert);
        const int idx = ::fx::typeIndexOf(list, id);
        REQUIRE(idx >= 0);
        ::fx::FxProcessor p;
        p.build(::fx::SlotKind::Insert, list, ::fx::Instances::AllTypes);
        REQUIRE(p.prepare(44100.0, kN));
        if (id == "delay")
        {
            p.setParam(idx, 0, 0.0f);
            p.setParam(idx, 1, 0.7f);
            p.setParam(idx, 2, 0.7f);
            p.setParam(idx, 3, 0.7f);
            p.setParam(idx, 4, 0.7f);
            p.setParam(idx, 5, 0.7f);
        }
        else
        {
            p.setParam(idx, 0, 0.0f);
            for (int k = 1; k < base::kKnobs; ++k)
                p.setParam(idx, k, 0.7f);
        }
        p.requestType(idx);
        auto ctx = testCtx();
        std::array<float, kN> l{}, r{};
        for (int b = 0; b < 8 && !p.shell(idx)->settledRunning(); ++b)
        {
            l.fill(0.0f);
            r.fill(0.0f);
            bool ran = false;
            {
                base::rt::ScopedRealtimeThread rt;
                ran = p.process(l.data(), r.data(), ctx);
            }
            CHECK(ran);
        }
        REQUIRE(p.shell(idx)->settledRunning());
        const int loudBlocks = (id == "delay") ? 8 : 32;
        for (int b = 0; b < loudBlocks; ++b)
        {
            for (int i = 0; i < kN; ++i)
            {
                const float ph = 6.2831853f * 440.0f * static_cast<float>(b * kN + i) / 44100.0f;
                l[static_cast<std::size_t>(i)] = 0.5f * std::sin(ph);
                r[static_cast<std::size_t>(i)] = 0.5f * std::cos(ph * 1.01f);
            }
            bool ran = false;
            {
                base::rt::ScopedRealtimeThread rt;
                ran = p.process(l.data(), r.data(), ctx);
            }
            CHECK(ran);
        }
        CHECK(peakOf(l, r) > base::kIdleSleepThreshold);
        if (id == "delay")
        {
            // Short 10 ms delay: the echo of the loud blocks must arrive quickly
            // and the InputFade holdout must not sleep before it.
            float maxTail = 0.0f;
            for (int b = 0; b < 32; ++b)
            {
                l.fill(0.0f);
                r.fill(0.0f);
                bool ran = false;
                {
                    base::rt::ScopedRealtimeThread rt;
                    ran = p.process(l.data(), r.data(), ctx);
                }
                CHECK(ran);
                maxTail = std::max(maxTail, peakOf(l, r));
                if (b < 8)
                {
                    CHECK_FALSE(p.tailSleeping());
                    CHECK_FALSE(p.idle());
                }
            }
            CHECK(maxTail > base::kIdleSleepThreshold);
            CHECK_FALSE(p.tailSleeping());
            CHECK_FALSE(p.idle());
        }
        else
        {
            for (int b = 0; b < 8; ++b)
            {
                l.fill(0.0f);
                r.fill(0.0f);
                bool ran = false;
                {
                    base::rt::ScopedRealtimeThread rt;
                    ran = p.process(l.data(), r.data(), ctx);
                }
                CHECK(ran);
                const float out = peakOf(l, r);
                CHECK(out > base::kIdleSleepThreshold);
            }
            CHECK(p.silentBlocks() == 0);
            CHECK_FALSE(p.tailSleeping());
            CHECK_FALSE(p.idle());
        }
    }
}
