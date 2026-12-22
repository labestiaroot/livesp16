// Wave C chaos storms: executable behavioural hardening for PR-C-QA.
// Storm 1 combines PluginTracks + PluginFxSlots transient busy-backoff with rapid
// PluginInstrument bypass/un-bypass AllOff fade cycles. Storm 2 combines a 32-voice
// MASTER_TEMPO burst (24 lanes), a releaseRack click-free fade drain, and a
// TrackVoice event-burst with Stop protection. Runtime behaviour only.
#include "PluginTestUtil.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Block.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/voice/GlobalVoicePool.h"
#include "engine/voice/PlaybackParams.h"
#include "engine/voice/TrackVoice.h"
#include "engine/voice/stretch/StretcherBank.h"
#include "model/Enums.h"
#include "model/PlaybackGrid.h"
#include "plugin/adapters/PluginInstrument.h"
#include "plugin/host/PluginFxSlots.h"
#include "plugin/host/PluginTracks.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using engine::voice::GlobalVoicePool;
using engine::voice::TrackVoice;
using plugin::adapters::PluginInstrument;
using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;
using NK = engine::notes::NoteKind;

namespace
{
constexpr int kChaosTrack = 5;
constexpr double kChaosRate = 44100.0;

struct ChaosRig
{
    plugintest::AudioThread audio;
    std::unique_ptr<engine::Engine> e = std::make_unique<engine::Engine>();
    std::unique_ptr<engine::bridge::EngineBridge> bridge;

    ChaosRig()
    {
        e->prepare(engine::EngineConfig{});
        bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
        for (int s = 0; s < base::kScenes; ++s)
            e->router().setTrackParam(s, kChaosTrack, engine::notes::TrackField::Type,
                                      static_cast<float>(model::TrackType::Plugin));
    }
    void block()
    {
        std::array<float*, engine::Engine::kOutputs> outs{};
        std::vector<float> l(static_cast<std::size_t>(engine::kBlockFrames));
        std::vector<float> r(static_cast<std::size_t>(engine::kBlockFrames));
        outs[0] = l.data();
        outs[1] = r.data();
        engine::AudioIO io;
        io.out = outs.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        audio.run([&] { e->process(io); });
    }
};

// Minimal owned SampleBuffer for voice-pool storms (message-thread construction only).
class ChaosBuffer
{
public:
    explicit ChaosBuffer(const std::vector<float>& left, double rate = kChaosRate)
    {
        constexpr int kPad = dsp::SampleBuffer::pad;
        buf_.frames = static_cast<std::int64_t>(left.size());
        buf_.channels = 1;
        buf_.sampleRate = rate;
        buf_.contentId = 0;
        buf_.refs.store(0);
        buf_.ch[0] = nullptr;
        buf_.ch[1] = nullptr;
        storage_.assign(left.size() + static_cast<std::size_t>(2 * kPad) + 3u, 0.0f);
        std::size_t offset = 0;
        while ((reinterpret_cast<std::uintptr_t>(storage_.data() + offset + static_cast<std::size_t>(kPad)) & 15u) !=
               0u)
            ++offset;
        float* base = storage_.data() + offset + static_cast<std::size_t>(kPad);
        for (std::size_t i = 0; i < left.size(); ++i)
            base[i] = left[i];
        buf_.ch[0] = base;
    }
    ChaosBuffer(const ChaosBuffer&) = delete;
    ChaosBuffer& operator=(const ChaosBuffer&) = delete;

    const dsp::SampleBuffer* get() const noexcept { return &buf_; }

private:
    std::vector<float> storage_;
    dsp::SampleBuffer buf_{};
};

engine::voice::PlaybackParams chaosPlayback(bool masterTempo)
{
    engine::voice::PlaybackParams p;
    p.region.start = 0;
    p.region.loopStart = 0;
    p.region.length = model::playback::kWholeSample;
    p.region.loop = true;
    p.region.reverse = false;
    p.pitchCents = 0.0f;
    p.stretch = masterTempo ? model::StretchMode::MasterTempo : model::StretchMode::Off;
    return p;
}

float chaosPeak(const std::array<float, engine::kBlockFrames>& l, const std::array<float, engine::kBlockFrames>& r)
{
    float peak = 0.0f;
    for (int i = 0; i < engine::kBlockFrames; ++i)
    {
        const float a = l[static_cast<std::size_t>(i)];
        const float b = r[static_cast<std::size_t>(i)];
        const float m = std::fabs(a) > std::fabs(b) ? std::fabs(a) : std::fabs(b);
        if (m > peak)
            peak = m;
    }
    return peak;
}

bool chaosFinite(const std::array<float, engine::kBlockFrames>& l, const std::array<float, engine::kBlockFrames>& r)
{
    for (int i = 0; i < engine::kBlockFrames; ++i)
    {
        if (! std::isfinite(l[static_cast<std::size_t>(i)]))
            return false;
        if (! std::isfinite(r[static_cast<std::size_t>(i)]))
            return false;
    }
    return true;
}
} // namespace

TEST_CASE("c-chaos: Wave C storm1 busy-backoff plus bypass AllOff fade parity", "[plugin][c-chaos]")
{
    [[maybe_unused]] const std::size_t rtBefore = base::rt::violationCount();
    DsoRegistry reg;
    ChaosRig rig;
    plugin::host::PluginTracks tracks(reg, *rig.bridge, kChaosRate);
    plugin::host::PluginFxSlots slots(reg, *rig.bridge, kChaosRate);
    const std::string synth = plugintest::behaviourFixture();

    int filled = 0;
    for (int i = 0; i < 6000; ++i)
    {
        if (! rig.bridge->installRaw(engine::bridge::InstallKind::Instrument, 15, 15, nullptr, nullptr))
            break;
        ++filled;
    }
    CHECK(filled > 3000);

    REQUIRE(tracks.mount(0, kChaosTrack, synth, "test.synth.clap"));
    REQUIRE(slots.mount(0, 0, plugintest::effectFixture(), "test.stereo"));
    CHECK_FALSE(tracks.live(0, kChaosTrack));
    CHECK_FALSE(tracks.failed(0, kChaosTrack));
    CHECK(tracks.transientBusy(0, kChaosTrack));
    CHECK(tracks.busyRetries() >= 1u);
    CHECK_FALSE(slots.live(0, 0));
    CHECK_FALSE(slots.failed(0, 0));
    CHECK(slots.transientBusy(0, 0));
    CHECK(slots.busyRetries() >= 1u);

    std::uint32_t now = 0;
    for (int k = 0; k < 350; ++k)
    {
        tracks.setScenes(0, -1);
        tracks.idle(now += 16u);
        slots.setScenes(0, -1);
        slots.idle(now += 16u);
    }
    CHECK_FALSE(tracks.failed(0, kChaosTrack));
    CHECK(tracks.transientBusy(0, kChaosTrack));
    CHECK(tracks.busyRetries() > 1u);
    CHECK_FALSE(tracks.live(0, kChaosTrack));
    CHECK_FALSE(slots.failed(0, 0));
    CHECK(slots.transientBusy(0, 0));
    CHECK(slots.busyRetries() > 1u);
    CHECK_FALSE(slots.live(0, 0));

    // Rapid bypass/un-bypass AllOff storm while the bridge is still backpressured.
    auto made = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(made);
    REQUIRE(made.value()->activate(kChaosRate));
    auto* node = new PluginInstrument(std::move(made.value()));
    auto& fx = plugintest::introspect(node->instance());
    fx.reset();
    fx.releaseFrames = 128;

    engine::BlockContext ctx{};
    ctx.sampleRate = kChaosRate;
    ctx.frames = engine::kBlockFrames;
    for (int cycle = 0; cycle < 4; ++cycle)
    {
        const auto on = plugintest::note(NK::On, 0, 60 + cycle, 127, 100 + cycle);
        plugintest::Block sounding;
        rig.audio.run(
            [&]
            {
                node->push(on);
                sounding.wrote = node->render(ctx, sounding.l.data(), sounding.r.data());
            });
        CHECK(sounding.wrote);
        CHECK(chaosFinite(sounding.l, sounding.r));
        CHECK(chaosPeak(sounding.l, sounding.r) > 0.1f);

        node->setBypass(true);
        plugintest::Block fade;
        rig.audio.run([&] { fade.wrote = node->render(ctx, fade.l.data(), fade.r.data()); });
        CHECK(fade.wrote);
        CHECK(chaosFinite(fade.l, fade.r));
        CHECK(fx.chokes.load() == 0);

        plugintest::Block silent;
        rig.audio.run([&] { silent.wrote = node->render(ctx, silent.l.data(), silent.r.data()); });
        CHECK_FALSE(silent.wrote);
        CHECK(silent.peak() == 0.0f);
        CHECK(fx.chokes.load() == 0);

        node->setBypass(false);
        const auto back = plugintest::note(NK::On, 0, 62, 100, 200 + cycle);
        plugintest::Block backBlock;
        rig.audio.run(
            [&]
            {
                node->push(back);
                backBlock.wrote = node->render(ctx, backBlock.l.data(), backBlock.r.data());
            });
        CHECK(backBlock.wrote);
        CHECK(chaosFinite(backBlock.l, backBlock.r));
        CHECK(fx.chokes.load() == 0);
    }
    CHECK(fx.chokes.load() == 0);
    CHECK(node->instance().hostThreadViolations() == 0u);
    node->release();

    for (int k = 0; k < 12; ++k)
        rig.block();
    for (int k = 0; k < 150 && (! tracks.live(0, kChaosTrack) || ! slots.live(0, 0)); ++k)
    {
        tracks.idle(now += 16u);
        tracks.setScenes(0, -1);
        slots.idle(now += 16u);
        slots.setScenes(0, -1);
        if ((k % 8) == 0)
            rig.block();
    }
    CHECK(tracks.live(0, kChaosTrack));
    CHECK_FALSE(tracks.failed(0, kChaosTrack));
    CHECK_FALSE(tracks.transientBusy(0, kChaosTrack));
    CHECK(slots.live(0, 0));
    CHECK_FALSE(slots.failed(0, 0));
    CHECK_FALSE(slots.transientBusy(0, 0));
    for (int k = 0; k < 4; ++k)
        rig.block();
    rig.bridge->collect();
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == rtBefore);
#endif
}

TEST_CASE("c-chaos: Wave C storm2 voicepool stretch burst plus release and trackvoice stop", "[plugin][c-chaos]")
{
    [[maybe_unused]] const std::size_t rtBefore = base::rt::violationCount();

    ChaosBuffer dc(std::vector<float>(4096, 0.5f));
    auto pool = std::make_unique<GlobalVoicePool>();
    auto stretch = std::make_unique<engine::voice::stretch::StretcherBank>();
    pool->prepare(kChaosRate, engine::kBlockFrames);
    stretch->prepare(kChaosRate, engine::kBlockFrames);
    pool->attachStretchBank(stretch.get());

    const auto masterParams = chaosPlayback(true);

    constexpr int kLanes = engine::voice::stretch::StretcherBank::kLanes;
    constexpr int kBurst = kLanes + 8;
    std::array<int, kBurst> burstSlots{};
    burstSlots.fill(-1);
    std::uint64_t maskAfter = 0;
    std::uint32_t leasedAfter = 0;
    std::uint64_t fallbacksAfter = 0;
    {
        base::rt::ScopedRealtimeThread rt;
        for (int i = 0; i < kBurst; ++i)
        {
            const int rack = i / base::kTracks;
            const int track = i % base::kTracks;
            burstSlots[static_cast<std::size_t>(i)] =
                pool->trigger(rack, track, 0, dc.get(), masterParams, 0.0f, 0, 1.0f, 1.0f);
        }
        maskAfter = pool->masterTempoSlotsMask();
        leasedAfter = stretch->leasedLanesMask();
        fallbacksAfter = pool->stretchLaneFallbacks();
    }
    for (int i = 0; i < kBurst; ++i)
    {
        INFO("burst voice " << i);
        CHECK(burstSlots[static_cast<std::size_t>(i)] >= 0);
        CHECK(burstSlots[static_cast<std::size_t>(i)] < base::kGlobalVoices);
    }
    CHECK(std::popcount(leasedAfter) == static_cast<unsigned>(kLanes));
    CHECK(std::popcount(maskAfter) == static_cast<unsigned>(kLanes));
    CHECK(fallbacksAfter == 8u);
    {
        const int lastSlot = burstSlots[kBurst - 1];
        REQUIRE(lastSlot >= 0);
        const unsigned bit = static_cast<unsigned>(lastSlot);
        if (bit < 64u)
            CHECK(((maskAfter >> bit) & 1u) == 0u);
    }

    // ReleaseRack drain on rack 0 (16 burst voices): count drops, all outputs finite.
    int countAfterRelease = -1;
    int countAfterFade = -1;
    bool tailHeld = false;
    bool burstFinite = true;
    {
        base::rt::ScopedRealtimeThread rt;
        pool->releaseRack(0, 0);
        countAfterRelease = pool->activeCount();
        tailHeld = pool->slotMeta(burstSlots[0]).inReleaseTail;
        for (int b = 0; b < 3; ++b)
        {
            for (int t = 0; t < base::kTracks; ++t)
            {
                std::array<float, engine::kBlockFrames> tmpL{};
                std::array<float, engine::kBlockFrames> tmpR{};
                tmpL.fill(0.0f);
                tmpR.fill(0.0f);
                static_cast<void>(pool->renderTrack(0, t, tmpL.data(), tmpR.data()));
                for (int f = 0; f < engine::kBlockFrames; ++f)
                {
                    if (! std::isfinite(tmpL[static_cast<std::size_t>(f)]))
                        burstFinite = false;
                    if (! std::isfinite(tmpR[static_cast<std::size_t>(f)]))
                        burstFinite = false;
                }
            }
        }
        countAfterFade = pool->activeCount();
    }
    CHECK(countAfterRelease == kBurst);
    CHECK(tailHeld);
    CHECK(countAfterFade == kBurst - base::kTracks);
    CHECK(burstFinite);

    // Click-free 2 ms fade on a deterministic OFF voice (88-frame linear ramp to silence).
    ChaosBuffer dcClick(std::vector<float>(8192, 1.0f));
    auto clickPool = std::make_unique<GlobalVoicePool>();
    clickPool->prepare(kChaosRate, engine::kBlockFrames);
    const auto offParams = chaosPlayback(false);
    int clickSlot = -1;
    bool clickTail = false;
    bool clickOccupied = false;
    int clickCountRelease = -1;
    std::array<float, engine::kBlockFrames> clickSteadyL{};
    std::array<float, engine::kBlockFrames> clickSteadyR{};
    std::array<std::array<float, engine::kBlockFrames>, 3> fadeL{};
    std::array<std::array<float, engine::kBlockFrames>, 3> fadeR{};
    int clickCountFade = -1;
    {
        base::rt::ScopedRealtimeThread rt;
        clickSlot = clickPool->trigger(1, 0, 0, dcClick.get(), offParams, 0.0f, 0, 1.0f, 1.0f);
        clickSteadyL.fill(0.0f);
        clickSteadyR.fill(0.0f);
        static_cast<void>(clickPool->renderTrack(1, 0, clickSteadyL.data(), clickSteadyR.data()));
        clickPool->releaseRack(1, 0);
        clickTail = clickPool->slotMeta(clickSlot).inReleaseTail;
        clickOccupied = clickPool->slotMeta(clickSlot).occupied;
        clickCountRelease = clickPool->activeCount();
        for (int b = 0; b < 3; ++b)
        {
            fadeL[static_cast<std::size_t>(b)].fill(0.0f);
            fadeR[static_cast<std::size_t>(b)].fill(0.0f);
            static_cast<void>(clickPool->renderTrack(1, 0, fadeL[static_cast<std::size_t>(b)].data(),
                                                     fadeR[static_cast<std::size_t>(b)].data()));
        }
        clickCountFade = clickPool->activeCount();
    }
    REQUIRE(clickSlot >= 0);
    CHECK(clickSteadyL[63] == 1.0f);
    CHECK(clickOccupied);
    CHECK(clickTail);
    CHECK(clickCountRelease == 1);
    CHECK(fadeL[0][0] > 0.5f);
    CHECK(fadeL[0][0] <= 1.0f);
    CHECK(clickCountFade == 0);
    CHECK_FALSE(clickPool->slotMeta(clickSlot).occupied);
    {
        float worst = 0.0f;
        float prev = fadeL[0][0];
        for (std::size_t b = 0; b < fadeL.size(); ++b)
        {
            for (int f = 0; f < engine::kBlockFrames; ++f)
            {
                const float cur = fadeL[b][static_cast<std::size_t>(f)];
                CHECK(std::isfinite(cur));
                CHECK(std::isfinite(fadeR[b][static_cast<std::size_t>(f)]));
                if (b != 0 || f != 0)
                    worst = std::max(worst, std::fabs(cur - prev));
                prev = cur;
            }
        }
        CHECK(worst <= 1.0f / 88.0f + 1e-5f);
        CHECK(fadeL[1][23] == 0.0f);
        CHECK(fadeL[2][63] == 0.0f);
    }

    // TrackVoice 8+ event burst with Stop protection.
    ChaosBuffer dcLong(std::vector<float>(8192, 1.0f));
    TrackVoice v;
    v.prepare(kChaosRate, engine::kBlockFrames);
    v.setSample(dcLong.get());
    std::uint64_t dropped = 0;
    bool finiteAll = true;
    bool silentAfterFade = false;
    {
        base::rt::ScopedRealtimeThread rt;
        const engine::voice::PlaybackParams base = chaosPlayback(false);
        for (int k = 0; k < 7; ++k)
            v.start(base, 0.0f, k + 1, 1.0f);
        v.stop(7);
        v.start(base, 0.0f, 0, 1.0f);
        dropped = v.droppedEvents();
        for (int b = 0; b < 4; ++b)
        {
            std::array<float, engine::kBlockFrames> mL{};
            std::array<float, engine::kBlockFrames> mR{};
            std::array<float, engine::kBlockFrames> tL{};
            std::array<float, engine::kBlockFrames> tR{};
            mL.fill(0.0f);
            mR.fill(0.0f);
            tL.fill(0.0f);
            tR.fill(0.0f);
            v.render(mL.data(), mR.data(), tL.data(), tR.data());
            for (int f = 0; f < engine::kBlockFrames; ++f)
            {
                if (! std::isfinite(mL[static_cast<std::size_t>(f)]))
                    finiteAll = false;
                if (! std::isfinite(tL[static_cast<std::size_t>(f)]))
                    finiteAll = false;
                if (! std::isfinite(mR[static_cast<std::size_t>(f)]))
                    finiteAll = false;
                if (! std::isfinite(tR[static_cast<std::size_t>(f)]))
                    finiteAll = false;
            }
            if (b == 3)
                silentAfterFade = ! v.active();
        }
    }
    CHECK(dropped == 1u);
    CHECK(finiteAll);
    CHECK(silentAfterFade);

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == rtBefore);
#endif
}
