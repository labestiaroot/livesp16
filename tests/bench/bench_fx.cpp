// Effect benches (plan §16 P5: "per-effect cycle budgets on armel"), ported from v1 tests/bench/bench_fx.cpp and
// tests/bench/fx/*.cpp. Budgets are Cortex-A9 cycles per 64-frame stereo block (v1's, from the device budget table);
// the unit measures them (HIL: `bench_fx 2` enforces), a host or qemu-arm run ranks and guards regressions only.
//
//   bench_fx_kernel_*        the DSP kit kernels, one 64-frame stereo block
//   fx_<id>                  every registered effect alone (EffectBase::process), mid-range knobs, a moving signal
//   fx_<id>_<slot>           the same effect through its FxProcessor in each slot kind it allows (shell included):
//                            the 9× envelope of v1 (insert / master ≤ 8 k, Send Delay ≤ 12 k, Reverb ≤ 40 k)
//   fx_reverb_16             16 Reverb instances (the worst case a scene can ask: not reachable, one Send slot), ref.
//   fx_delay[Bus]_<mode>_sweep  the delays with TIME turning every block, DIGITAL or TAPE (v1's, tests/bench/fx/)
//   fx_bank_idle             the engine's FX slot bank with every slot Off (the common case)
#include "bench/harness/Bench.h"

#include "dsp/DelayLine.h"
#include "dsp/Filters.h"
#include "dsp/Oscillator.h"
#include "dsp/Vec.h"
#include "engine/fx/FxSlotBank.h"
#include "fx/EffectRegistry.h"
#include "fx/FxProcessor.h"
#include "fx/effects/InsertDelay.h"
#include "fx/effects/SendDelay.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace
{
constexpr int N = 64;

struct Buffers
{
    alignas(16) float l[N];
    alignas(16) float r[N];
    alignas(16) float cl[N];
    alignas(16) float cr[N];
    Buffers()
    {
        for (int i = 0; i < N; ++i)
        {
            l[i] = 0.5f * std::sin(0.1f * static_cast<float>(i));
            r[i] = 0.4f * std::cos(0.07f * static_cast<float>(i));
            cl[i] = 0.3f * std::sin(0.2f * static_cast<float>(i));
            cr[i] = 0.2f * std::cos(0.3f * static_cast<float>(i));
        }
    }
};

// 8 blocks of a signal whose level alternates across −30 dBFS every 4 blocks (dynamics run attack and release).
struct Signal
{
    static constexpr int kBlocks = 8;
    alignas(16) float l[kBlocks][N];
    alignas(16) float r[kBlocks][N];
    Signal()
    {
        for (int b = 0; b < kBlocks; ++b)
            for (int i = 0; i < N; ++i)
            {
                const float a = b < 4 ? 0.9f : 0.03f;
                const float t = static_cast<float>(b * N + i);
                l[b][i] = a * std::sin(0.071f * t);
                r[b][i] = a * std::cos(0.053f * t);
            }
    }
};

// v1's effect-alone budgets (tests/bench/fx/*.cpp); an effect not listed gets 8000.
double effectBudget(std::string_view id)
{
    struct Row
    {
        std::string_view id;
        double budget;
    };
    static constexpr Row kRows[] = {
        {"chorus", 10000},  {"vintagePitch", 40000}, {"lofi", 12000},   {"oscillator", 1500}, {"delay", 6000},
        {"ducker", 4000},   {"delayBus", 9000},      {"flanger", 10000}, {"filter", 9000},     {"phaser", 14000},
        {"eq2", 9000},      {"distortion", 14000},   {"reverb", 19000}, {"compressor", 8000}, {"gainTest", 1500},
    };
    for (const auto& r : kRows)
        if (r.id == id)
            return r.budget;
    return 8000;
}

::fx::ProcessContext context()
{
    ::fx::ProcessContext ctx {44100.0, 120.0, true, 0u, {}, 0};
    ctx.triggerOffset.fill(-1);
    ctx.triggerMask = 1u; // track 1 triggers every block (a Ducker on track 1 works every block)
    ctx.triggerOffset[0] = 7;
    return ctx;
}

const char* slotName(::fx::SlotKind k)
{
    return k == ::fx::SlotKind::Insert ? "insert" : (k == ::fx::SlotKind::Send ? "send" : "master");
}

// v1's delay sweeps (tests/bench/fx/delay.cpp, delayBus.cpp): its worst cases with TIME turning every block, so
// DIGITAL keeps crossfading taps and TAPE keeps its read head moving (and colours the loop). Insert Delay: 1000 ms,
// feedback 0.9, the hi-cut gliding. Send Delay: 4000 ms, spread 0.5, both filters gliding, the spread ramping every
// 256 blocks.
template <class E> void delaySweep(bench::State& state, bool tape)
{
    constexpr bool bus = std::is_same_v<E, ::fx::SendDelay>;
    alignas(16) float l[N], r[N], inL[N], inR[N];
    for (int i = 0; i < N; ++i) // the stimulus, copied in every block
    {
        inL[i] = 0.5f * std::sin(0.05f * static_cast<float>(i));
        inR[i] = 0.4f * std::cos(0.031f * static_cast<float>(i));
    }
    const auto ctx = context();
    auto e = std::make_unique<E>();
    e->prepare(44100.0, N);
    constexpr float kInsert[6] = {1.0f, 0.9f, 0.3f, 0.0f, 0.0f, 1.0f}, kBus[6] = {1.0f, 0.8f, 0.3f, 0.4f, 0.5f, 1.0f};
    for (int k = 0; k < 6; ++k)
        e->setParam(k, bus ? kBus[k] : kInsert[k]);
    e->setOption(E::kOptMode, tape ? 1 : 0);
    e->reset();
    int iter = 0;
    state.run([&] {
        ++iter;
        e->setParam(0, static_cast<float>(iter & 255) / 255.0f);
        if ((iter & 63) == 0)
        {
            e->setParam(2, (iter & 64) != 0 ? 0.8f : 0.3f);
            if (bus)
                e->setParam(3, (iter & 64) != 0 ? 0.1f : 0.4f);
        }
        if (bus && (iter & 255) == 0)
            e->setParam(4, (iter & 256) != 0 ? 0.6f : 0.5f);
        std::memcpy(l, inL, sizeof l);
        std::memcpy(r, inR, sizeof r);
        e->process(l, r, ctx);
        bench::doNotOptimize(l[3]);
    });
}
} // namespace

BENCH(bench_fx_kernel_mix, 200)
{
    Buffers b;
    state.run([&] {
        dsp::vec::mix(b.l, b.cl, 0.5f, 0.5f, N);
        dsp::vec::mix(b.r, b.cr, 0.5f, 0.5f, N);
        bench::doNotOptimize(b.l[3]);
    });
}

BENCH(bench_fx_kernel_hpf, 700)
{
    Buffers b;
    dsp::Hpf1 h;
    h.prepare(44100.0);
    h.setCutoff(10.0f);
    state.run([&] {
        h.process(b.l, b.r, N);
        bench::doNotOptimize(b.l[3]);
    });
}

BENCH(bench_fx_kernel_biquad, 900)
{
    Buffers b;
    dsp::Biquad2 q;
    q.setCoefs(dsp::BiquadCoefs::design(dsp::BiquadCoefs::Type::Peaking, 44100.0, 1000.0, 0.7, 3.0));
    state.run([&] {
        q.process(b.l, b.r, N);
        bench::doNotOptimize(b.l[3]);
    });
}

BENCH(bench_fx_kernel_svf, 1200)
{
    Buffers b;
    dsp::Svf s;
    s.setParams(44100.0, 1200.0, 0.9);
    state.run([&] {
        s.process(dsp::Svf::Mode::LowPass, b.l, b.r, N);
        bench::doNotOptimize(b.l[3]);
    });
}

BENCH(bench_fx_kernel_delay, 300)
{
    Buffers b;
    auto d = std::make_unique<dsp::DelayLine>();
    d->prepare(44100);
    d->hardClear();
    state.run([&] {
        d->readBlock(b.cl, b.cr, 1000, N);
        d->writeBlock(b.l, b.r, N);
        bench::doNotOptimize(b.cl[3]);
    });
}

BENCH(bench_fx_kernel_delay_frac, 1200)
{
    Buffers b;
    auto d = std::make_unique<dsp::DelayLine>();
    d->prepare(44100);
    d->hardClear();
    const float age = 1000.37f;
    state.run([&] {
        for (int i = 0; i < N; ++i)
            d->readLinear(age + 0.01f * static_cast<float>(i), b.cl[i], b.cr[i]);
        d->writeBlock(b.l, b.r, N);
        bench::doNotOptimize(b.cl[3]);
    });
}

BENCH(bench_fx_kernel_osc, 600)
{
    Buffers b;
    dsp::Oscillator o;
    o.setFrequency(44100.0, 3.7);
    state.run([&] {
        o.render(b.cl, N);
        bench::doNotOptimize(b.cl[3]);
    });
}

// Every registered effect, alone and through its processor in each slot kind (one line each).
BENCH(fx_effects_off_insert, 200)
{
    const auto& reg = ::fx::EffectRegistry::builtin();
    auto sig = std::make_unique<Signal>();
    const auto ctx = context();
    int timed = 0;
    for (const auto& d : reg.all())
    {
        {
            auto fx = d.create();
            fx->prepare(44100.0, N);
            for (int k = 0; k < 6; ++k)
                fx->setParam(k, 0.5f);
            fx->reset();
            alignas(16) float l[N], r[N];
            int b = 0;
            auto st = bench::makeState();
            st.run([&] {
                std::memcpy(l, sig->l[b], sizeof l);
                std::memcpy(r, sig->r[b], sizeof r);
                fx->process(l, r, ctx);
                b = (b + 1) % Signal::kBlocks;
                bench::doNotOptimize(l[5]);
            });
            const std::string name = "fx_" + std::string(d.id); // rt-ok: bench tool
            bench::record(st.result(name.c_str(), effectBudget(d.id)));
        }
        for (auto kind : {::fx::SlotKind::Insert, ::fx::SlotKind::Send, ::fx::SlotKind::Master})
        {
            if (! ::fx::allows(d.slots, kind))
                continue;
            const ::fx::EffectDescriptor* types[] = {&d};
            auto p = std::make_unique<::fx::FxProcessor>();
            p->build(kind, types);
            if (! p->prepare(44100.0, N))
                continue;
            for (int k = 0; k < 6; ++k)
                p->setParam(0, k, 0.5f);
            p->requestType(0);
            Buffers buf;
            for (int k = 0; k < 8; ++k)
                p->process(buf.l, buf.r, ctx);
            auto st = bench::makeState();
            st.run([&] {
                p->process(buf.l, buf.r, ctx);
                bench::doNotOptimize(buf.l[3]);
            });
            // v1's 9× envelope (Reverb ≤ 40 k, Send Delay ≤ 12 k, others ≤ 8 k), or the effect's own budget plus the
            // shell's share (HPF, mix, ramps ≈ 2 k) where that is larger (VINTAGE PITCH).
            const double envelope = d.id == "reverb" ? 40000.0 : (d.id == "delayBus" ? 12000.0 : 8000.0);
            const double budget = std::max(envelope, effectBudget(d.id) + 2000.0);
            const std::string name = "fx_" + std::string(d.id) + "_" + slotName(kind); // rt-ok: bench tool
            bench::record(st.result(name.c_str(), budget));
            ++timed;
        }
    }
    // The line of this BENCH itself: the count of processor benches as "measured" against budget 0 would read OVER;
    // time one Off processor instead (the idle path).
    const ::fx::EffectDescriptor* types[] = {&reg.all().front()};
    auto off = std::make_unique<::fx::FxProcessor>();
    off->build(::fx::SlotKind::Insert, types);
    off->prepare(44100.0, N);
    Buffers b;
    state.run([&] {
        off->process(b.l, b.r, ctx);
        bench::doNotOptimize(b.l[3]);
    });
    std::printf("BENCH fx_effects: %d processor benches above; the line below is an Off insert\n", timed);
}

BENCH(fx_delay_digital_sweep, 6000)
{
    delaySweep<::fx::InsertDelay>(state, false);
}

BENCH(fx_delay_tape_sweep, 6000)
{
    delaySweep<::fx::InsertDelay>(state, true);
}

BENCH(fx_delayBus_digital_sweep, 9000)
{
    delaySweep<::fx::SendDelay>(state, false);
}

BENCH(fx_delayBus_tape_sweep, 9000)
{
    delaySweep<::fx::SendDelay>(state, true);
}

BENCH(fx_bank_idle, 2000)
{
    auto bank = std::make_unique<engine::fxbank::FxSlotBank>();
    bank->build(::fx::EffectRegistry::builtin(), {});
    bank->prepare(44100.0, N);
    const auto ctx = context();
    state.run([&] {
        bank->beginBlock(ctx, false);
        bench::doNotOptimize(bank->insertIdle(0));
    });
}
