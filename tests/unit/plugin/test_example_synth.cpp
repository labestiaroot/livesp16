// The SDK's example synth (sdk/sp16-clap/example) hosted as a PLUGIN-track instrument: loaded from its .clap, played
// with sample-accurate notes and compared bit for bit against its SynthCore rendered directly, parameter edits,
// state save / restore (into a fresh instance too), the tail, and going to sleep once every voice has ended.
#include "PluginTestUtil.h"

#include "SynthCore.h"

#include <clap/ext/tail.h>

#include <catch_amalgamated.hpp>

#include <vector>

using plugin::clap::Instance;
using plugin::clap::NoteDialect;
using plugin::clap::Role;
using plugintest::Block;
using NK = engine::notes::NoteKind;

namespace
{
constexpr const char* kId = "org.freesp16.example-synth";

// What the plug-in's process() does with a block's CLAP note events, on the core directly.
struct Reference
{
    sp16example::SynthCore core;
    Reference() { core.reset(44100.0); }
    void block(std::initializer_list<engine::notes::NoteEvent> events, Block& out)
    {
        out = Block {};
        int frame = 0;
        for (const auto& e : events)
        {
            if (e.frame > frame)
                core.render(out.l.data(), out.r.data(), frame, e.frame);
            frame = std::max(frame, static_cast<int>(e.frame));
            if (e.kind == NK::On)
                core.noteOn(e.noteId, e.key, static_cast<float>(e.velocity / 127.0));
            else if (e.kind == NK::Off)
                core.noteOff(e.noteId, e.key);
        }
        core.render(out.l.data(), out.r.data(), frame, engine::kBlockFrames);
    }
};

struct Hosted : plugintest::Hosted
{
    Hosted() : plugintest::Hosted(plugintest::exampleSynth(), kId) {}
    using plugintest::Hosted::block;
};
bool same(const Block& a, const Block& b) { return plugintest::sameBlock(a, b); }
} // namespace

TEST_CASE("example synth: loads as a stereo instrument speaking the CLAP note dialect", "[plugin][sdk]")
{
    Hosted h;
    CHECK(h.inst->info().id == kId);
    CHECK(h.inst->info().instrument);
    CHECK(h.inst->noteDialect() == NoteDialect::Clap);
    CHECK(h.inst->acceptsMidi());
    CHECK(h.inst->ports().outChannels == 2);
    REQUIRE(h.inst->params().size() == sp16example::kParamCount);
    CHECK(h.inst->param(sp16example::Wave)->stepped());
    CHECK(h.inst->valueText(sp16example::Cutoff, 800.0) == "800 Hz");
    CHECK(h.inst->valueText(sp16example::Wave, 1.0) == "Square");
    CHECK(h.inst->value(sp16example::Release) == 200.0);
}

TEST_CASE("example synth: hosted output is bit-identical to its core, then it sleeps", "[plugin][sdk]")
{
    Hosted h;
    Reference ref;
    Block got, want;
    const auto on1 = plugintest::note(NK::On, 10, 60, 100, 1);
    const auto on2 = plugintest::note(NK::On, 37, 67, 64, 2);
    const auto off1 = plugintest::note(NK::Off, 5, 60, 0, 1);
    const auto off2 = plugintest::note(NK::Off, 50, 67, 0, 2);

    REQUIRE(h.block({on1, on2}, got));
    ref.block({on1, on2}, want);
    CHECK(same(got, want));
    CHECK(got.l[9] == 0.0f);
    CHECK(got.l[11] != 0.0f); // the note starts at its frame
    for (int k = 0; k < 20; ++k)
    {
        h.block({}, got);
        ref.block({}, want);
        REQUIRE(same(got, want));
    }
    h.block({off1}, got);
    ref.block({off1}, want);
    CHECK(same(got, want));

    // An edit lands at the start of the next block on both.
    REQUIRE(h.inst->setValue(sp16example::Cutoff, 800.0));
    h.block({off2}, got);
    ref.core.set(sp16example::Cutoff, 800.0);
    ref.block({off2}, want);
    CHECK(same(got, want));
    CHECK(h.inst->value(sp16example::Cutoff) == 800.0);

    // Release 200 ms ≈ 138 blocks; the plug-in returns SLEEP once no voice is left and the host stops it.
    int blocks = 0;
    while (h.inst->processingNow() && blocks < 400)
    {
        h.block({}, got);
        ref.block({}, want);
        REQUIRE(same(got, want));
        ++blocks;
    }
    CHECK_FALSE(h.inst->processingNow());
    CHECK(blocks > 130);
    CHECK_FALSE(ref.core.active());
    CHECK_FALSE(h.block({}, got));
    CHECK(h.inst->processErrors() == 0);
    CHECK(h.inst->hostThreadViolations() == 0);
    CHECK(h.inst->pluginThreadViolations() == 0);

    const auto* tail = static_cast<const clap_plugin_tail_t*>(h.inst->extension(CLAP_EXT_TAIL));
    REQUIRE(tail != nullptr);
    CHECK(tail->get(h.inst->plugin()) == 8821); // 200 ms of release at 44.1 kHz, rounded up
}

TEST_CASE("example synth: state saves, restores and recreates the sound", "[plugin][sdk][state]")
{
    Hosted a;
    REQUIRE(a.inst->setValue(sp16example::Wave, 2.0));
    REQUIRE(a.inst->setValue(sp16example::Cutoff, 2500.0));
    REQUIRE(a.inst->setValue(sp16example::Width, 1.0));
    Block got;
    a.block({}, got); // the edits reach the plug-in
    auto saved = a.inst->saveState();
    REQUIRE(saved);
    CHECK(saved.value().size() == 8 + 8 * sp16example::kParamCount);

    REQUIRE(a.inst->setValue(sp16example::Cutoff, 300.0));
    a.block({}, got);
    REQUIRE(a.inst->loadState(saved.value()));
    CHECK(a.inst->value(sp16example::Cutoff) == 2500.0);

    // A fresh instance restored from the bytes plays exactly what the first one plays.
    Hosted b;
    REQUIRE(b.inst->loadState(saved.value()));
    CHECK(b.inst->value(sp16example::Wave) == 2.0);
    Block ga, gb;
    const auto on = plugintest::note(NK::On, 3, 57, 90, 7);
    a.block({on}, ga);
    b.block({on}, gb);
    CHECK(same(ga, gb));
    CHECK(ga.peak() > 0.0f);

    // Garbage is refused and changes nothing.
    std::vector<std::byte> junk(12, std::byte {0x41});
    CHECK_FALSE(b.inst->loadState(junk));
    CHECK(b.inst->value(sp16example::Cutoff) == 2500.0);
}
