// B1 stock FX parity and RT hygiene (Wave B1 PR-B1-2): NaN-safe knob sanitizing via the public
// clamp01 equivalent (FxShell::setParam, FX-057) and convertSync, FxProcessor::tailHoldoutBlocks rate
// scaling at 44.1/48 kHz, the 24-effect stock sweep at both rates, and the float32 Ducker, Compressor,
// MultiDelay, MasterLimiter and StudioComp RT paths. Pure fx DAG: no engine includes.
#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxProcessor.h"
#include "fx/FxShell.h"
#include "fx/Knobs.h"
#include "unit/fx/FxTestUtil.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

namespace
{
constexpr int N = base::kBlockFrames;
constexpr double kRates[] = {44100.0, 48000.0};
constexpr float kHostiles[] = {
    std::numeric_limits<float>::quiet_NaN(),
    std::numeric_limits<float>::infinity(),
    -std::numeric_limits<float>::infinity(),
    -0.5f,
    1.5f,
};
constexpr fx::Family kFamilies[] = {
    fx::Family::Plain,
    fx::Family::Chorus,
    fx::Family::Flanger,
    fx::Family::Phaser,
    fx::Family::InsertDelay,
    fx::Family::SendDelay,
    fx::Family::DuckerAttack,
    fx::Family::DuckerRelease,
};

bool allFinite(const float* l, const float* r, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        if (! std::isfinite(l[i]) || ! std::isfinite(r[i]))
            return false;
    }
    return true;
}

int expectedOpenBlocks(double fs) noexcept
{
    const double v = std::ceil(16.0 * fs / base::kEngineRate);
    const int blocks = static_cast<int>(v);
    return blocks < 16 ? 16 : blocks;
}

int expectedTailBlocks(float tailSeconds, double fs) noexcept
{
    const double v = std::ceil(static_cast<double>(tailSeconds) * fs / static_cast<double>(N));
    const int blocks = static_cast<int>(v);
    return blocks < 16 ? 16 : blocks;
}
} // namespace

TEST_CASE("b1.knobs: convertSync and shell clamp sanitize NaN Inf and out-of-range to finite 0..1",
          "[b1][fx]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();
    (void) qnan;
    (void) pinf;
    (void) ninf;

    // M-B-03 kill: clamp01 NaN guard at the low-BPM clamp (FxProcessorBase 0x112a48: max(f32(tempo), 0.5)).
    // Without the guard NaN propagates through the SYNC grid and diverges from 0.0f; with it NaN -> 0,
    // +Inf -> 1, -Inf -> 0 bit-exactly. Exact equality (no tolerance) at BPM 0.5 for Chorus/Phaser.
    CHECK(fx::convertSync(qnan, fx::Family::Chorus, true, 0.5) == fx::convertSync(0.0f, fx::Family::Chorus, true, 0.5));
    CHECK(fx::convertSync(qnan, fx::Family::Phaser, true, 0.5) == fx::convertSync(0.0f, fx::Family::Phaser, true, 0.5));
    CHECK(fx::convertSync(pinf, fx::Family::Chorus, true, 0.5) == fx::convertSync(1.0f, fx::Family::Chorus, true, 0.5));
    CHECK(fx::convertSync(ninf, fx::Family::Chorus, true, 0.5) == fx::convertSync(0.0f, fx::Family::Chorus, true, 0.5));
    CHECK(fx::convertSync(pinf, fx::Family::Phaser, true, 0.5) == fx::convertSync(1.0f, fx::Family::Phaser, true, 0.5));
    CHECK(fx::convertSync(ninf, fx::Family::Phaser, true, 0.5) == fx::convertSync(0.0f, fx::Family::Phaser, true, 0.5));

    for (fx::Family f : kFamilies)
    {
        for (float v : kHostiles)
        {
            for (bool toSync : {false, true})
            {
                const float y = fx::convertSync(v, f, toSync, 120.0);
                CHECK(std::isfinite(y));
                if (f == fx::Family::Plain)
                {
                    // Plain has no SYNC grid: finite values pass through, non-finite maps to 0.
                    if (std::isfinite(v))
                        CHECK(y == v);
                    else
                        CHECK(y == 0.0f);
                }
                else
                {
                    CHECK(y >= 0.0f);
                    CHECK(y <= 1.0f);
                }
            }
        }
        if (f == fx::Family::Plain)
        {
            CHECK(fx::convertSync(-0.25f, f, false, 120.0) == -0.25f);
            CHECK(fx::convertSync(1.25f, f, false, 120.0) == 1.25f);
            continue;
        }
        const float neg = fx::convertSync(-0.25f, f, false, 120.0);
        CHECK(std::isfinite(neg));
        CHECK(neg >= 0.0f);
        CHECK(neg <= 1.0f);
        const float over = fx::convertSync(1.25f, f, false, 120.0);
        CHECK(std::isfinite(over));
        CHECK(over >= 0.0f);
        CHECK(over <= 1.0f);
    }

    {
        alignas(16) float scL[N]{}, scR[N]{};
        const auto& reg = fx::EffectRegistry::builtin();
        const fx::EffectDescriptor* desc = reg.find("chorus");
        REQUIRE(desc != nullptr);
        auto inst = desc->create();
        REQUIRE(inst != nullptr);
        inst->prepare(44100.0, N);
        fx::FxShell shell;
        shell.prepare(*inst, desc->shell, 44100.0, fx::SlotKind::Insert, scL, scR);
        for (float v : kHostiles)
        {
            shell.setParam(0, v);
            const float got = shell.param(0);
            CHECK(std::isfinite(got));
            CHECK(got >= 0.0f);
            CHECK(got <= 1.0f);
        }
        shell.setParam(0, qnan);
        CHECK(shell.param(0) == 0.0f);
        shell.setParam(0, pinf);
        CHECK(shell.param(0) == 1.0f);
        shell.setParam(0, -pinf);
        CHECK(shell.param(0) == 0.0f);
        shell.setParam(0, -0.5f);
        CHECK(shell.param(0) == 0.0f);
        shell.setParam(0, 1.5f);
        CHECK(shell.param(0) == 1.0f);
    }

    {
        // Hostile knobs reach the DSP only through the shell clamp (FX-057: NaN -> 0, out of
        // range clipped), so the effect itself only ever observes finite [0..1].
        alignas(16) float scL[N]{}, scR[N]{};
        const auto& reg = fx::EffectRegistry::builtin();
        const fx::EffectDescriptor* desc = reg.find("ducker");
        REQUIRE(desc != nullptr);
        auto inst = desc->create();
        REQUIRE(inst != nullptr);
        inst->prepare(44100.0, N);
        fx::FxShell shell;
        shell.prepare(*inst, desc->shell, 44100.0, fx::SlotKind::Insert, scL, scR);
        for (float v : kHostiles)
        {
            for (int k = 0; k < base::kKnobs; ++k)
                shell.setParam(k, v);
            shell.activate(false);
            alignas(16) float l[N], r[N];
            for (int i = 0; i < N; ++i)
            {
                l[i] = 0.1f;
                r[i] = -0.1f;
            }
            const fx::ProcessContext ctx = fxtest::context(44100.0, 120.0);
            bool finite = true;
            {
                base::rt::ScopedRealtimeThread rt;
                shell.process(l, r, ctx);
                if (! allFinite(l, r, N))
                    finite = false;
            }
            CHECK(finite);
        }
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b1.tail: tailHoldoutBlocks scales Open 16 vs 18 and InputFade via ceil at 44.1k and 48k",
          "[b1][fx]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    const auto& reg = fx::EffectRegistry::builtin();
    const fx::EffectDescriptor* openDesc = reg.find("chorus");
    const fx::EffectDescriptor* fadeDesc = reg.find("reverb");
    const fx::EffectDescriptor* longDesc = reg.find("multiDelay");
    REQUIRE(openDesc != nullptr);
    REQUIRE(fadeDesc != nullptr);
    REQUIRE(longDesc != nullptr);
    REQUIRE(openDesc->shell.gateMode == static_cast<std::uint8_t>(fx::GateMode::Open));
    REQUIRE(fadeDesc->shell.gateMode == static_cast<std::uint8_t>(fx::GateMode::InputFade));
    REQUIRE(longDesc->shell.gateMode == static_cast<std::uint8_t>(fx::GateMode::InputFade));

    for (double fs : kRates)
    {
        {
            const fx::EffectDescriptor* types[] = {openDesc};
            fx::FxProcessor proc;
            proc.build(fx::SlotKind::Insert, types, fx::Instances::AllTypes);
            REQUIRE(proc.prepare(fs, N));
            proc.requestType(0);
            const int got = proc.tailHoldoutBlocks();
            const int want = expectedOpenBlocks(fs);
            CHECK(got == want);
            if (fs == 44100.0)
                CHECK(got == 16);
            if (fs == 48000.0)
                CHECK(got == 18);
        }
        {
            const fx::EffectDescriptor* types[] = {fadeDesc};
            fx::FxProcessor proc;
            proc.build(fx::SlotKind::Insert, types, fx::Instances::AllTypes);
            REQUIRE(proc.prepare(fs, N));
            proc.requestType(0);
            const int got = proc.tailHoldoutBlocks();
            const int want = expectedTailBlocks(fadeDesc->tailSeconds, fs);
            CHECK(got == want);
            CHECK(got >= 16);
            const double exact = static_cast<double>(fadeDesc->tailSeconds) * fs / static_cast<double>(N);
            CHECK(static_cast<double>(got) >= exact);
            CHECK(static_cast<double>(got) < exact + 1.0);
            if (fs == 44100.0)
                CHECK(got == 1723);
            if (fs == 48000.0)
                CHECK(got == 1875);
        }
        {
            const fx::EffectDescriptor* types[] = {longDesc};
            fx::FxProcessor proc;
            proc.build(fx::SlotKind::Send, types, fx::Instances::AllTypes);
            REQUIRE(proc.prepare(fs, N));
            proc.requestType(0);
            const int got = proc.tailHoldoutBlocks();
            const int want = expectedTailBlocks(longDesc->tailSeconds, fs);
            CHECK(got == want);
            CHECK(got >= 16);
            const double exact = static_cast<double>(longDesc->tailSeconds) * fs / static_cast<double>(N);
            CHECK(static_cast<double>(got) >= exact);
            CHECK(static_cast<double>(got) < exact + 1.0);
            if (fs == 44100.0)
                CHECK(got == 3101);
            if (fs == 48000.0)
                CHECK(got == 3375);
        }
        {
            fx::EffectDescriptor synth = *fadeDesc;
            synth.tailSeconds = 0.025f;
            synth.shell.gateMode = static_cast<std::uint8_t>(fx::GateMode::InputFade);
            const fx::EffectDescriptor* types[] = {&synth};
            fx::FxProcessor proc;
            proc.build(fx::SlotKind::Insert, types, fx::Instances::AllTypes);
            REQUIRE(proc.prepare(fs, N));
            proc.requestType(0);
            const int got = proc.tailHoldoutBlocks();
            const int want = expectedTailBlocks(0.025f, fs);
            CHECK(got == want);
            if (fs == 44100.0)
                CHECK(got == 18);
            if (fs == 48000.0)
                CHECK(got == 19);
        }
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b1.sweep: 24 stock effects stay finite over impulse silence and hostile knobs at 44.1k and 48k",
          "[b1][fx]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    const auto& reg = fx::EffectRegistry::builtin();
    CHECK(reg.all().size() == 24);
    REQUIRE(reg.all().size() == 24);

    for (double fs : kRates)
    {
        for (const auto& d : reg.all())
        {
            auto inst = d.create();
            REQUIRE(inst != nullptr);
            inst->prepare(fs, N);
            const fx::EffectParamSet* set = fx::effectParams(d.id);
            for (float hostile : kHostiles)
            {
                for (int k = 0; k < base::kKnobs; ++k)
                {
                    float guarded = hostile;
                    if (set != nullptr)
                    {
                        const fx::EffectParamDef* def = fx::paramByK(*set, k);
                        if (def != nullptr)
                            guarded = fx::convertSync(hostile, def->family, false, 120.0);
                    }
                    if (! std::isfinite(guarded))
                        guarded = 0.0f;
                    if (guarded < 0.0f)
                        guarded = 0.0f;
                    if (guarded > 1.0f)
                        guarded = 1.0f;
                    inst->setParam(k, guarded);
                }
                inst->reset();
                alignas(16) float l[N], r[N];
                for (int i = 0; i < N; ++i)
                {
                    l[i] = (i == 0) ? 1.0f : 0.0f;
                    r[i] = (i == 0) ? 1.0f : 0.0f;
                }
                const fx::ProcessContext ctx = fxtest::context(fs, 120.0);
                bool impulseFinite = true;
                bool silenceFinite = true;
                {
                    base::rt::ScopedRealtimeThread rt;
                    inst->process(l, r, ctx);
                    if (! allFinite(l, r, N))
                        impulseFinite = false;
                    for (int b = 0; b < 4; ++b)
                    {
                        for (int i = 0; i < N; ++i)
                        {
                            l[i] = 0.0f;
                            r[i] = 0.0f;
                        }
                        inst->process(l, r, ctx);
                        if (! allFinite(l, r, N))
                            silenceFinite = false;
                    }
                }
                CHECK(impulseFinite);
                CHECK(silenceFinite);
            }
            // Hostile knobs driven end to end through the shell clamp (FX-057): the shell
            // sanitizes NaN/Inf/out-of-range to finite [0..1] before the effect observes them,
            // so raw non-finite values never reach the DSP inner loops.
            {
                fx::SlotKind kind = fx::SlotKind::Insert;
                if (! fx::allows(d.slots, kind))
                    kind = fx::SlotKind::Send;
                if (! fx::allows(d.slots, kind))
                    kind = fx::SlotKind::Master;
                auto shellInst = d.create();
                REQUIRE(shellInst != nullptr);
                shellInst->prepare(fs, N);
                alignas(16) float scL[N]{}, scR[N]{};
                fx::FxShell shell;
                shell.prepare(*shellInst, d.shell, fs, kind, scL, scR);
                for (float hostile : kHostiles)
                {
                    for (int k = 0; k < base::kKnobs; ++k)
                        shell.setParam(k, hostile);
                    shell.activate(false);
                    alignas(16) float l[N], r[N];
                    for (int i = 0; i < N; ++i)
                    {
                        l[i] = (i == 0) ? 0.9f : 0.0f;
                        r[i] = (i == 0) ? -0.9f : 0.0f;
                    }
                    const fx::ProcessContext ctx = fxtest::context(fs, 120.0);
                    bool shellFinite = true;
                    {
                        base::rt::ScopedRealtimeThread rt;
                        shell.process(l, r, ctx);
                        if (! allFinite(l, r, N))
                            shellFinite = false;
                        for (int i = 0; i < N; ++i)
                        {
                            l[i] = 0.0f;
                            r[i] = 0.0f;
                        }
                        shell.process(l, r, ctx);
                        if (! allFinite(l, r, N))
                            shellFinite = false;
                    }
                    CHECK(shellFinite);
                }
            }
            inst->reset();
        }
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b1.float32: ducker compressor multidelay masterlimiter studiocomp stay finite and bit-parity",
          "[b1][fx]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    const std::array<std::string_view, 5> ids = {"ducker", "compressor", "multiDelay", "masterLimiter",
                                                "studioComp"};
    constexpr int kBlocks = 8;

    std::vector<float> input(static_cast<std::size_t>(kBlocks * N));
    for (int b = 0; b < kBlocks; ++b)
    {
        for (int i = 0; i < N; ++i)
        {
            const int n = b * N + i;
            const double t = static_cast<double>(n);
            float s = 0.0f;
            if (n == 0)
                s = 0.9f;
            else
                s = 0.25f * static_cast<float>(std::sin(6.283185307179586 * 440.0 * t / 44100.0));
            input[static_cast<std::size_t>(n)] = s;
        }
    }

    for (double fs : kRates)
    {
        for (std::string_view id : ids)
        {
            const fx::EffectDescriptor* desc = fx::EffectRegistry::builtin().find(id);
            REQUIRE(desc != nullptr);
            auto a = desc->create();
            auto b = desc->create();
            REQUIRE(a != nullptr);
            REQUIRE(b != nullptr);
            a->prepare(fs, N);
            b->prepare(fs, N);
            for (int k = 0; k < base::kKnobs; ++k)
            {
                a->setParam(k, 0.5f);
                b->setParam(k, 0.5f);
            }
            a->setParam(0, 0.7f);
            b->setParam(0, 0.7f);
            a->reset();
            b->reset();

            std::vector<float> outAL(static_cast<std::size_t>(kBlocks * N));
            std::vector<float> outAR(static_cast<std::size_t>(kBlocks * N));
            std::vector<float> outBL(static_cast<std::size_t>(kBlocks * N));
            std::vector<float> outBR(static_cast<std::size_t>(kBlocks * N));
            alignas(16) float l[N], r[N];
            const fx::ProcessContext ctxA = fxtest::context(fs, 120.0);
            bool finiteA = true;
            bool finiteB = true;
            {
                base::rt::ScopedRealtimeThread rt;
                for (int blk = 0; blk < kBlocks; ++blk)
                {
                    std::memcpy(l, input.data() + blk * N, sizeof(l));
                    std::memcpy(r, input.data() + blk * N, sizeof(r));
                    a->process(l, r, ctxA);
                    if (! allFinite(l, r, N))
                        finiteA = false;
                    std::memcpy(outAL.data() + blk * N, l, sizeof(l));
                    std::memcpy(outAR.data() + blk * N, r, sizeof(r));
                }
                for (int blk = 0; blk < kBlocks; ++blk)
                {
                    std::memcpy(l, input.data() + blk * N, sizeof(l));
                    std::memcpy(r, input.data() + blk * N, sizeof(r));
                    b->process(l, r, ctxA);
                    if (! allFinite(l, r, N))
                        finiteB = false;
                    std::memcpy(outBL.data() + blk * N, l, sizeof(l));
                    std::memcpy(outBR.data() + blk * N, r, sizeof(r));
                }
            }
            CHECK(finiteA);
            CHECK(finiteB);
            CHECK(outAL == outBL);
            CHECK(outAR == outBR);
            CHECK(std::memcmp(outAL.data(), outBL.data(), outAL.size() * sizeof(float)) == 0);
            CHECK(std::memcmp(outAR.data(), outBR.data(), outAR.size() * sizeof(float)) == 0);
        }
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}
