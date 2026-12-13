// The effect contract, run for every registered effect × supported slot ×
// 44.1/48/96 kHz: no allocation after prepare (APP_RT_CHECKS aborts), kClearState + reset is bit-equal to a fresh
// instance, no NaN/Inf from ±1 noise at parameters 0, 1 and seeded random, declared latency = measured impulse delay,
// deterministic, parameter ids resolve (insert ParamSpecs lockable, bus ones not), bytes per instance reported.
// A new effect is picked up from the registry with no edit here.
#include "unit/fx/FxTestUtil.h"

#include "base/rt/RealtimeContract.h"
#include "fx/FxProcessor.h"
#include "fx/FxShell.h"
#include "fx/effects/GainTest.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <random>
#include <vector>

using namespace ::fx;

namespace
{
constexpr int N = base::kBlockFrames;
constexpr std::string_view kAllFlags[] = {kTestEffectFlag, "fx.tremolo"};

std::vector<float> run(EffectBase& e, const std::vector<float>& inL, const std::vector<float>& inR, double fs)
{
    const int blocks = static_cast<int>(inL.size()) / N;
    std::vector<float> out(inL.size() * 2);
    ProcessContext ctx{fs, 120.0, true, 0u, {}, 0};
    ctx.triggerOffset.fill(-1);
    alignas(16) float l[N], r[N];
    base::rt::ScopedRealtimeThread rt;
    for (int b = 0; b < blocks; ++b)
    {
        std::memcpy(l, inL.data() + b * N, sizeof l);
        std::memcpy(r, inR.data() + b * N, sizeof r);
        e.process(l, r, ctx);
        std::memcpy(out.data() + 2 * b * N, l, sizeof l);
        std::memcpy(out.data() + (2 * b + 1) * N, r, sizeof r);
    }
    return out;
}

std::vector<float> noise(int n, unsigned seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> d(-1.0f, 1.0f);
    std::vector<float> v(static_cast<std::size_t>(n));
    for (auto& x : v)
        x = d(rng);
    return v;
}

bool finite(const std::vector<float>& v)
{
    for (float x : v)
        if (! std::isfinite(x))
            return false;
    return true;
}

void setAll(EffectBase& e, float v)
{
    for (int k = 0; k < 6; ++k)
        e.setParam(k, v);
}
} // namespace

TEST_CASE("fx.contract: every registered effect in every slot kind and sample rate", "[fx][contract]")
{
    const auto& reg = EffectRegistry::builtin();
    REQUIRE(reg.find("none") != nullptr);
    REQUIRE(reg.find("gainTest") != nullptr);
    const auto ids = fxtest::builtinIds();
    for (const auto& d : reg.all())
    {
        INFO("effect " << d.id);
        CHECK(validateDescriptor(d, ids).empty());
        for (auto kind : {SlotKind::Insert, SlotKind::Send, SlotKind::Master})
        {
            if (! allows(d.slots, kind))
                continue;
            for (auto prefix : slotPrefixes(kind)) // ParamSpecs resolve; inserts lockable, buses not (FX-078/094)
                for (auto p : d.params)
                    if (! p.empty())
                    {
                        const auto* s = fxtest::rows().find(slotParamId(prefix, p));
                        REQUIRE(s != nullptr);
                        CHECK(s->lockable == (kind == SlotKind::Insert));
                    }
            for (double fs : {44100.0, 48000.0, 96000.0})
            {
                INFO("fs " << fs);
                const std::size_t heap0 = fxtest::heapInUse();
                auto fresh = d.create();
                auto e = d.create();
                fresh->prepare(fs, N);
                e->prepare(fs, N);
                const std::size_t bytes = (fxtest::heapInUse() - heap0) / 2;
                std::printf("fx.contract: %s %s %.0f Hz: %zu bytes per instance\n", std::string(d.id).c_str(),
                            kind == SlotKind::Insert ? "insert" : (kind == SlotKind::Send ? "send" : "master"), fs,
                            bytes);
                const int blocks = 32;
                const auto inL = noise(blocks * N, 1), inR = noise(blocks * N, 2);
                // no NaN/Inf at 0, 1 and random parameters (each run under the RT check)
                for (float v : {0.0f, 1.0f})
                {
                    setAll(*e, v);
                    CHECK(finite(run(*e, inL, inR, fs)));
                }
                std::mt19937 rng(7);
                std::uniform_real_distribution<float> u(0.0f, 1.0f);
                for (int k = 0; k < 6; ++k)
                    e->setParam(k, u(rng));
                CHECK(finite(run(*e, inL, inR, fs)));
                // kClearState + reset = a fresh instance (same parameters)
                setAll(*e, 0.5f);
                setAll(*fresh, 0.5f);
                e->setOption(kClearState, 1);
                setAll(*e, 0.5f);
                e->reset();
                fresh->reset();
                const auto a = run(*e, inL, inR, fs), b = run(*fresh, inL, inR, fs);
                CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0); // deterministic too
                // declared latency = measured: first output sample of an impulse at its declared position
                auto lat = d.create();
                lat->prepare(fs, N);
                setAll(*lat, 0.5f);
                lat->reset();
                std::vector<float> imp(static_cast<std::size_t>(8 * N), 0.0f);
                imp[0] = 1.0f;
                const auto y = run(*lat, imp, imp, fs);
                int first = -1;
                for (int i = 0; i < 8 * N && first < 0; ++i)
                {
                    const int blk = i / N, off = i % N;
                    if (y[static_cast<std::size_t>(2 * blk * N + off)] != 0.0f)
                        first = i;
                }
                // The delays and the reverb (their mix laws, FX-624/828): the wet signal is an echo by design, so the
                // impulse appears at the effect's delay (beyond these 8 blocks at 0.5), never before the latency.
                // VINTAGE PITCH likewise: its wet path is a ≥ 15 ms read delay, and its converters hiss, so the wet
                // output is never digital silence (the first non-zero sample is noise, not the impulse).
                const auto law = static_cast<MixLaw>(d.shell.mixLaw);
                if (law == MixLaw::DelayPiecewise || law == MixLaw::ReverbPiecewise || d.id == "vpitch")
                    CHECK((first < 0 || first >= lat->latencySamples()));
                else
                    CHECK(first == lat->latencySamples());
            }
        }
    }
}

TEST_CASE("fx.contract: the registry lists, flags and validation (FX-040, UID-207/831)", "[fx][contract]")
{
    EffectRegistry r;
    auto desc = [](std::string_view id, std::uint8_t slots, std::string_view flag = {})
    {
        return EffectDescriptor{.id = id,
                                .name = "X",
                                .slots = slots,
                                .params = {},
                                .options = {},
                                .visual = {},
                                .shell = {},
                                .create = &fx::make<effects::GainTest>,
                                .featureFlag = flag};
    };
    // registration order deliberately scrambled
    CHECK(r.add(desc("phaser", kAllSlotKinds)));
    CHECK(r.add(desc("zeta", kAllSlotKinds)));
    CHECK(r.add(desc("reverb", 2 | 4)));
    CHECK(r.add(desc("ducker", 1)));
    CHECK(r.add(desc("chorus", kAllSlotKinds)));
    CHECK(r.add(desc("alpha", 1, "fx.tremolo")));
    CHECK(r.add(desc("delayBus", 2 | 4)));
    CHECK_FALSE(r.add(desc("chorus", 1))); // duplicate
    auto names = [](const std::vector<const EffectDescriptor*>& v)
    {
        std::string s;
        for (const auto* d : v)
            s += std::string(d->id) + " ";
        return s;
    };
    CHECK(names(listFor(r, SlotKind::Insert)) == "chorus phaser ducker zeta ");
    CHECK(names(listFor(r, SlotKind::Insert, kAllFlags)) == "chorus phaser ducker alpha zeta ");
    CHECK(names(listFor(r, SlotKind::Send)) == "delayBus reverb chorus phaser zeta ");
    CHECK(names(listFor(r, SlotKind::Master)) == "delayBus reverb chorus phaser zeta ");
    const auto errs = validate(r, {});
    CHECK(errs.size() >= 1); // the duplicate, and "no parameter and no option" for each
    CHECK(errs.front().find("duplicate") != std::string::npos);
    CHECK(slotParamId("fx2", "fx.tremolo.rate") == "fx2.tremolo.rate");
    CHECK(slotParamId("send", "tremolo.rate").empty());
    // the built-in registry validates against the built-in ParamSpecs
    CHECK(validate(EffectRegistry::builtin(), fxtest::builtinIds()).empty());
    // SELECT FX never lists the test effects (no flag given); the real effects are listed once registered
    for (const auto* d : listFor(EffectRegistry::builtin(), SlotKind::Insert))
        CHECK(d->featureFlag != kTestEffectFlag);
}

TEST_CASE("fx.contract: FxShell non-finite signal & sidechain sanitizing + 32-block clean recovery",
          "[fx][contract][fuzz]")
{
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();

    const auto& reg = EffectRegistry::builtin();
    const double fs = 48000.0;
    const auto cleanAudio = noise(32 * N, 12345u);
    const auto cleanSc = noise(32 * N, 54321u);

    for (const auto& d : reg.all())
    {
        if (d.id == "none")
            continue;

        for (auto kind : {SlotKind::Insert, SlotKind::Send, SlotKind::Master})
        {
            if (! allows(d.slots, kind))
                continue;

            INFO("effect=" << d.id << " slot=" << static_cast<int>(kind));
            auto e = d.create();
            e->prepare(fs, N);

            alignas(16) float scL[N]{}, scR[N]{};
            FxShell shell;
            shell.prepare(*e, d.shell, fs, kind, scL, scR);
            for (int k = 0; k < 6; ++k)
                shell.setParam(k, 0.5f);
            shell.setParam(5, 0.75f); // mix active
            shell.activate(false);

            alignas(16) float l[N], r[N], sideL[N], sideR[N];
            ProcessContext ctx = fxtest::context(fs, 120.0);
            ctx.transportRunning = true;

            int latchedBlocks = 0;
            bool poisonedOutFinite = true;
            bool shellMixFinite = true;
            bool telemetryFinite = true;
            {
                base::rt::ScopedRealtimeThread rt;

                // 1. Settle shell fade-in with clean audio
                for (int b = 0; b < 8; ++b)
                {
                    std::fill(std::begin(l), std::end(l), 0.1f);
                    std::fill(std::begin(r), std::end(r), -0.1f);
                    std::fill(std::begin(sideL), std::end(sideL), 0.1f);
                    std::fill(std::begin(sideR), std::end(sideR), -0.1f);
                    ctx.sidechainL = sideL;
                    ctx.sidechainR = sideR;
                    shell.process(l, r, ctx);
                }

                // 2. Feed poisoned block: NaN, +Inf, -Inf in BOTH signal and sidechain
                for (int i = 0; i < N; ++i)
                {
                    const float bad = (i % 3 == 0) ? qnan : ((i % 3 == 1) ? pinf : ninf);
                    l[i] = bad;
                    r[i] = -bad;
                    sideL[i] = (i % 3 == 0) ? pinf : ((i % 3 == 1) ? ninf : qnan);
                    sideR[i] = bad;
                }
                ctx.sidechainL = sideL;
                ctx.sidechainR = sideR;
                shell.process(l, r, ctx);
                for (int i = 0; i < N; ++i)
                {
                    if (! std::isfinite(l[i]) || ! std::isfinite(r[i]))
                        poisonedOutFinite = false;
                }

                // 3. Run 32 clean recovery blocks -> zero latched blocks, all samples & telemetry finite
                for (int b = 0; b < 32; ++b)
                {
                    const std::size_t off = static_cast<std::size_t>(b * N);
                    std::memcpy(l, cleanAudio.data() + off, sizeof(l));
                    std::memcpy(r, cleanAudio.data() + off, sizeof(r));
                    std::memcpy(sideL, cleanSc.data() + off, sizeof(sideL));
                    std::memcpy(sideR, cleanSc.data() + off, sizeof(sideR));
                    ctx.sidechainL = sideL;
                    ctx.sidechainR = sideR;
                    shell.process(l, r, ctx);

                    bool blockOk = true;
                    for (int i = 0; i < N; ++i)
                    {
                        if (! std::isfinite(l[i]) || ! std::isfinite(r[i]))
                            blockOk = false;
                    }
                    if (! blockOk)
                        ++latchedBlocks;

                    if (! std::isfinite(shell.dry()) || ! std::isfinite(shell.wet()))
                        shellMixFinite = false;

                    for (int t = 0; t <= 5; ++t)
                        if (! std::isfinite(e->telemetry(t)))
                            telemetryFinite = false;
                    if (! std::isfinite(e->telemetry(kTelemetryDry)) || ! std::isfinite(e->telemetry(kTelemetryWet)))
                        telemetryFinite = false;
                }
            }
#if APP_RT_CHECKS
            CHECK(base::rt::violationCount() == 0);
#endif
            CHECK(poisonedOutFinite);
            CHECK(latchedBlocks == 0);
            CHECK(shellMixFinite);
            CHECK(telemetryFinite);
        }
    }
}

TEST_CASE("fx.contract: FxShell EffectDefined sanitizes NaN/Inf dry and wet telemetry", "[fx][contract][fuzz]")
{
    struct NonFiniteMixEffect final : EffectBase
    {
        void prepare(double, int) override {}
        void reset() noexcept override {}
        void setParam(int, float) noexcept override {}
        void process(float* left, float* right, const ProcessContext&) noexcept override
        {
            for (int i = 0; i < N; ++i)
            {
                left[i] *= 0.5f;
                right[i] *= 0.5f;
            }
        }
        float telemetry(int which) const noexcept override
        {
            if (which == kTelemetryDry)
                return std::numeric_limits<float>::quiet_NaN();
            if (which == kTelemetryWet)
                return std::numeric_limits<float>::infinity();
            return 0.0f;
        }
    };

    const double fs = 48000.0;
    NonFiniteMixEffect effect;
    effect.prepare(fs, N);

    ShellPolicy policy{};
    policy.gateMode = static_cast<std::uint8_t>(GateMode::Open);
    policy.mixLaw = static_cast<std::uint8_t>(MixLaw::EffectDefined);

    alignas(16) float scL[N]{}, scR[N]{};
    FxShell shell;
    shell.prepare(effect, policy, fs, SlotKind::Insert, scL, scR);
    shell.activate(false);

    alignas(16) float l[N], r[N];
    const auto clean = noise(N, 777u);
    const ProcessContext ctx = fxtest::context(fs, 120.0);
    bool audioFinite = true;
    {
        base::rt::ScopedRealtimeThread rt;
        std::memcpy(l, clean.data(), sizeof(l));
        std::memcpy(r, clean.data(), sizeof(r));
        shell.process(l, r, ctx);
        for (int i = 0; i < N; ++i)
        {
            if (! std::isfinite(l[i]) || ! std::isfinite(r[i]))
                audioFinite = false;
        }
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
    CHECK(std::isfinite(shell.dry()));
    CHECK(std::isfinite(shell.wet()));
    CHECK(audioFinite);
}

TEST_CASE("fx.contract: FxProcessor fused non-finite plus peak scan recovers with metered off and on",
          "[fx][contract][peak]")
{
    const double fs = 48000.0;
    const auto ctx = fxtest::context(fs, 120.0);
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();

    for (bool metered : {false, true})
    {
        INFO("metered=" << metered);
        const auto* desc = EffectRegistry::builtin().find("gainTest");
        REQUIRE(desc != nullptr);
        const EffectDescriptor* types[] = {desc};
        FxProcessor proc;
        proc.build(SlotKind::Insert, types, Instances::AllTypes);
        REQUIRE(proc.prepare(fs, N));
        proc.setMetered(metered);
        proc.requestType(0);
        // Unity gain (GainTest param 0 -> index 100) and full wet mix (param 5).
        proc.setParam(0, 0, 100.0f / 127.0f);
        proc.setParam(0, 5, 1.0f);

        alignas(16) float l[N], r[N];
        {
            base::rt::ScopedRealtimeThread rt;
            for (int b = 0; b < 8; ++b)
            {
                std::fill(std::begin(l), std::end(l), 0.10f);
                std::fill(std::begin(r), std::end(r), 0.10f);
                proc.process(l, r, ctx);
            }
        }
        REQUIRE(proc.shell(0)->settledRunning());

        bool poisonFinite = true;
        {
            base::rt::ScopedRealtimeThread rt;
            for (int i = 0; i < N; ++i)
            {
                const float bad = (i % 3 == 0) ? qnan : ((i % 3 == 1) ? pinf : ninf);
                l[i] = bad;
                r[i] = -bad;
            }
            proc.process(l, r, ctx);
            for (int i = 0; i < N; ++i)
            {
                if (! std::isfinite(l[i]) || ! std::isfinite(r[i]))
                    poisonFinite = false;
            }
        }
        CHECK(poisonFinite);
        if (metered)
        {
            CHECK(std::isfinite(proc.inPeak()));
            CHECK(std::isfinite(proc.outPeak()));
        }

        bool recoveryFinite = true;
        {
            base::rt::ScopedRealtimeThread rt;
            for (int b = 0; b < 8; ++b)
            {
                std::fill(std::begin(l), std::end(l), 0.25f);
                std::fill(std::begin(r), std::end(r), 0.25f);
                proc.process(l, r, ctx);
                for (int i = 0; i < N; ++i)
                {
                    if (! std::isfinite(l[i]) || ! std::isfinite(r[i]))
                        recoveryFinite = false;
                }
            }
        }
        CHECK(recoveryFinite);

        if (metered)
        {
            float gotInPeak = 0.0f;
            float gotOutPeak = 0.0f;
            float gotL0 = 0.0f;
            {
                base::rt::ScopedRealtimeThread rt;
                for (int i = 0; i < N; ++i)
                {
                    const float smp = 0.40f * std::sin(6.2831853f * 1000.0f * static_cast<float>(i) / static_cast<float>(fs));
                    l[i] = smp;
                    r[i] = smp;
                }
                proc.process(l, r, ctx);
                gotL0 = l[0];
            }
            gotInPeak = proc.inPeak();
            gotOutPeak = proc.outPeak();
            CHECK(gotInPeak == Catch::Approx(0.40f).margin(1e-5f));
            CHECK(gotOutPeak == Catch::Approx(0.40f).margin(1e-5f));
            CHECK(std::isfinite(gotL0));
        }
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
}
