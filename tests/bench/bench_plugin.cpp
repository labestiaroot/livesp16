// CLAP host benches (plan §16 P10 "HIL: example synth on the unit within budget"). Budgets are Cortex-A9 cycles per
// 64-frame block, set here for the PLUGIN track (no plan figure yet): the unit measures them (`bench_plugin 2`
// enforces), a host run ranks and guards regressions only.
//
//   plugin_asleep            an active instance with nothing to do (the common case of an idle PLUGIN track)
//   plugin_host_one_voice    the host's own cost: the behaviour fixture (a trivial voice) with one held note
//   plugin_example_8_voices  the SDK example synth with all 8 voices sounding
#include "bench/harness/Bench.h"

#include "base/rt/RealtimeContract.h"
#include "engine/BlockContext.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/Instance.h"

#include <array>
#include <memory>
#include <string>

namespace
{
using plugin::clap::Instance;

struct Hosted
{
    plugin::clap::DsoRegistry reg;
    std::unique_ptr<Instance> inst;
    engine::BlockContext ctx {};
    alignas(16) std::array<float, engine::kBlockFrames> l {}, r {};

    Hosted(const char* file, const char* id)
    {
        auto made = Instance::create(reg, std::string(CLAP_FIXTURE_DIR) + "/" + file, id, plugin::clap::Role::Instrument);
        if (made && made.value()->activate(44100.0))
            inst = std::move(made.value());
    }
    void notes(int count)
    {
        for (int k = 0; k < count; ++k)
        {
            engine::notes::NoteEvent e;
            e.kind = engine::notes::NoteKind::On;
            e.semitones = static_cast<std::int8_t>(k * 3 - 12);
            e.key = static_cast<std::uint8_t>(60 + e.semitones);
            e.velocity = 100;
            e.noteId = k + 1;
            inst->pushNote(e);
        }
    }
    void block()
    {
        inst->process(ctx, nullptr, nullptr, l.data(), r.data());
        bench::doNotOptimize(l[7]);
    }
    // Timed on a thread marked real-time (APP_RT_CHECKS aborts on an allocation there); set-up is not.
    template <typename Fn>
    void timed(Fn&& fn)
    {
        base::rt::ScopedRealtimeThread rt;
        fn();
        for (int k = 0; k < 4 && ! inst->detach(); ++k)
            block(); // stop_processing on this "audio" thread before the instance goes
    }
};
} // namespace

BENCH(plugin_asleep, 300)
{
    Hosted h("sp16_example_synth.clap", "org.freesp16.example-synth");
    if (! h.inst)
        return;
    h.timed([&] { state.run([&] { h.block(); }); });
}

BENCH(plugin_host_one_voice, 6000)
{
    Hosted h("clap_behaviour_fixture.clap", "test.synth.clap");
    if (! h.inst)
        return;
    h.timed([&] {
        h.notes(1);
        state.run([&] { h.block(); });
    });
}

BENCH(plugin_example_8_voices, 90000)
{
    Hosted h("sp16_example_synth.clap", "org.freesp16.example-synth");
    if (! h.inst)
        return;
    h.timed([&] {
        h.notes(8);
        state.run([&] { h.block(); });
    });
}
