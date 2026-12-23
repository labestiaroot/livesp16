// PR-B4C Pass 1A end-to-end tests for viewmodel::kFxTelemetryView ("fx.telemetry") / EffectsPart::fillTelemetry():
//   - No-engine & unbound gating (valid == 0, stale SpectrumTap drain).
//   - Real audio RTA (rtaBands[32]), pre/post waveforms (wavePre[48]/wavePost[48]), active flag & monotonic seq.
//   - History ring buffers (grHistory[96], inHistory[96], historyHead wrap-around past 96 updates) and clean reset on
//     slot switch, effect type change, SpectrumTap epoch bump, and unmeter.
//   - Sidechain (scActive, scDb), modulation (lfoPhase01, envFollow01), correlation, and delayTapLevels[8].
#include "app/EngineHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "base/rt/RealtimeContract.h"
#include "edit/CommandBus.h"
#include "engine/fx/FxSlotState.h"
#include "model/Project.h"
#include "viewmodel/FeedsView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <string_view>
#include <vector>

namespace
{
struct TelemetryRig
{
    app::EngineHost host{2, 2, 44100.0};
    edit::CommandBus bus;
    app::AppContext context;
    app::UiRouter router;
    std::vector<std::vector<float>> bufs =
        std::vector<std::vector<float>>(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out{};
    std::vector<float> zeroBuf = std::vector<float>(engine::kBlockFrames, 0.0f);
    std::array<const float*, engine::Engine::kInputs> in{};
    int phase = 0;
    double now = 0.0;

    TelemetryRig()
    {
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& pr) { host.sync().apply(c, pr); });
        host.sync().installProject(bus.project());
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (auto& ptr : in)
            ptr = zeroBuf.data();
        context.bus = &bus;
        context.engine = &host;
        app::registerTrackArea(router, context);
    }

    void run(int blocks, float freqHz = 0.0f, float amp = 0.0f)
    {
        std::array<float, engine::kBlockFrames> sigL{};
        std::array<float, engine::kBlockFrames> sigR{};
        const double sr = host.engine().sampleRate() > 0.0 ? host.engine().sampleRate() : 44100.0;
        const double w = 2.0 * std::numbers::pi * static_cast<double>(freqHz) / sr;
        for (int b = 0; b < blocks; ++b)
        {
            if (amp > 0.0f && freqHz > 0.0f)
            {
                for (int i = 0; i < engine::kBlockFrames; ++i, ++phase)
                {
                    const float s = amp * static_cast<float>(std::sin(w * static_cast<double>(phase)));
                    sigL[static_cast<std::size_t>(i)] = s;
                    sigR[static_cast<std::size_t>(i)] = s;
                }
                in[0] = sigL.data();
                in[1] = sigR.data();
            }
            else
            {
                in[0] = zeroBuf.data();
                in[1] = zeroBuf.data();
            }
            engine::AudioIO io;
            io.in = in.data();
            io.numIn = engine::Engine::kInputs;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                host.engine().process(io);
            }
        }
        host.collect();
        bus.flush();
        router.frame(now += 16.0);
    }

    bool cmd(std::string_view id, int a = 0, int b = 0, int c = 0) { return router.command({id, a, b, c}); }

    const viewmodel::FxTelemetrySnapshot* telemetry() const
    {
        return static_cast<const viewmodel::FxTelemetrySnapshot*>(router.view(viewmodel::kFxTelemetryView));
    }
};

void checkSnapshotFinite(const viewmodel::FxTelemetrySnapshot& s)
{
    for (float v : s.rtaBands)
    {
        CHECK(std::isfinite(v));
        CHECK(v >= 0.0f);
        CHECK(v <= 1.0f);
    }
    for (float v : s.wavePre)
    {
        CHECK(std::isfinite(v));
        CHECK(v >= -1.0f);
        CHECK(v <= 1.0f);
    }
    for (float v : s.wavePost)
    {
        CHECK(std::isfinite(v));
        CHECK(v >= -1.0f);
        CHECK(v <= 1.0f);
    }
    for (float v : s.grHistory)
        CHECK(std::isfinite(v));
    for (float v : s.inHistory)
        CHECK(std::isfinite(v));
    CHECK(std::isfinite(s.inDb[0]));
    CHECK(std::isfinite(s.inDb[1]));
    CHECK(std::isfinite(s.outDb[0]));
    CHECK(std::isfinite(s.outDb[1]));
    CHECK(std::isfinite(s.grDb));
    CHECK(std::isfinite(s.scDb));
    CHECK(std::isfinite(s.lfoPhase01));
    CHECK(s.lfoPhase01 >= 0.0f);
    CHECK(s.lfoPhase01 < 1.0f);
    CHECK(std::isfinite(s.envFollow01));
    CHECK(s.envFollow01 >= 0.0f);
    CHECK(s.envFollow01 <= 1.0f);
    CHECK(std::isfinite(s.correlation));
    CHECK(s.correlation >= -1.0f);
    CHECK(s.correlation <= 1.0f);
    for (float v : s.delayTapLevels)
    {
        CHECK(std::isfinite(v));
        CHECK(v >= 0.0f);
        CHECK(v <= 1.0f);
    }
}
} // namespace

TEST_CASE("b4c.fxTelemetryView: no engine and unbound slot return valid == 0 and drain stale tap blocks",
          "[app][fx][telemetry][b4c]")
{
    SECTION("No engine")
    {
        edit::CommandBus bus;
        app::AppContext ctx;
        ctx.bus = &bus;
        app::UiRouter router;
        app::registerTrackArea(router, ctx);

        const auto* tel = static_cast<const viewmodel::FxTelemetrySnapshot*>(router.view(viewmodel::kFxTelemetryView));
        REQUIRE(tel != nullptr);
        CHECK(tel->valid == 0u);
        CHECK(tel->active == 0u);
        CHECK(tel->scActive == 0u);
        CHECK(tel->inDb[0] == Catch::Approx(-96.0f));
        CHECK(tel->outDb[0] == Catch::Approx(-96.0f));
        CHECK(tel->grDb == Catch::Approx(0.0f));
        CHECK(tel->scDb == Catch::Approx(-96.0f));
        CHECK(tel->correlation == Catch::Approx(1.0f));
    }

    SECTION("Unbound engine drains stale SpectrumTap blocks")
    {
        TelemetryRig rig;
        std::array<float, base::kBlockFrames> ones{};
        ones.fill(0.5f);
        rig.host.engine().spectrumTap().pushStereoPrePost(ones.data(), ones.data(), ones.data(), ones.data());
        REQUIRE(rig.host.engine().spectrumTap().sizeApprox() == 1u);

        const auto* tel = rig.telemetry();
        REQUIRE(tel != nullptr);
        CHECK(tel->valid == 0u);
        CHECK(tel->active == 0u);
        CHECK(rig.host.engine().spectrumTap().sizeApprox() == 0u);
        for (float v : tel->rtaBands)
            CHECK(v == Catch::Approx(0.0f));
    }
}

TEST_CASE("b4c.fxTelemetryView: RTA, pre/post waveform, active flag, silence decay, and monotonic seq",
          "[app][fx][telemetry][b4c]")
{
    TelemetryRig rig;
    auto proj = model::newProject();
    {
        auto& tr = proj->scenes[0].tracks[0];
        tr.type = model::TrackType::Thru;
        tr.inputSource = model::input::kCodeLine;
        tr.volume = 100;
        tr.chainSlot(0).type = model::EffectType::StudioEq;
    }
    rig.bus.replaceProject(std::move(proj));
    rig.host.sync().installProject(rig.bus.project());
    rig.run(12, 0.0f, 0.0f);

    REQUIRE(rig.cmd("fx.meter", 0, 0, -1));
    const auto* pending = rig.telemetry();
    REQUIRE(pending != nullptr);
    CHECK(pending->valid == 0u);

    std::uint32_t prevSeq = pending->seq;
    const viewmodel::FxTelemetrySnapshot* tel = nullptr;
    for (int f = 0; f < 6; ++f)
    {
        rig.run(8, 1000.0f, 0.5f);
        tel = rig.telemetry();
        REQUIRE(tel != nullptr);
        checkSnapshotFinite(*tel);
        REQUIRE(tel->valid == 1u);
        CHECK(tel->seq > prevSeq);
        prevSeq = tel->seq;
    }
    REQUIRE(tel != nullptr);
    CHECK(tel->active == 1u);
    CHECK(tel->scActive == 0u);
    CHECK(tel->inDb[0] > -12.0f);
    CHECK(tel->inDb[1] > -12.0f);
    CHECK(tel->outDb[0] > -12.0f);
    CHECK(tel->outDb[1] > -12.0f);
    CHECK(tel->correlation > 0.9f);

    float maxRta = 0.0f;
    for (float v : tel->rtaBands)
        maxRta = std::max(maxRta, v);
    CHECK(maxRta > 0.1f);

    float wavePrePeak = 0.0f;
    float wavePostPeak = 0.0f;
    for (std::size_t i = 0; i < tel->wavePre.size(); ++i)
    {
        wavePrePeak = std::max(wavePrePeak, std::abs(tel->wavePre[i]));
        wavePostPeak = std::max(wavePostPeak, std::abs(tel->wavePost[i]));
    }
    CHECK(wavePrePeak > 0.1f);
    CHECK(wavePostPeak > 0.1f);

    for (int f = 0; f < 60; ++f)
    {
        rig.run(4, 0.0f, 0.0f);
        tel = rig.telemetry();
    }
    REQUIRE(tel != nullptr);
    checkSnapshotFinite(*tel);
    CHECK(tel->valid == 1u);
    CHECK(tel->active == 0u);
    CHECK(tel->inDb[0] <= -72.0f);
    CHECK(tel->outDb[0] <= -72.0f);
    for (float v : tel->rtaBands)
        CHECK(v == Catch::Approx(0.0f));
    for (float v : tel->wavePre)
        CHECK(v == Catch::Approx(0.0f));
    for (float v : tel->wavePost)
        CHECK(v == Catch::Approx(0.0f));
}

TEST_CASE("b4c.fxTelemetryView: history ring wraps past 96 updates and resets on slot/type/epoch change",
          "[app][fx][telemetry][b4c]")
{
    TelemetryRig rig;
    auto proj = model::newProject();
    {
        auto& tr0 = proj->scenes[0].tracks[0];
        tr0.type = model::TrackType::Thru;
        tr0.inputSource = model::input::kCodeLine;
        tr0.volume = 100;
        tr0.chainSlot(0).type = model::EffectType::Compressor;
        tr0.chainSlot(0).params = {0.15, 0.85, 0.05, 0.2, 0.0, 1.0};

        auto& tr1 = proj->scenes[0].tracks[1];
        tr1.type = model::TrackType::Thru;
        tr1.inputSource = model::input::kCodeLine;
        tr1.volume = 100;
        tr1.chainSlot(0).type = model::EffectType::StudioEq;
    }
    rig.bus.replaceProject(std::move(proj));
    rig.host.sync().installProject(rig.bus.project());
    rig.run(12, 0.0f, 0.0f);

    REQUIRE(rig.cmd("fx.meter", 0, 0, -1));
    rig.run(4, 440.0f, 0.7f);
    const auto* first = rig.telemetry();
    REQUIRE(first != nullptr);
    REQUIRE(first->valid == 1u);

    std::uint8_t prevHead = first->historyHead;
    std::uint32_t prevSeq = first->seq;
    bool wrapped = false;
    const viewmodel::FxTelemetrySnapshot* tel = first;

    for (int i = 0; i < 105; ++i)
    {
        rig.run(1, 440.0f, 0.7f);
        tel = rig.telemetry();
        REQUIRE(tel != nullptr);
        REQUIRE(tel->valid == 1u);
        checkSnapshotFinite(*tel);
        REQUIRE(tel->seq == prevSeq + 1u);
        if (tel->historyHead < prevHead)
            wrapped = true;
        prevHead = tel->historyHead;
        prevSeq = tel->seq;
    }
    CHECK(wrapped);
    CHECK(tel->grDb < -0.5f);
    CHECK(tel->grHistory[tel->historyHead] < -0.5f);
    CHECK(tel->inHistory[tel->historyHead] > -20.0f);

    {
        auto nextProj = model::newProject();
        auto& tr0 = nextProj->scenes[0].tracks[0];
        tr0.type = model::TrackType::Thru;
        tr0.inputSource = model::input::kCodeLine;
        tr0.volume = 100;
        tr0.chainSlot(0).type = model::EffectType::StudioEq;
        rig.bus.replaceProject(std::move(nextProj));
        rig.host.sync().installProject(rig.bus.project());
    }
    tel = rig.telemetry();
    REQUIRE(tel != nullptr);
    CHECK(tel->historyHead <= 1u);
    CHECK(tel->grHistory[50] == Catch::Approx(0.0f));
    CHECK(tel->inHistory[50] == Catch::Approx(-96.0f));

    rig.run(6, 440.0f, 0.6f);
    tel = rig.telemetry();
    REQUIRE(tel != nullptr);
    REQUIRE(tel->historyHead > 0u);
    rig.host.engine().spectrumTap().bumpEpoch();
    tel = rig.telemetry();
    REQUIRE(tel != nullptr);
    CHECK(tel->historyHead <= 1u);
    CHECK(tel->grHistory[50] == Catch::Approx(0.0f));
    CHECK(tel->inHistory[50] == Catch::Approx(-96.0f));

    rig.run(6, 440.0f, 0.6f);
    const int tr1Slot0 = engine::fxbank::insertSlot(1, 0);
    REQUIRE(rig.cmd("fx.meter", tr1Slot0, 0, -1));
    tel = rig.telemetry();
    REQUIRE(tel != nullptr);
    CHECK(tel->valid == 0u);
    CHECK(tel->historyHead == 0u);
    CHECK(tel->inHistory[0] == Catch::Approx(-96.0f));
    CHECK(tel->grHistory[0] == Catch::Approx(0.0f));

    REQUIRE(rig.cmd("fx.meter", -1, 0, 0));
    rig.run(4, 0.0f, 0.0f);
    tel = rig.telemetry();
    REQUIRE(tel != nullptr);
    CHECK(tel->valid == 0u);
    CHECK(tel->active == 0u);
}

TEST_CASE("b4c.fxTelemetryView: sidechain, modulation (lfoPhase01, envFollow01), and MultiDelay tap levels",
          "[app][fx][telemetry][b4c]")
{
    SECTION("External sidechain populates scActive, scDb, and grDb")
    {
        TelemetryRig rig;
        auto proj = model::newProject();
        {
            auto& tr0 = proj->scenes[0].tracks[0];
            tr0.type = model::TrackType::Thru;
            tr0.inputSource = model::input::kCodeLine;
            tr0.volume = 100;

            auto& tr1 = proj->scenes[0].tracks[1];
            tr1.type = model::TrackType::Thru;
            tr1.inputSource = model::input::kCodeLine;
            tr1.volume = 100;
            auto& fx = tr1.chainSlot(0);
            fx.type = model::EffectType::Compressor;
            fx.params = {0.15, 0.85, 0.05, 0.2, 0.0, 1.0};
            fx.sidechain = {model::BusKind::Track, 0, model::SidechainTap::PostFader, 0};
        }
        rig.bus.replaceProject(std::move(proj));
        rig.host.sync().installProject(rig.bus.project());
        rig.run(12, 0.0f, 0.0f);

        const int tr1Slot0 = engine::fxbank::insertSlot(1, 0);
        REQUIRE(rig.cmd("fx.meter", tr1Slot0, 0, -1));
        for (int f = 0; f < 6; ++f)
            rig.run(4, 300.0f, 0.6f);

        const auto* tel = rig.telemetry();
        REQUIRE(tel != nullptr);
        checkSnapshotFinite(*tel);
        REQUIRE(tel->valid == 1u);
        CHECK(tel->active == 1u);
        CHECK(tel->scActive == 1u);
        CHECK(tel->scDb > -20.0f);
        CHECK(tel->grDb < -0.5f);
    }

    SECTION("AutoFilter exposes lfoPhase01 and envFollow01")
    {
        TelemetryRig rig;
        auto proj = model::newProject();
        {
            auto& tr0 = proj->scenes[0].tracks[0];
            tr0.type = model::TrackType::Thru;
            tr0.inputSource = model::input::kCodeLine;
            tr0.volume = 100;
            auto& fx = tr0.chainSlot(0);
            fx.type = model::EffectType::AutoFilter;
            fx.type1 = 0;
            fx.type2 = 1;
            fx.params = {0.5, 0.3, 0.2, 0.8, 0.5, 1.0};
        }
        rig.bus.replaceProject(std::move(proj));
        rig.host.sync().installProject(rig.bus.project());
        rig.run(12, 0.0f, 0.0f);

        REQUIRE(rig.cmd("fx.meter", 0, 0, -1));
        rig.run(4, 440.0f, 0.6f);
        const auto* t1 = rig.telemetry();
        REQUIRE(t1 != nullptr);
        checkSnapshotFinite(*t1);
        const float phase1 = t1->lfoPhase01;

        rig.run(16, 440.0f, 0.6f);
        const auto* t2 = rig.telemetry();
        REQUIRE(t2 != nullptr);
        checkSnapshotFinite(*t2);
        REQUIRE(t2->valid == 1u);
        CHECK(t2->active == 1u);
        CHECK(t2->envFollow01 > 0.05f);
        CHECK(t2->lfoPhase01 != Catch::Approx(phase1));
    }

    SECTION("MultiDelay DualTap populates delayTapLevels[0..3] with [4..7] zero")
    {
        TelemetryRig rig;
        auto proj = model::newProject();
        {
            auto& tr0 = proj->scenes[0].tracks[0];
            tr0.type = model::TrackType::Thru;
            tr0.inputSource = model::input::kCodeLine;
            tr0.volume = 100;
            auto& fx = tr0.chainSlot(0);
            fx.type = model::EffectType::MultiDelay;
            fx.type1 = 4;
            fx.params = {0.0, 0.6, 0.7, 0.3, 0.5, 1.0};
        }
        rig.bus.replaceProject(std::move(proj));
        rig.host.sync().installProject(rig.bus.project());
        rig.run(12, 0.0f, 0.0f);

        REQUIRE(rig.cmd("fx.meter", 0, 0, -1));
        for (int f = 0; f < 10; ++f)
            rig.run(8, 440.0f, 0.6f);

        const auto* tel = rig.telemetry();
        REQUIRE(tel != nullptr);
        checkSnapshotFinite(*tel);
        REQUIRE(tel->valid == 1u);
        CHECK(tel->active == 1u);
        float maxTap = 0.0f;
        for (std::size_t i = 0; i < 4; ++i)
            maxTap = std::max(maxTap, tel->delayTapLevels[i]);
        CHECK(maxTap > 0.02f);
        for (std::size_t i = 4; i < tel->delayTapLevels.size(); ++i)
            CHECK(tel->delayTapLevels[i] == Catch::Approx(0.0f));
    }
}
