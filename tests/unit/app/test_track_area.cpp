// The Track area through app::UiRouter (app/views/track/): the screens' commands do the real model edits through the
// CommandBus (undoable) and the views follow the model — SEQUENCE, the FX slots / SELECT FX / effect knob keys,
// BROWSE (library tree, load to track, unload), MOTION, SET SLICE, LFO destinations, SELECT CH and the samples view.
// No shell (AppContext::host null): questions are answered with their affirmative button.
#include "app/EngineHost.h"
#include "app/SampleHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "base/threads/ThreadMap.h"
#include "domain/FxEdits.h"
#include "domain/ModelSlots.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "gui/core/Feeds.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/popups/FxSelectView.h"
#include "gui/screens/browse/BrowseView.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/sampling/SamplingView.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/popups/MidiChannelsView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "model/Project.h"
#include "params/Params.h"
#include "unit/services/FlacTestEncoder.h"

#include <catch_amalgamated.hpp>

#include <cfloat>
#include <climits>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

#if ! defined(_WIN32)
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace
{
struct Area
{
    edit::CommandBus bus;
    app::AppContext ctx;
    app::UiRouter router;
    explicit Area(app::SampleHost* samples = nullptr)
    {
        ctx.bus = &bus;
        ctx.samples = samples;
        app::registerTrackArea(router, ctx);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0, int c = 0) { return router.command({id, a, b, c}); }
    template <class T>
    const T* view(std::string_view name) const
    {
        return static_cast<const T*>(router.view(name));
    }
    model::Project& edit() { return const_cast<model::Project&>(bus.project()); } // test set-up only
};

void put32(std::ofstream& f, std::uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); }
void put16(std::ofstream& f, std::uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); }
void writeWav(const fs::path& file, int frames)
{
    std::ofstream f(file, std::ios::binary);
    f.write("RIFF", 4);
    put32(f, static_cast<std::uint32_t>(36 + frames * 2));
    f.write("WAVEfmt ", 8);
    put32(f, 16);
    put16(f, 1);
    put16(f, 1);
    put32(f, 44100);
    put32(f, 44100 * 2);
    put16(f, 2);
    put16(f, 16);
    f.write("data", 4);
    put32(f, static_cast<std::uint32_t>(frames * 2));
    for (int i = 0; i < frames; ++i)
        put16(f, static_cast<std::uint16_t>(static_cast<std::int16_t>(8000.0 * std::sin(i * 0.05))));
}

void writeFlac(const fs::path& file, int frames)
{
    flactest::FlacSpec spec;
    spec.sampleRate = 44100;
    spec.channels = 1;
    spec.bitsPerSample = 16;
    spec.blockSize = frames;
    spec.mode = flactest::SubframeMode::Fixed2;
    std::vector<std::int32_t> pcm(static_cast<std::size_t>(frames));
    for (int i = 0; i < frames; ++i)
        pcm[static_cast<std::size_t>(i)] = static_cast<std::int32_t>(8000.0 * std::sin(i * 0.05));
    const auto bytes = flactest::encodeFlac(spec, {pcm});
    std::ofstream f(file, std::ios::binary);
    f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

struct MessageHost final : gui::ScreenHost
{
    gui::ScreenSpec page {};
    gui::UiState ui;
    gui::EngineFeeds feeds_;
    gui::ParamSource* source = nullptr;
    std::optional<gui::MessageRequest> message;
    std::string toast;
    bool open(std::string_view) override { return false; }
    void back() override {}
    void home() override {}
    void selectTrack(int) override {}
    void bindStrip(const gui::StripSpec*) override {}
    using gui::ScreenHost::showToast;
    void showToast(std::string_view text) override { toast = text; }
    void showMessage(gui::MessageRequest m) override { message = std::move(m); }
    void dragColumn(int) override {}
    bool command(const gui::UiCommand&) override { return false; }
    const void* view(std::string_view) const override { return nullptr; }
    gui::UiState& state() override { return ui; }
    const gui::EngineFeeds& feeds() const override { return feeds_; }
    gui::ParamSource& values() override { return *source; }
    const gui::ScreenSpec& current() const override { return page; }
};
} // namespace

TEST_CASE("track area: SEQUENCE view and commands edit the current pattern", "[app][track]")
{
    Area a;
    auto& pat = a.edit().scenes[0].patterns[0];
    pat.cells[0][0].trig = model::Trig::Full;
    pat.cells[0][1].trig = model::Trig::Half;
    pat.cells[0][1].offset = 5;
    pat.setLock({2, 0, model::LockSlot::RetriggerCount, 4.0, {}});

    const auto* v = a.view<gui::screens::SequenceView>("sequence");
    REQUIRE(v != nullptr);
    CHECK(v->length == 16);
    CHECK(v->cells[0].kind == gui::StepKind::Full);
    CHECK(v->cells[1].kind == gui::StepKind::Half);
    CHECK(v->cells[1].offset24 == 5);
    CHECK(v->cells[2].locked);
    CHECK(v->cells[2].retrigCount == 4);
    CHECK(v->playStep == 0);

    CHECK(a.cmd("seq.shift", 0, 0, 1));
    CHECK(a.bus.project().scenes[0].patterns[0].cells[0][1].trig == model::Trig::Full);
    CHECK(a.bus.project().scenes[0].patterns[0].lock(3, 0, model::LockSlot::RetriggerCount) != nullptr);
    CHECK(a.cmd("seq.quantize", 0, 0, 0)); // mask 0 = the whole bar
    CHECK(a.bus.project().scenes[0].patterns[0].cells[0][2].offset == 0);
    CHECK(a.cmd("seq.confirmClear", 0, 0, 0b110)); // steps 2–3 hold the shifted triggers
    CHECK(a.bus.project().scenes[0].patterns[0].cells[0][1].empty());
    CHECK_FALSE(a.cmd("seq.confirmClear", 0, 0, 0b110)); // nothing left to clear: the screen's toast
    REQUIRE(a.bus.undo());
    CHECK(a.bus.project().scenes[0].patterns[0].cells[0][1].trig == model::Trig::Full);
}

TEST_CASE("track area: SELECT FX, bypass, FX mode and the effect knob keys", "[app][track]")
{
    Area a;
    const auto* sel = a.view<gui::popups::FxSelectView>("fx.select");
    REQUIRE(sel != nullptr);
    REQUIRE(sel->insert.size() > 1);
    CHECK(sel->insert[0].label == "NONE");
    CHECK(sel->current[0] == 0);
    // Pick the insert list's delay (FX1 of track 1, scene 1).
    int delay = -1;
    for (std::size_t i = 0; i < sel->insert.size(); ++i)
        if (sel->insert[i].icon == "delay")
            delay = static_cast<int>(i);
    REQUIRE(delay > 0);
    CHECK(a.cmd("fx.select", 0, 0, delay));
    const auto& slot = a.bus.project().scenes[0].tracks[0].insertFx[0];
    CHECK(slot.type == model::EffectType::InsertDelay);
    CHECK(a.view<gui::popups::FxSelectView>("fx.select")->current[0] == delay);

    const auto* fxv = a.view<gui::screens::FxSlotsView>("fx.slots");
    REQUIRE(fxv != nullptr);
    const auto& s0 = fxv->slots[0];
    CHECK(s0.effect == "delay");
    REQUIRE(s0.columns[0] == "fx1.delay.time");
    auto& values = a.router.values();
    REQUIRE(values.spec("fx1.delay.time") != nullptr);
    const float before = values.get("fx1.delay.time", 0);
    CHECK(before == Catch::Approx(slot.params[0]));
    values.set("fx1.delay.time", 0, 0.25f);
    CHECK(slot.params[0] == Catch::Approx(0.25));
    char text[32];
    CHECK(values.spec("fx1.delay.time")->formatValue(0.25f, text, sizeof text) > 0);
    // Each knob reads its own value: knob 2 never shows on knob 4, nor knob 1 on knob 3 (k & 5 aliased them).
    for (int n = 0; n < 4; ++n)
        if (! s0.columns[static_cast<std::size_t>(n)].empty())
            values.set(s0.columns[static_cast<std::size_t>(n)], 0, 0.1f * static_cast<float>(n + 1));
    for (int n = 0; n < 4; ++n)
        if (! s0.columns[static_cast<std::size_t>(n)].empty())
        {
            INFO("knob " << n + 1);
            CHECK(values.get(s0.columns[static_cast<std::size_t>(n)], 0) == Catch::Approx(0.1f * (n + 1)));
            CHECK(slot.params[static_cast<std::size_t>(n)] == Catch::Approx(0.1f * (n + 1)));
        }
    values.set("fx1.delay.time", 0, 0.25f);
    // A lock on step 3 of the current pattern (FX1 knob 1 = Fx1P1).
    values.setLock("fx1.delay.time", 0, 3, 0.5f);
    float lock = 0;
    CHECK(values.lockOf("fx1.delay.time", 0, 3, lock));
    CHECK(lock == Catch::Approx(0.5f));
    CHECK(a.bus.project().scenes[0].patterns[0].lock(2, 0, model::LockSlot::Fx1P1) != nullptr);

    CHECK(a.cmd("fx.toggleBypass", 0, 0, 0));
    CHECK(slot.bypass);
    CHECK(a.cmd("fx.setMode", 0, 2));
    CHECK(a.bus.project().routing.fxMode == model::FxMode::Master);
    REQUIRE(a.bus.undo()); // mode
    REQUIRE(a.bus.undo()); // bypass
    CHECK_FALSE(slot.bypass);

    // NONE, then the delay again: its last values come back (FX-006/007).
    CHECK(a.cmd("fx.select", 0, 0, 0));
    CHECK(slot.type == model::EffectType::Off);
    CHECK(a.cmd("fx.select", 0, 0, delay));
    CHECK(slot.params[0] == Catch::Approx(0.25));
}

TEST_CASE("track area: the delays' MODE is DIGITAL or TAPE, an option of the delay that holds the slot", "[app][track]")
{
    Area a;
    REQUIRE(domain::selectFxType(a.bus, 0, 0, 0, model::EffectType::InsertDelay));
    REQUIRE(domain::selectFxType(a.bus, 2, 0, 0, model::EffectType::SendDelay));
    REQUIRE(domain::selectFxType(a.bus, 3, 0, 0, model::EffectType::SendDelay));
    const auto* fxv = a.view<gui::screens::FxSlotsView>("fx.slots");
    REQUIRE(fxv != nullptr);
    auto& values = a.router.values();
    const auto& p = a.bus.project();
    const auto& sc = p.scenes[0];
    const model::EffectSlot* slots[] = {&sc.tracks[0].insertFx[0], &p.sendFx, &p.masterFx};
    constexpr std::string_view keys[] = {"fx1.delay.type1", "send.delayBus.type1", "master.delayBus.type1"};
    constexpr std::size_t views[] = {0, 2, 3}; // FX1, SEND, MASTER
    for (std::size_t i = 0; i < std::size(keys); ++i)
    {
        INFO(keys[i]);
        // the slot offers MODE in option cell 1, beside SYNC, as two segments
        const auto& o = fxv->slots[views[i]].options[1];
        CHECK(o.key == keys[i]);
        CHECK(o.cell == 1);
        CHECK(o.control == gui::screens::FxOptionView::Control::Segmented);
        const auto* spec = values.spec(keys[i]);
        REQUIRE(spec != nullptr);
        CHECK(spec->label == "MODE");
        char text[16];
        spec->formatValue(0.0f, text, sizeof text);
        CHECK(std::string(text) == "DIGITAL");
        spec->formatValue(1.0f, text, sizeof text);
        CHECK(std::string(text) == "TAPE");
        CHECK(values.get(keys[i], 0) == 0.0f); // a new delay is DIGITAL
        values.set(keys[i], 0, 1.0f);
        CHECK(slots[i]->type1 == 1);
        CHECK(values.get(keys[i], 0) == 1.0f);
    }
    REQUIRE(a.bus.undo()); // the MASTER's MODE
    CHECK(p.masterFx.type1 == 0);
    CHECK(p.sendFx.type1 == 1);
    // REVERB in the delay's place starts from its own type1; an edit meant for the delay (a late knob turn, a MIDI
    // learn) leaves it alone, and the delay comes back in TAPE (FX-007)
    REQUIRE(domain::selectFxType(a.bus, 0, 0, 0, model::EffectType::Reverb));
    CHECK(sc.tracks[0].insertFx[0].type1 == 0);
    values.set("fx1.delay.type1", 0, 1.0f);
    CHECK(sc.tracks[0].insertFx[0].type1 == 0);
    REQUIRE(domain::selectFxType(a.bus, 0, 0, 0, model::EffectType::InsertDelay));
    CHECK(sc.tracks[0].insertFx[0].type1 == 1);
}

TEST_CASE("track area: BROWSE lists the library, loads a file onto a track and unloads it", "[app][track]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-browse";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples" / "Drums");
    writeWav(lib / "Samples" / "Drums" / "kick.wav", 4410);
    writeWav(lib / "Samples" / "Drums" / "snare.wav", 2205);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);

    REQUIRE(a.cmd("browse.open", 0));
    const auto* v = a.view<gui::screens::BrowseView>("browse");
    REQUIRE(v != nullptr);
    REQUIRE(v->rows.size() == 1); // the library location
    CHECK(v->assignedEmpty);
    auto rowOf = [&](std::string_view name) {
        const auto* b = a.view<gui::screens::BrowseView>("browse");
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    REQUIRE(rowOf("Samples") > 0);
    REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Drums"), 0));
    const int kick = rowOf("kick.wav");
    REQUIRE(kick > 0);
    v = a.view<gui::screens::BrowseView>("browse");
    CHECK(v->info[static_cast<std::size_t>(kick)].loadable);
    CHECK(v->info[static_cast<std::size_t>(kick)].seconds == Catch::Approx(0.1f).margin(1e-3));

    REQUIRE(a.cmd("browse.load", 2, kick, 0));
    samples.workers().drain();
    samples.frame();
    const auto& tr = a.bus.project().scenes[0].tracks[2];
    REQUIRE_FALSE(tr.playback.sample.empty());
    CHECK(tr.playback.length == 4410);
    REQUIRE(a.bus.project().sample(tr.playback.sample) != nullptr);
    CHECK(a.bus.project().sample(tr.playback.sample)->path == "$Lib/Samples/Drums/kick.wav");

    // FOLDER → TRACKS from the snare row: both files of Drums onto tracks 5 and 6.
    REQUIRE(a.cmd("browse.load", 4, rowOf("snare.wav"), 2));
    samples.workers().drain();
    samples.frame();
    CHECK_FALSE(a.bus.project().scenes[0].tracks[4].playback.sample.empty());
    CHECK_FALSE(a.bus.project().scenes[0].tracks[5].playback.sample.empty());

    // Re-opening on track 3 opens the tree down to its file and asks the screen to focus it (LIB-018).
    const auto serial = a.view<gui::screens::BrowseView>("browse")->focusSerial;
    REQUIRE(a.cmd("browse.open", 2));
    v = a.view<gui::screens::BrowseView>("browse");
    CHECK(v->focusSerial == serial + 1);
    REQUIRE(v->focusRow >= 0);
    CHECK(v->rows[static_cast<std::size_t>(v->focusRow)].name == "kick.wav");

    REQUIRE(a.cmd("browse.unload", 2));
    CHECK(a.bus.project().scenes[0].tracks[2].playback.sample.empty());
    REQUIRE(a.bus.undo());
    CHECK_FALSE(a.bus.project().scenes[0].tracks[2].playback.sample.empty());
}

// PR-SSOT-LOOP-1: a browse.load still decoding when the document is replaced (OPEN / CREATE NEW) is stale — its
// completion must not write into the new document, and BROWSE's loading state must settle cleanly (the loading
// row clears even though the loaded sample is dropped).
TEST_CASE("track area: BROWSE drops a load completion that lands after replaceProject (generation guard)",
          "[app][track][ssot-loop-1]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-browse-generation";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples" / "Drums");
    writeWav(lib / "Samples" / "Drums" / "kick.wav", 4410);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    auto view = [&] { return a.view<gui::screens::BrowseView>("browse"); };

    REQUIRE(a.cmd("browse.open", 0));
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    auto rowOf = [&](std::string_view name) {
        const auto* b = view();
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Drums"), 0));
    const int kick = rowOf("kick.wav");
    REQUIRE(kick > 0);

    // The load is in flight (decoding on the workers, not yet delivered) when the document is replaced.
    const auto gen = a.bus.generation();
    REQUIRE(a.cmd("browse.load", 2, kick, 0));
    CHECK(view()->loadingRow == kick); // the loading indicator holds the row while the decode runs
    auto replaced = a.bus.replaceProject(std::make_unique<model::Project>());
    REQUIRE(replaced != nullptr);
    CHECK(a.bus.generation() == gen + 1);

    // The stale completion lands: nothing is written into the new document, and the loading state settles.
    samples.workers().drain();
    samples.frame();
    CHECK(a.bus.project().scenes[0].tracks[2].playback.sample.empty());
    CHECK(a.bus.project().samples.empty());
    CHECK(view()->loading == -1.0f); // no load in flight anymore
    CHECK(view()->loadingRow == -1);

    // The guard is the generation, not a broken path: a load issued on the new document still lands.
    REQUIRE(a.cmd("browse.load", 2, kick, 0));
    samples.workers().drain();
    samples.frame();
    CHECK_FALSE(a.bus.project().scenes[0].tracks[2].playback.sample.empty());
}

TEST_CASE("track area: BROWSE resumes its tree, keeps it over a search and deletes a file after asking",
          "[app][track]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-browse-resume";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples" / "Drums");
    fs::create_directories(lib / "Samples" / "Loops");
    writeWav(lib / "Samples" / "Drums" / "clap.wav", 441);
    writeWav(lib / "Samples" / "Drums" / "kick.wav", 441);
    writeWav(lib / "Samples" / "Drums" / "snare.wav", 441);
    std::ofstream(lib / "Samples" / "Drums" / "kick.wav.dat") << "sidecar";
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    MessageHost host;
    host.source = &a.router.values();
    a.ctx.host = &host;
    auto view = [&] { return a.view<gui::screens::BrowseView>("browse"); };
    auto rowOf = [&](std::string_view name) {
        const auto* b = view();
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    auto focused = [&] {
        const auto* b = view();
        return b->focusRow >= 0 ? b->rows[static_cast<std::size_t>(b->focusRow)].name : std::string_view {};
    };

    // The first entry is browse.open (the roots: nothing assigned); then the user opens Drums, focuses kick.
    REQUIRE(a.cmd("browse.resume", 0));
    REQUIRE(view()->rows.size() == 1);
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Drums"), 0));
    REQUIRE(a.cmd("browse.focus", rowOf("kick.wav")));

    // Back from another screen or track: the same folders open (listed afresh), the focus on kick.
    writeWav(lib / "Samples" / "Drums" / "hat.wav", 441);
    auto serial = view()->focusSerial;
    REQUIRE(a.cmd("browse.resume", 5));
    CHECK(view()->focusSerial == serial + 1);
    CHECK(focused() == "kick.wav");
    CHECK(rowOf("hat.wav") > rowOf("Drums"));
    CHECK(rowOf("Loops") > 0);

    // A search, then FOLDER again: the tree it left.
    REQUIRE(a.cmd("browse.search.snare"));
    REQUIRE(view()->rows.size() == 1);
    a.router.values().set("browse.filterType", 0, 0.0f);
    CHECK(rowOf("kick.wav") > 0);
    CHECK(focused() == "kick.wav");

    // DELETE asks first (CANCEL keeps the file); kick is track 1's sample, so the question says so.
    const int kick = rowOf("kick.wav");
    REQUIRE(view()->info[static_cast<std::size_t>(kick)].deletable);
    CHECK_FALSE(view()->info[static_cast<std::size_t>(rowOf("Drums"))].deletable);
    REQUIRE(a.cmd("browse.load", 0, kick, 0));
    samples.workers().drain();
    samples.frame();
    REQUIRE(a.cmd("browse.delete", rowOf("kick.wav")));
    REQUIRE(host.message.has_value());
    CHECK(host.message->title == "DELETE SAMPLE");
    REQUIRE(host.message->lines.size() == 3);
    CHECK(host.message->lines[0] == "Delete kick.wav?");
    CHECK(host.message->lines[1] == "1 track of this project uses it.");
    CHECK(host.message->defaultButton == 0);
    host.message->onResult(0);
    CHECK(fs::exists(lib / "Samples" / "Drums" / "kick.wav"));

    // DELETE: the file and its sidecar go, the tree stays open, the next file takes the focus.
    REQUIRE(a.cmd("browse.delete", rowOf("kick.wav")));
    host.message->onResult(1);
    CHECK_FALSE(fs::exists(lib / "Samples" / "Drums" / "kick.wav"));
    CHECK_FALSE(fs::exists(lib / "Samples" / "Drums" / "kick.wav.dat"));
    CHECK(rowOf("kick.wav") < 0);
    CHECK(focused() == "snare.wav");
    CHECK(host.toast == "Deleted kick.wav");
    CHECK_FALSE(a.cmd("browse.delete", rowOf("Drums"))); // folders are not deleted
}

TEST_CASE("track area: BROWSE deletes a .flac sample and its optional .dat sidecar cleanly", "[app][track][flac]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-browse-flac-delete";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples" / "Flacs");
    writeFlac(lib / "Samples" / "Flacs" / "break.flac", 441);
    std::ofstream(lib / "Samples" / "Flacs" / "break.flac.dat") << "sidecar";
    writeFlac(lib / "Samples" / "Flacs" / "lead.flac", 441); // no .dat sidecar

    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    MessageHost host;
    host.source = &a.router.values();
    a.ctx.host = &host;
    auto view = [&] { return a.view<gui::screens::BrowseView>("browse"); };
    auto rowOf = [&](std::string_view name) {
        const auto* b = view();
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    auto focused = [&] {
        const auto* b = view();
        return b->focusRow >= 0 ? b->rows[static_cast<std::size_t>(b->focusRow)].name : std::string_view {};
    };

    REQUIRE(a.cmd("browse.resume", 0));
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Flacs"), 0));

    // Delete break.flac (with .flac.dat sidecar); lead.flac becomes focused.
    const int breakRow = rowOf("break.flac");
    REQUIRE(breakRow >= 0);
    REQUIRE(view()->info[static_cast<std::size_t>(breakRow)].deletable);
    REQUIRE(a.cmd("browse.focus", breakRow));
    REQUIRE(a.cmd("browse.delete", breakRow));
    REQUIRE(host.message.has_value());
    CHECK(host.message->title == "DELETE SAMPLE");
    host.message->onResult(1);
    CHECK_FALSE(fs::exists(lib / "Samples" / "Flacs" / "break.flac"));
    CHECK_FALSE(fs::exists(lib / "Samples" / "Flacs" / "break.flac.dat"));
    CHECK(rowOf("break.flac") < 0);
    CHECK(focused() == "lead.flac");
    CHECK(host.toast == "Deleted break.flac");

    // Delete lead.flac (no .dat sidecar present): succeeds without error.
    host.message.reset();
    REQUIRE(a.cmd("browse.delete", rowOf("lead.flac")));
    REQUIRE(host.message.has_value());
    host.message->onResult(1);
    CHECK_FALSE(fs::exists(lib / "Samples" / "Flacs" / "lead.flac"));
    CHECK(rowOf("lead.flac") < 0);
    CHECK(host.toast == "Deleted lead.flac");
}

#if ! defined(_WIN32)
TEST_CASE("track area: BROWSE handles read-only directory delete failure safely without corrupting tree",
          "[app][track]")
{
    if (::geteuid() == 0)
        return; // DAC chmod 0555 does not block UID 0

    const auto lib = fs::temp_directory_path() / ("livesp16-track-browse-ro-delete-" + std::to_string(::getpid()));
    const auto lockedDir = lib / "Samples" / "Locked";
    struct PermGuard
    {
        fs::path dir;
        ~PermGuard()
        {
            std::error_code ec;
            if (fs::exists(dir, ec))
                fs::permissions(dir,
                                fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                                    fs::perms::others_read | fs::perms::others_exec,
                                fs::perm_options::replace, ec);
            fs::remove_all(dir.parent_path().parent_path(), ec);
        }
    };

    {
        std::error_code ec;
        if (fs::exists(lockedDir, ec))
            fs::permissions(lockedDir,
                            fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                                fs::perms::others_read | fs::perms::others_exec,
                            fs::perm_options::replace, ec);
        fs::remove_all(lib, ec);
    }
    fs::create_directories(lockedDir);
    const auto wavFile = lockedDir / "kick.wav";
    const auto datFile = lockedDir / "kick.wav.dat";
    writeWav(wavFile, 441);
    std::ofstream(datFile) << "sidecar";

    PermGuard guard {lockedDir};
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    MessageHost host;
    host.source = &a.router.values();
    a.ctx.host = &host;
    auto view = [&] { return a.view<gui::screens::BrowseView>("browse"); };
    auto rowOf = [&](std::string_view name) {
        const auto* b = view();
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };

    REQUIRE(a.cmd("browse.resume", 0));
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Locked"), 0));
    const int kickRow = rowOf("kick.wav");
    REQUIRE(kickRow >= 0);
    REQUIRE(a.cmd("browse.focus", kickRow));

    // Make the parent directory read-only (0555) so fs::remove() fails with EACCES.
    std::error_code permEc;
    fs::permissions(lockedDir,
                    fs::perms::owner_read | fs::perms::owner_exec | fs::perms::group_read | fs::perms::group_exec |
                        fs::perms::others_read | fs::perms::others_exec,
                    fs::perm_options::replace, permEc);
    REQUIRE_FALSE(permEc);

    REQUIRE(a.cmd("browse.delete", kickRow));
    REQUIRE(host.message.has_value());
    CHECK(host.message->title == "DELETE SAMPLE");
    auto onConfirm = std::move(host.message->onResult);
    host.message.reset();
    host.toast.clear();

    // Confirming delete must fail safely: show error dialog + toast, keep files and tree intact.
    onConfirm(1);
    CHECK(fs::exists(wavFile));
    CHECK(fs::exists(datFile));
    REQUIRE(host.message.has_value());
    CHECK(host.message->title == "Can't delete");
    CHECK(host.message->icon == gui::glyph::Kind::Error);
    REQUIRE(host.message->lines.size() == 2);
    CHECK(host.message->lines[0] == "kick.wav");
    CHECK_FALSE(host.message->lines[1].empty());
    CHECK(host.toast == "Can't delete kick.wav");
    CHECK(rowOf("kick.wav") == kickRow);
    REQUIRE(a.cmd("browse.resume", 0));
    CHECK(view()->focusRow == kickRow);
    CHECK(view()->rows[static_cast<std::size_t>(view()->focusRow)].name == "kick.wav");
}
#endif

TEST_CASE("track area: MOTION lists the track's lanes and clears them", "[app][track]")
{
    Area a;
    auto& pat = a.edit().scenes[0].patterns[0];
    pat.setLock({1, 0, model::LockSlot::Volume, 50.0, {}});
    pat.setLock({4, 0, model::LockSlot::Volume, 60.0, {}});
    pat.setLock({4, 0, model::LockSlot::Pan, 10.0, {}});
    const int volume = static_cast<int>(model::LockSlot::Volume);
    const int pan = static_cast<int>(model::LockSlot::Pan);

    const auto* v = a.view<gui::screens::MotionView>("motion");
    REQUIRE(v != nullptr);
    CHECK(v->lanes == ((std::uint64_t {1} << volume) | (std::uint64_t {1} << pan)));
    CHECK(v->stepsMask == ((std::uint64_t {1} << 1) | (std::uint64_t {1} << 4)));
    bool hasVolume = false;
    for (const auto& s : v->slots)
        hasVolume = hasVolume || (s.slot == volume && ! s.key.empty());
    CHECK(hasVolume);

    // ADD PARAMETER: an empty lane until a point is written.
    const int start = static_cast<int>(model::LockSlot::Start);
    CHECK(a.cmd("motion.addLane", 0, start));
    CHECK((a.view<gui::screens::MotionView>("motion")->added >> start & 1u) == 1u);

    CHECK(a.cmd("motion.clearStep", 0, volume, 4));
    CHECK(a.bus.project().scenes[0].patterns[0].lock(4, 0, model::LockSlot::Volume) == nullptr);
    CHECK(a.cmd("motion.clear", 0, volume));
    CHECK((a.view<gui::screens::MotionView>("motion")->lanes >> volume & 1u) == 0u);
    CHECK(a.cmd("motion.confirmClearAll", 0, 1));
    CHECK(a.view<gui::screens::MotionView>("motion")->lanes == 0);
    CHECK(a.view<gui::screens::MotionView>("motion")->added == 0);
    REQUIRE(a.bus.undo());
    CHECK(a.bus.project().scenes[0].patterns[0].lock(4, 0, model::LockSlot::Pan) != nullptr);
}

TEST_CASE("track area: MOTION offers NOTE2–4 on MIDI tracks, not on the mono AS-1", "[app][track]")
{
    Area a;
    const auto has = [&](model::LockSlot slot) {
        for (const auto& s : a.view<gui::screens::MotionView>("motion")->slots)
            if (s.slot == static_cast<int>(slot))
                return true;
        return false;
    };
    a.edit().scenes[0].tracks[0].type = model::TrackType::Midi;
    CHECK(has(model::LockSlot::MidiNote));
    CHECK(has(model::LockSlot::Note3));
    a.edit().scenes[0].tracks[0].type = model::TrackType::As1;
    CHECK(has(model::LockSlot::MidiNote));
    CHECK_FALSE(has(model::LockSlot::Note2));
    CHECK_FALSE(has(model::LockSlot::Note4));
}

TEST_CASE("track area: SET SLICE over the loaded sample, the samples view and SELECT CH", "[app][track]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-slices";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeWav(lib / "Samples" / "loop.wav", 16000);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    auto rowOf = [&](std::string_view name) {
        const auto* b = a.view<gui::screens::BrowseView>("browse");
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    REQUIRE(a.cmd("browse.open", 0));
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
    REQUIRE(a.cmd("browse.load", 0, rowOf("loop.wav"), 0));
    samples.workers().drain();
    samples.frame();
    samples.workers().drain(); // the overview
    samples.frame();

    const auto* sv = a.view<gui::screens::SampleViews>("samples");
    REQUIRE(sv != nullptr);
    const auto& s0 = sv->tracks[0];
    REQUIRE_FALSE(s0.empty());
    CHECK(s0.frames == 16000 * base::kEngineRate / 44100);
    CHECK(s0.name == "loop");
    CHECK(sv->tracks[1].empty());

    const auto frames = s0.frames;
    const auto* v = a.view<gui::screens::SliceView>("slices");
    REQUIRE(v != nullptr);
    CHECK(v->gridCount == 16);
    REQUIRE(v->starts.size() == 16);
    CHECK_FALSE(v->customPoints);
    CHECK(v->canAdd);

    CHECK(a.cmd("slice.add", 0, 0, -1)); // the mid-point of slice 1
    v = a.view<gui::screens::SliceView>("slices");
    REQUIRE(v->starts.size() == 17);
    CHECK(v->starts[1] == (frames / 16) / 2);
    CHECK(v->customPoints);
    CHECK((v->deletable >> 1 & 1u) == 1u);
    CHECK(a.cmd("slice.moveFine", 0, 1, static_cast<int>(v->starts[1] + 3)));
    CHECK(a.view<gui::screens::SliceView>("slices")->starts[1] == (frames / 16) / 2 + 3);
    CHECK(a.cmd("slice.move", 0, 2, static_cast<int>(frames / 16 + 100))); // a grid point, snapped near its target
    CHECK((a.view<gui::screens::SliceView>("slices")->edited >> 2 & 1u) == 1u);
    CHECK(a.cmd("slice.delete", 0, 1));
    CHECK(a.view<gui::screens::SliceView>("slices")->starts.size() == 16);
    CHECK_FALSE(a.cmd("slice.delete", 0, 3)); // a grid point
    CHECK(a.cmd("slice.setCount", 0, 32));
    CHECK(a.view<gui::screens::SliceView>("slices")->starts.size() == 32);
    CHECK(a.cmd("slice.area", 0, 1));
    CHECK(a.view<gui::screens::SliceView>("slices")->area == 1);
    REQUIRE(a.bus.undo());
    REQUIRE(a.bus.undo());
    CHECK(a.view<gui::screens::SliceView>("slices")->gridCount == 16);

    const auto* ch = a.view<gui::popups::MidiChannelsView>("midi.outChannels");
    REQUIRE(ch != nullptr);
    CHECK(ch->out[3] == 4);
    CHECK(a.cmd("midi.outChannel", 3, 10));
    CHECK(a.bus.project().midi.output.channels[3] == 10);
    CHECK(a.view<gui::popups::MidiChannelsView>("midi.outChannels")->out[3] == 10);
    CHECK_FALSE(a.cmd("midi.outChannel", 3, 17));
    REQUIRE(a.bus.undo());
    CHECK(a.bus.project().midi.output.channels[3] == 4);
}

TEST_CASE("track area: LFO destinations follow the catalogue and the inserts' effects", "[app][track]")
{
    Area a;
    const auto* v = a.view<gui::screens::LfoTargetsView>("lfo.targets");
    REQUIRE(v != nullptr);
    REQUIRE(v->targets.size() > 3);
    CHECK(v->targets[0].id == -1);
    CHECK(v->none);
    auto indexOf = [&](int id) {
        const auto* t = a.view<gui::screens::LfoTargetsView>("lfo.targets");
        for (std::size_t i = 0; i < t->targets.size(); ++i)
            if (t->targets[i].id == id)
                return static_cast<int>(i);
        return -1;
    };
    const int pitch = static_cast<int>(params::ParamId::PlaybackPitch);
    const int fx1 = static_cast<int>(params::ParamId::Fx1P1);
    CHECK(indexOf(pitch) == 1); // PLAYBACK first
    CHECK(indexOf(fx1) < 0);    // no effect in FX1
    CHECK(indexOf(static_cast<int>(params::ParamId::MidiVelocity)) < 0);

    // A delay in FX1: its knobs join the list, named by the effect.
    a.edit().scenes[0].tracks[0].insertFx[0].type = model::EffectType::InsertDelay;
    REQUIRE(indexOf(fx1) > indexOf(pitch));
    CHECK(a.view<gui::screens::LfoTargetsView>("lfo.targets")
              ->targets[static_cast<std::size_t>(indexOf(fx1))]
              .name.substr(0, 4) == "FX1:");

    CHECK(a.cmd("lfo.setDestination", 0, fx1));
    CHECK(a.bus.project().scenes[0].tracks[0].lfo.destination == "fx1.p1");
    v = a.view<gui::screens::LfoTargetsView>("lfo.targets");
    CHECK_FALSE(v->none);
    CHECK(v->current == indexOf(fx1));
    CHECK_FALSE(v->stale);

    // The effect leaves its slot: the destination stays, stale (LFO-013).
    a.edit().scenes[0].tracks[0].insertFx[0].type = model::EffectType::Off;
    v = a.view<gui::screens::LfoTargetsView>("lfo.targets");
    CHECK(v->stale);
    CHECK(v->name == "FX1 P1");

    CHECK(a.cmd("lfo.setDestination", 0, -1));
    CHECK(a.bus.project().scenes[0].tracks[0].lfo.destination.empty());
    CHECK(a.bus.history().undoDepth() == 1); // the column-4 walk coalesces into one step
}

TEST_CASE("track area: SAMPLING turns a finished take into the track's sample; DISCARD puts the old one back",
          "[app][track]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-sampling";
    fs::remove_all(lib);
    fs::create_directories(lib);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    CHECK(a.cmd("sampling.screen", 1));
    CHECK(a.cmd("sampling.set", gui::screens::kSmpLength, 2));
    const auto* v = a.view<gui::screens::SamplingView>("sampling");
    REQUIRE(v != nullptr);
    CHECK(v->hub == nullptr); // allocated on the first REC
    CHECK(v->settings[gui::screens::kSmpLength] == 2.0f);

    REQUIRE(a.cmd("sampling.record", 1, 0));
    v = a.view<gui::screens::SamplingView>("sampling");
    REQUIRE(v->hub != nullptr);
    // What the engine's SamplingStage would do (no engine here): fill the ring, publish a finished take on track 2.
    auto* hub = const_cast<base::capture::CaptureHub*>(v->hub); // test only: the stage's side
    std::vector<float> block(4096);
    for (int b = 0; b < 3; ++b)
    {
        for (std::size_t i = 0; i < block.size(); ++i)
            block[i] = 0.25f * static_cast<float>(std::sin(0.01 * static_cast<double>(b * 4096 + static_cast<int>(i))));
        hub->ring.write(block.data(), nullptr, 4096);
    }
    auto& st = hub->status;
    st.takeStart = 100;
    st.takeEnd = 10100;
    st.takeTrack = 1;
    st.takeScene = 0;
    st.takeChannels = 1;
    st.takeSeq = 1;
    st.state = static_cast<std::int32_t>(base::capture::RecState::Done);
    a.router.frame(0);
    const auto file = lib / "Recordings" / "REC S01 T02 001.wav";
    REQUIRE(fs::exists(file));
    samples.workers().drain();
    samples.frame();
    const auto& tr = a.bus.project().scenes[0].tracks[1];
    REQUIRE_FALSE(tr.playback.sample.empty());
    CHECK(tr.playback.length == 10000);
    CHECK((a.view<gui::screens::SamplingView>("sampling")->unsaved >> 1 & 1u) == 1u);
    a.router.frame(0); // the same take is built once
    CHECK_FALSE(fs::exists(lib / "Recordings" / "REC S01 T02 002.wav"));

    CHECK(a.cmd("sampling.discard", 1, 0));
    CHECK(a.bus.project().scenes[0].tracks[1].playback.sample.empty());
    CHECK_FALSE(fs::exists(file));
    CHECK(a.view<gui::screens::SamplingView>("sampling")->unsaved == 0);
    CHECK_FALSE(a.cmd("sampling.discard", 1, 0));

    // LIVE SAMPLING: a complete window (with its one-beat margins) becomes the live take of track 4.
    CHECK(a.cmd("live.screen", 1));
    REQUIRE(a.cmd("live.arm", 0, 3));
    st.liveStart = 2000;
    st.liveLength = 4000;
    st.liveMargin = 500;
    st.liveTrack = 3;
    st.liveScene = 0;
    st.ringChannels = 1;
    st.liveSeq = 1;
    st.liveState = static_cast<std::int32_t>(base::capture::LiveState::Done);
    a.router.frame(0);
    samples.workers().drain();
    samples.frame();
    CHECK(a.bus.project().scenes[0].tracks[3].playback.length == 5000);
    v = a.view<gui::screens::SamplingView>("sampling");
    CHECK(v->liveTrack == 3);
    CHECK(v->liveUnsaved);
    CHECK(a.cmd("live.save", 0));
    CHECK_FALSE(a.view<gui::screens::SamplingView>("sampling")->liveUnsaved);
    CHECK(a.cmd("live.unload", 0, 3));
    CHECK(a.bus.project().scenes[0].tracks[3].playback.sample.empty());
    CHECK(a.cmd("live.screen", 0));
}

TEST_CASE("track area: BROWSE preferences are a parameter layer; TEXT search lists the hits", "[app][track]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-search";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples" / "Drums");
    writeWav(lib / "Samples" / "Drums" / "kick 01.wav", 441);
    writeWav(lib / "Samples" / "Drums" / "snare.wav", 441);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    auto& values = a.router.values();
    REQUIRE(values.spec("browse.loadTo") != nullptr);
    CHECK(values.get("browse.previewVolume", 0) == 50.0f);
    values.set("browse.loadTo", 0, 1.0f);
    CHECK(values.get("browse.loadTo", 0) == 1.0f);
    char text[32];
    CHECK(std::string_view(text, static_cast<std::size_t>(values.spec("browse.loadTo")->formatValue(1.0f, text, 32))) ==
          "SLICES");

    REQUIRE(a.cmd("browse.search.kick"));
    const auto* v = a.view<gui::screens::BrowseView>("browse");
    REQUIRE(v->rows.size() == 1);
    CHECK(v->rows[0].name == "kick 01.wav");
    CHECK(v->title == "TEXT: \"kick\"");
    CHECK(values.get("browse.filterType", 0) == 1.0f);
    REQUIRE(a.cmd("browse.search.zzz"));
    v = a.view<gui::screens::BrowseView>("browse");
    REQUIRE(v->rows.size() == 1);
    CHECK(v->rows[0].kind == gui::TreeRowModel::Kind::Message);
    values.set("browse.filterType", 0, 0.0f); // FOLDER: the tree again
    v = a.view<gui::screens::BrowseView>("browse");
    CHECK(v->title.empty());
    CHECK(v->rows.size() == 1); // the library location
}

TEST_CASE("track area: PLAYBACK's GRID SNAP is a per-track session value", "[app][track]")
{
    Area a;
    auto& values = a.router.values();
    REQUIRE(values.spec("playback.gridSnap") != nullptr);
    CHECK(values.get("playback.gridSnap", 0x12) == 0.0f);
    values.set("playback.gridSnap", 0x12, 1.0f); // scene 2, track 3
    CHECK(values.get("playback.gridSnap", 0x12) == 1.0f);
    CHECK(values.get("playback.gridSnap", 0x13) == 0.0f);
    CHECK(values.get("playback.gridSnap", 0x02) == 0.0f);
}

TEST_CASE("track area: SAMPLING's EDIT normalizes / fades the selection and saves it as a new sample",
          "[app][track]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-sampling-edit";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeWav(lib / "Samples" / "tone.wav", 8000);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    auto rowOf = [&](std::string_view name) {
        const auto* b = a.view<gui::screens::BrowseView>("browse");
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    REQUIRE(a.cmd("browse.open", 0));
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
    REQUIRE(a.cmd("browse.load", 1, rowOf("tone.wav"), 0));
    samples.workers().drain();
    samples.frame();
    const auto frames = a.bus.project().scenes[0].tracks[1].playback.length;
    REQUIRE(frames > 4000);
    auto& pb = a.edit().scenes[0].tracks[1].playback; // the selection (SELECTION START / END write these)
    pb.start = 1000;
    pb.length = 2000;
    const auto before = pb.sample;

    REQUIRE(a.cmd("sampling.normalize", 1, 0));
    samples.workers().drain();
    samples.frame();
    CHECK(fs::exists(lib / "Recordings" / "tone NORM.wav"));
    const auto& tr = a.bus.project().scenes[0].tracks[1];
    CHECK(tr.playback.sample != before);
    CHECK(tr.playback.start == 1000);
    CHECK(tr.playback.length == 2000);
    const auto* buf = samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {1});
    REQUIRE(buf != nullptr);
    float peak = 0;
    for (std::int64_t i = 1000; i < 3000; ++i)
        peak = std::max(peak, std::abs(buf->sampleAt(0, i)));
    CHECK(peak == Catch::Approx(1.0f).margin(1e-3));
    CHECK(std::abs(buf->sampleAt(0, 3100)) < 0.3f); // outside the selection: untouched (the tone peaks at 8000 / 32768)

    REQUIRE(a.cmd("sampling.fadeIn", 1, 0));
    samples.workers().drain();
    samples.frame();
    buf = samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {1});
    REQUIRE(buf != nullptr);
    CHECK(std::abs(buf->sampleAt(0, 1000)) < 1e-3f);

    REQUIRE(a.cmd("sampling.saveSelection.my take", 1, 0, 1)); // SAVE & REPLACE
    samples.workers().drain();
    samples.frame();
    CHECK(fs::exists(lib / "Recordings" / "my take.wav"));
    CHECK(a.bus.project().scenes[0].tracks[1].playback.length == 2000);
    CHECK(a.bus.project().scenes[0].tracks[1].playback.start == 0);
    CHECK_FALSE(a.cmd("sampling.saveSelection.", 1, 0, 0)); // no name
    CHECK_FALSE(a.cmd("sampling.normalize", 5, 0));         // no sample there
}

TEST_CASE("track area: slice.setColour updates SliceView::colours and is undoable/redoable", "[app][track][slice]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-slice-colour";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeWav(lib / "Samples" / "loop.wav", 3200);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    auto rowOf = [&](std::string_view name) {
        const auto* b = a.view<gui::screens::BrowseView>("browse");
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    REQUIRE(a.cmd("browse.open", 0));
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
    REQUIRE(a.cmd("browse.load", 0, rowOf("loop.wav"), 0));
    samples.workers().drain();
    samples.frame();

    const auto* v = a.view<gui::screens::SliceView>("slices");
    REQUIRE(v->starts.size() == 16);
    CHECK(v->colours[2] == 2);

    REQUIRE(a.cmd("slice.setColour", 0, 2, 14));
    v = a.view<gui::screens::SliceView>("slices");
    CHECK(v->colours[2] == 14);
    CHECK_FALSE(a.cmd("slice.setColour", 0, 2, 14)); // no change
    CHECK_FALSE(a.cmd("slice.setColour", 0, -1, 5)); // out-of-range slice

    REQUIRE(a.bus.undo());
    v = a.view<gui::screens::SliceView>("slices");
    CHECK(v->colours[2] == 2);
    REQUIRE(a.bus.redo());
    v = a.view<gui::screens::SliceView>("slices");
    CHECK(v->colours[2] == 14);
}

TEST_CASE("track area: offline sample.* edits and slice.auto are undoable and leave 0 .tmp files",
          "[app][track][sampleedit]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-offline-edit";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");

    // Build a 16-bit WAV with silent lead/tail + 3 transient bursts for AUTO SLICE + SampleEdit tests.
    {
        const auto file = lib / "Samples" / "kit.wav";
        constexpr int kFrames = 24000;
        std::ofstream f(file, std::ios::binary);
        f.write("RIFF", 4);
        put32(f, static_cast<std::uint32_t>(36 + kFrames * 2));
        f.write("WAVEfmt ", 8);
        put32(f, 16);
        put16(f, 1);
        put16(f, 1);
        put32(f, 44100);
        put32(f, 44100 * 2);
        put16(f, 2);
        put16(f, 16);
        f.write("data", 4);
        put32(f, static_cast<std::uint32_t>(kFrames * 2));
        for (int i = 0; i < kFrames; ++i)
        {
            double s = 0.0;
            for (const int h : {3000, 10000, 17000})
            {
                if (i >= h && i < h + 500)
                    s = 0.25 * (1.0 - static_cast<double>(i - h) / 500.0) * std::sin(0.25 * (i - h));
            }
            put16(f, static_cast<std::uint16_t>(static_cast<std::int16_t>(s * 32767.0)));
        }
    }

    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    auto rowOf = [&](std::string_view name) {
        const auto* b = a.view<gui::screens::BrowseView>("browse");
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    REQUIRE(a.cmd("browse.open", 0));
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
    REQUIRE(a.cmd("browse.load", 0, rowOf("kit.wav"), 0));
    samples.workers().drain();
    samples.frame();
    REQUIRE(samples.currentSample(0, 0) != nullptr);
    REQUIRE(samples.currentSample(0, 0)->frames == 24000);

    // slice.auto detects the 3 bursts and is undoable.
    REQUIRE(a.cmd("slice.auto", 0, 0, 60));
    const auto* sv = a.view<gui::screens::SliceView>("slices");
    REQUIRE(sv != nullptr);
    CHECK(sv->starts.size() >= 3);
    REQUIRE(a.bus.undo());
    sv = a.view<gui::screens::SliceView>("slices");
    CHECK(sv->starts.size() == 16);

    // sample.normalize -> sample.fadeIn -> sample.fadeOut -> sample.reverse -> sample.trim
    const auto origId = a.bus.project().scenes[0].tracks[0].playback.sample;
    REQUIRE(a.cmd("sample.normalize", 0, 0, 0));
    samples.workers().drain();
    samples.frame();
    const dsp::SampleBuffer* normBuf = samples.currentSample(0, 0);
    REQUIRE(normBuf != nullptr);
    float peak = 0.0f;
    for (std::int64_t i = 0; i < normBuf->frames; ++i)
        peak = std::max(peak, std::abs(normBuf->sampleAt(0, i)));
    CHECK(peak == Catch::Approx(std::pow(10.0f, -0.3f / 20.0f)).margin(2e-4f));

    REQUIRE(a.cmd("sample.fadeIn", 0, 0, 1));
    samples.workers().drain();
    samples.frame();
    REQUIRE(a.cmd("sample.fadeOut", 0, 0, 1));
    samples.workers().drain();
    samples.frame();
    const dsp::SampleBuffer* preRev = samples.currentSample(0, 0);
    const float firstSample = preRev->sampleAt(0, 3050);
    const float lastSample = preRev->sampleAt(0, preRev->frames - 3050);
    REQUIRE(a.cmd("sample.reverse", 0, 0, 0));
    samples.workers().drain();
    samples.frame();
    const dsp::SampleBuffer* revBuf = samples.currentSample(0, 0);
    CHECK(revBuf->sampleAt(0, 3049) == Catch::Approx(lastSample).margin(1e-4f));
    CHECK(revBuf->sampleAt(0, revBuf->frames - 3051) == Catch::Approx(firstSample).margin(1e-4f));

    // Trim with explicit selection region via sample.edit (op = 0 = Trim).
    {
        auto pb = a.bus.project().scenes[0].tracks[0].playback;
        pb.start = 2000;
        pb.length = 12000;
        a.bus.execute(edit::makeSetValue("REGION", domain::playbackValue(0, 0), std::move(pb), edit::Coalesce::No));
    }
    REQUIRE(a.cmd("sample.edit", 0, 0, 0));
    samples.workers().drain();
    samples.frame();
    CHECK(samples.currentSample(0, 0)->frames == 12000);
    CHECK(a.bus.project().scenes[0].tracks[0].playback.sample != origId);

    // Undo restores prior sample reference cleanly.
    REQUIRE(a.bus.undo());
    CHECK(a.bus.project().scenes[0].tracks[0].playback.length == 12000);

    // Verify 0 .tmp-* files in Recordings/.
    int tmpCount = 0;
    if (fs::exists(lib / "Recordings"))
    {
        for (const auto& entry : fs::directory_iterator(lib / "Recordings"))
            if (entry.path().filename().string().find(".tmp-") != std::string::npos)
                ++tmpCount;
    }
    CHECK(tmpCount == 0);
    CHECK_FALSE(a.cmd("sample.trim", 5, 0, 0));   // empty track
    CHECK_FALSE(a.cmd("sample.edit", 0, 0, 99));  // invalid op
}


TEST_CASE("track area: BROWSE preview monitor dispatches PreviewPhonesOnly", "[app][track][hf2]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-browse-preview-monitor";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    // No sample files needed: we only toggle the setting.
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    app::EngineHost engine(2, 0, 44100.0);
    Area a(&samples);
    a.ctx.engine = &engine;
    MessageHost host;
    host.source = &a.router.values();
    a.ctx.host = &host;

    REQUIRE(a.cmd("browse.open", 0));

    // Headphones (1) -> PreviewPhonesOnly true, zero ghost state.
    a.router.values().set("browse.previewMonitor", 0, 1.0f);
    engine.engine().processBlock();
    CHECK(engine.engine().previewPhonesOnly());
    CHECK_FALSE(engine.engine().preview().active());
    CHECK_FALSE(engine.engine().buffers().phonesAuxActive);
    CHECK_FALSE(engine.engine().buffers().auxActive);

    // Master + Headphones (0) -> false.
    a.router.values().set("browse.previewMonitor", 0, 0.0f);
    engine.engine().processBlock();
    CHECK_FALSE(engine.engine().previewPhonesOnly());
    CHECK_FALSE(engine.engine().preview().active());
}

TEST_CASE("PR-BL08: BrowseKeys, BrowsePart, SettingsValues sync without desync, PreviewService/Engine propagation and recreation",
          "[app][track][browse][ssot][pr-bl08]")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "pr-bl08-browse-sync";
    std::error_code ec;
    fs::remove_all(dir, ec);
    const auto lib = dir / "lib";
    const auto settingsFile = dir / "settings.txt";
    fs::create_directories(lib / "Samples");
    writeWav(lib / "Samples" / "alpha.wav", 441);
    writeWav(lib / "Samples" / "zeta.wav", 441);

    // Helper: probe rendered PreviewVoice gain and output routing (aux vs phonesAux) using a constant 1.0f buffer.
    auto probePreviewOutput = [](app::EngineHost& eng, bool& auxActive, bool& phonesAuxActive, float& sample)
    {
        constexpr std::int64_t kFrames = 1024;
        auto* buf = dsp::allocateSampleBuffer(kFrames, 1, 44100.0);
        REQUIRE(buf != nullptr);
        float* ch = dsp::writableChannel(buf, 0);
        for (std::int64_t i = 0; i < kFrames; ++i)
            ch[i] = 1.0f;

        REQUIRE(eng.bridge().installPreview(buf));
        eng.engine().processBlock();
        eng.engine().processBlock();
        const auto& b = eng.engine().buffers();
        auxActive = b.auxActive;
        phonesAuxActive = b.phonesAuxActive;
        sample = phonesAuxActive ? b.phonesAux.l[engine::kBlockFrames - 1]
                                 : (auxActive ? b.aux.l[engine::kBlockFrames - 1] : 0.0f);

        REQUIRE(eng.bridge().installPreview(nullptr));
        for (int i = 0; i < 6; ++i)
            eng.engine().processBlock();
        eng.collect();
        CHECK(buf->refs.load(std::memory_order_acquire) == 0);
        dsp::freeSampleBuffer(buf);
    };

    auto rowOf = [](const gui::screens::BrowseView* b, std::string_view name)
    {
        if (b == nullptr)
            return -1;
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };

    // Part A: BrowseKeys::set() with host() == nullptr writes straight through to SettingsValues and EngineHost.
    {
        app::EngineHost engine(12, 4, 44100.0, app::EngineHost::ChannelMap::UnitCodecs);
        app::SettingsValues settings(settingsFile);
        Area aNoHost(nullptr);
        aNoHost.ctx.settings = &settings;
        aNoHost.ctx.engine = &engine;

        auto& values = aNoHost.router.values();
        values.set("browse.sort", 0, 1.0f);
        values.set("browse.preview", 0, 0.0f);
        values.set("browse.previewVolume", 0, 88.0f);
        values.set("browse.previewMonitor", 0, 1.0f);
        values.set("browse.loadTo", 0, 2.0f);
        values.set("browse.filterType", 0, 1.0f);
        values.set("browse.info", 0, 42.0f);

        CHECK(values.get("browse.sort", 0) == 1.0f);
        CHECK(values.get("browse.preview", 0) == 0.0f);
        CHECK(values.get("browse.previewVolume", 0) == 88.0f);
        CHECK(values.get("browse.previewMonitor", 0) == 1.0f);
        CHECK(values.get("browse.loadTo", 0) == 2.0f);
        CHECK(values.get("browse.filterType", 0) == 1.0f);
        CHECK(values.get("browse.info", 0) == 0.0f);

        CHECK(settings.get("browse.sort", 0) == 1.0f);
        CHECK(settings.get("browse.preview", 0) == 0.0f);
        CHECK(settings.get("browse.previewVolume", 0) == 88.0f);
        CHECK(settings.get("browse.previewMonitor", 0) == 1.0f);
        CHECK(settings.get("browse.loadTo", 0) == 2.0f);
        CHECK(settings.get("browse.filterType", 0) == 0.0f);
        CHECK(settings.get("browse.info", 0) == 0.0f);
        CHECK(settings.size() == 5);

        bool auxActive = false;
        bool phonesAuxActive = false;
        float sample = 0.0f;
        probePreviewOutput(engine, auxActive, phonesAuxActive, sample);
        CHECK(engine.engine().previewPhonesOnly());
        CHECK(phonesAuxActive);
        CHECK_FALSE(auxActive);
        CHECK(sample == Catch::Approx(88.0f / 127.0f).margin(1e-4f));

        // Switching ephemeral filterType back to FOLDER with host() == nullptr does not crash or touch settings.
        values.set("browse.filterType", 0, 0.0f);
        CHECK(values.get("browse.filterType", 0) == 0.0f);
        CHECK(settings.size() == 5);
        REQUIRE(settings.save());
    }

    // Part B: Recreate BrowsePart against reloaded SettingsValues; open() & resume() restore PreviewService,
    // Engine routing/gain, and sort order; ephemeral filterType starts at 0 (FOLDER).
    {
        app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
        app::EngineHost engine(12, 4, 44100.0, app::EngineHost::ChannelMap::UnitCodecs);
        samples.attach(engine);
        app::SettingsValues reloaded(settingsFile);

        // Deliberately perturb service/engine away from persisted values to verify open() pushes SSOT.
        samples.preview().setEnabled(true);
        engine.engine().setPreviewPhonesOnly(false);
        engine.bridge().control(engine::bridge::ControlId::PreviewGain, 0.1f);
        engine.engine().processBlock();

        {
            Area a2(&samples);
            a2.ctx.settings = &reloaded;
            a2.ctx.engine = &engine;
            auto& values = a2.router.values();

            CHECK(values.get("browse.sort", 0) == 1.0f);
            CHECK(values.get("browse.preview", 0) == 0.0f);
            CHECK(values.get("browse.previewVolume", 0) == 88.0f);
            CHECK(values.get("browse.previewMonitor", 0) == 1.0f);
            CHECK(values.get("browse.loadTo", 0) == 2.0f);
            CHECK(values.get("browse.filterType", 0) == 0.0f);
            CHECK(values.get("browse.info", 0) == 0.0f);

            REQUIRE(a2.cmd("browse.open", 0));
            CHECK_FALSE(samples.preview().enabled());
            bool auxActive = false;
            bool phonesAuxActive = false;
            float sample = 0.0f;
            probePreviewOutput(engine, auxActive, phonesAuxActive, sample);
            CHECK(engine.engine().previewPhonesOnly());
            CHECK(phonesAuxActive);
            CHECK_FALSE(auxActive);
            CHECK(sample == Catch::Approx(88.0f / 127.0f).margin(1e-4f));

            // Sort Z->A persisted across recreation lists zeta.wav before alpha.wav.
            REQUIRE(a2.cmd("browse.toggle", 0, 1));
            const int samplesIdx = rowOf(a2.view<gui::screens::BrowseView>("browse"), "Samples");
            REQUIRE(samplesIdx > 0);
            REQUIRE(a2.cmd("browse.toggle", samplesIdx, 1));
            const auto* v = a2.view<gui::screens::BrowseView>("browse");
            const int alphaIdx = rowOf(v, "alpha.wav");
            const int zetaIdx = rowOf(v, "zeta.wav");
            REQUIRE(alphaIdx > 0);
            REQUIRE(zetaIdx > 0);
            CHECK(zetaIdx < alphaIdx);

            // External SettingsValues updates take effect on browse.resume().
            reloaded.set("browse.sort", 0, 0.0f);
            reloaded.set("browse.preview", 0, 1.0f);
            reloaded.set("browse.previewVolume", 0, 100.0f);
            reloaded.set("browse.previewMonitor", 0, 0.0f);
            reloaded.set("browse.loadTo", 0, 1.0f);
            REQUIRE(a2.cmd("browse.resume", 0));
            CHECK(samples.preview().enabled());
            CHECK(values.get("browse.loadTo", 0) == 1.0f);
            CHECK(values.get("browse.sort", 0) == 0.0f);
            probePreviewOutput(engine, auxActive, phonesAuxActive, sample);
            CHECK_FALSE(engine.engine().previewPhonesOnly());
            CHECK(auxActive);
            CHECK_FALSE(phonesAuxActive);
            CHECK(sample == Catch::Approx(100.0f / 127.0f).margin(1e-4f));

            v = a2.view<gui::screens::BrowseView>("browse");
            CHECK(rowOf(v, "alpha.wav") < rowOf(v, "zeta.wav"));

            // Part C: browse.setting(), browse.toggle(), and browse.search.* keep SettingsValues in sync.
            REQUIRE(a2.cmd("browse.setting", 1, 1));   // sort = Z->A
            REQUIRE(a2.cmd("browse.setting", 2, 0));   // preview = OFF
            REQUIRE(a2.cmd("browse.setting", 3, 127)); // previewVolume = 127
            REQUIRE(a2.cmd("browse.setting", 4, 1));   // previewMonitor = Headphones
            REQUIRE(a2.cmd("browse.setting", 5, 2));   // loadTo = FOLDER -> TRACKS
            CHECK(reloaded.get("browse.sort", 0) == 1.0f);
            CHECK(reloaded.get("browse.preview", 0) == 0.0f);
            CHECK(reloaded.get("browse.previewVolume", 0) == 127.0f);
            CHECK(reloaded.get("browse.previewMonitor", 0) == 1.0f);
            CHECK(reloaded.get("browse.loadTo", 0) == 2.0f);
            CHECK_FALSE(samples.preview().enabled());
            probePreviewOutput(engine, auxActive, phonesAuxActive, sample);
            CHECK(phonesAuxActive);
            CHECK(sample == Catch::Approx(1.0f).margin(1e-4f));

            REQUIRE(a2.cmd("browse.setting", 3, 0)); // previewVolume = 0
            probePreviewOutput(engine, auxActive, phonesAuxActive, sample);
            CHECK(sample == Catch::Approx(0.0f).margin(1e-4f));

            // browse.toggle updates browse.sort in SettingsValues and re-orders newly expanded folder.
            const int sIdx = rowOf(a2.view<gui::screens::BrowseView>("browse"), "Samples");
            REQUIRE(sIdx > 0);
            REQUIRE(a2.cmd("browse.toggle", sIdx, 0)); // collapse + sort = A->Z
            CHECK(reloaded.get("browse.sort", 0) == 0.0f);
            CHECK(values.get("browse.sort", 0) == 0.0f);
            REQUIRE(a2.cmd("browse.toggle", sIdx, 1)); // expand + sort = Z->A
            CHECK(reloaded.get("browse.sort", 0) == 1.0f);
            v = a2.view<gui::screens::BrowseView>("browse");
            CHECK(rowOf(v, "zeta.wav") < rowOf(v, "alpha.wav"));

            // browse.search.* flips ephemeral filterType to 1 without polluting SettingsValues.
            REQUIRE(a2.cmd("browse.search.alpha"));
            CHECK(values.get("browse.filterType", 0) == 1.0f);
            CHECK(reloaded.get("browse.filterType", 0) == 0.0f);
            CHECK(reloaded.size() == 5);
            REQUIRE(reloaded.save());
        }

        // Fresh BrowsePart after reload always starts with filterType = 0 (FOLDER).
        app::SettingsValues reloaded3(settingsFile);
        Area a3(&samples);
        a3.ctx.settings = &reloaded3;
        a3.ctx.engine = &engine;
        CHECK(a3.router.values().get("browse.filterType", 0) == 0.0f);
        CHECK(a3.router.values().get("browse.sort", 0) == 1.0f);
        CHECK(a3.router.values().get("browse.preview", 0) == 0.0f);
        CHECK(a3.router.values().get("browse.previewVolume", 0) == 0.0f);
        CHECK(a3.router.values().get("browse.previewMonitor", 0) == 1.0f);
        CHECK(a3.router.values().get("browse.loadTo", 0) == 2.0f);
        samples.detach();
    }

    int tmpCount = 0;
    for (const auto& entry : fs::directory_iterator(dir, ec))
        if (entry.path().extension() == ".tmp")
            ++tmpCount;
    CHECK(tmpCount == 0);
    fs::remove_all(dir, ec);
}

TEST_CASE("PR-BL08: BrowseKeys boundary fuzzing and browse.setting/toggle hostile values",
          "[app][track][browse][fuzz][pr-bl08]")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "pr-bl08-browse-fuzz";
    std::error_code ec;
    fs::remove_all(dir, ec);
    const auto lib = dir / "lib";
    fs::create_directories(lib / "Samples");
    writeWav(lib / "Samples" / "a.wav", 441);

    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    app::EngineHost engine(2, 0, 44100.0);
    samples.attach(engine);
    app::SettingsValues settings(dir / "settings.txt");
    Area a(&samples);
    a.ctx.settings = &settings;
    a.ctx.engine = &engine;
    auto& values = a.router.values();

    REQUIRE(a.cmd("browse.open", 0));

    struct KeyRange
    {
        std::string_view key;
        int idx;
        float maxVal;
        bool persistent;
    };
    constexpr std::array<KeyRange, 6> kWritable {{
        {"browse.filterType", 0, 1.0f, false},
        {"browse.sort", 1, 1.0f, true},
        {"browse.preview", 2, 1.0f, true},
        {"browse.previewVolume", 3, 127.0f, true},
        {"browse.previewMonitor", 4, 1.0f, true},
        {"browse.loadTo", 5, 2.0f, true},
    }};

    // Seed non-default baseline values so rejected non-finite writes prove preservation.
    values.set("browse.filterType", 0, 1.0f);
    values.set("browse.sort", 0, 1.0f);
    values.set("browse.preview", 0, 0.0f);
    values.set("browse.previewVolume", 0, 73.0f);
    values.set("browse.previewMonitor", 0, 1.0f);
    values.set("browse.loadTo", 0, 1.0f);

    const std::array<float, 4> nonFinite {
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::signaling_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
    };
    for (const auto& k : kWritable)
    {
        const float before = values.get(k.key, 0);
        for (const float bad : nonFinite)
        {
            INFO(k.key);
            values.set(k.key, 0, bad);
            CHECK(std::isfinite(values.get(k.key, 0)));
            CHECK(values.get(k.key, 0) == before);
            if (k.persistent)
                CHECK(settings.get(k.key, 0) == before);
        }
    }

    // Out-of-range and exact boundary clamping through BrowseKeys::set().
    for (const auto& k : kWritable)
    {
        INFO(k.key);
        for (const float low : {-FLT_MAX, -1e9f, -1.0f, 0.0f})
        {
            values.set(k.key, 0, low);
            CHECK(values.get(k.key, 0) == 0.0f);
            if (k.persistent)
                CHECK(settings.get(k.key, 0) == 0.0f);
        }
        for (const float high : {k.maxVal, k.maxVal + 1.0f, 1e9f, FLT_MAX})
        {
            values.set(k.key, 0, high);
            CHECK(values.get(k.key, 0) == k.maxVal);
            if (k.persistent)
                CHECK(settings.get(k.key, 0) == k.maxVal);
        }
    }

    // Rounding on integer/enum keys through BrowseKeys::set().
    values.set("browse.previewVolume", 0, 50.4f);
    CHECK(values.get("browse.previewVolume", 0) == 50.0f);
    CHECK(settings.get("browse.previewVolume", 0) == 50.0f);
    values.set("browse.previewVolume", 0, 50.6f);
    CHECK(values.get("browse.previewVolume", 0) == 51.0f);
    CHECK(settings.get("browse.previewVolume", 0) == 51.0f);
    values.set("browse.loadTo", 0, 1.4f);
    CHECK(values.get("browse.loadTo", 0) == 1.0f);
    values.set("browse.loadTo", 0, 1.6f);
    CHECK(values.get("browse.loadTo", 0) == 2.0f);

    // Read-only browse.info ignores writes via BrowseKeys and browse.setting.
    values.set("browse.info", 0, 42.0f);
    CHECK(values.get("browse.info", 0) == 0.0f);
    CHECK(a.cmd("browse.setting", 6, 42));
    CHECK(values.get("browse.info", 0) == 0.0f);
    CHECK(settings.get("browse.info", 0) == 0.0f);

    // Invalid setting indices are safe no-ops; extreme integer values clamp safely.
    CHECK(a.cmd("browse.setting", -1, 1));
    CHECK(a.cmd("browse.setting", 7, 1));
    CHECK(a.cmd("browse.setting", 99, 1));
    for (const auto& k : kWritable)
    {
        CHECK(a.cmd("browse.setting", k.idx, INT_MIN));
        CHECK(values.get(k.key, 0) == 0.0f);
        CHECK(a.cmd("browse.setting", k.idx, -1));
        CHECK(values.get(k.key, 0) == 0.0f);
        CHECK(a.cmd("browse.setting", k.idx, static_cast<int>(k.maxVal) + 1));
        CHECK(values.get(k.key, 0) == k.maxVal);
        CHECK(a.cmd("browse.setting", k.idx, INT_MAX));
        CHECK(values.get(k.key, 0) == k.maxVal);
        if (k.persistent)
            CHECK(settings.get(k.key, 0) == k.maxVal);
    }

    // browse.toggle clamps extreme sort values into [0, 1].
    REQUIRE(a.cmd("browse.toggle", 0, INT_MIN));
    CHECK(values.get("browse.sort", 0) == 0.0f);
    CHECK(settings.get("browse.sort", 0) == 0.0f);
    REQUIRE(a.cmd("browse.toggle", 0, INT_MAX));
    CHECK(values.get("browse.sort", 0) == 1.0f);
    CHECK(settings.get("browse.sort", 0) == 1.0f);
    REQUIRE(a.cmd("browse.toggle", 0, -1));
    CHECK(values.get("browse.sort", 0) == 0.0f);
    REQUIRE(a.cmd("browse.toggle", 0, 99));
    CHECK(values.get("browse.sort", 0) == 1.0f);

    samples.detach();
    fs::remove_all(dir, ec);
}

TEST_CASE("PR-BL08: Area fallback with settings == nullptr preserves browse values[] behavior",
          "[app][track][browse][fallback][pr-bl08]")
{
    // 1. Neither samples nor settings attached: BrowseKeys reads/writes/clamps values[] with zero null-deref.
    {
        Area aBare;
        REQUIRE(aBare.ctx.samples == nullptr);
        REQUIRE(aBare.ctx.settings == nullptr);
        auto& values = aBare.router.values();
        CHECK(values.get("browse.filterType", 0) == 0.0f);
        CHECK(values.get("browse.sort", 0) == 0.0f);
        CHECK(values.get("browse.preview", 0) == 1.0f);
        CHECK(values.get("browse.previewVolume", 0) == 50.0f);
        CHECK(values.get("browse.previewMonitor", 0) == 0.0f);
        CHECK(values.get("browse.loadTo", 0) == 0.0f);
        CHECK(values.get("browse.info", 0) == 0.0f);

        values.set("browse.sort", 0, 1.0f);
        values.set("browse.previewVolume", 0, 200.0f);
        values.set("browse.previewVolume", 0, std::numeric_limits<float>::quiet_NaN());
        values.set("browse.loadTo", 0, 2.0f);
        values.set("browse.info", 0, 9.0f);
        CHECK(values.get("browse.sort", 0) == 1.0f);
        CHECK(values.get("browse.previewVolume", 0) == 127.0f);
        CHECK(values.get("browse.loadTo", 0) == 2.0f);
        CHECK(values.get("browse.info", 0) == 0.0f);
    }

    // 2. Real SampleHost + EngineHost with settings == nullptr: values[] drives preview, routing, and sort order.
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "pr-bl08-browse-fallback";
    std::error_code ec;
    fs::remove_all(dir, ec);
    const auto lib = dir / "lib";
    fs::create_directories(lib / "Samples");
    writeWav(lib / "Samples" / "alpha.wav", 441);
    writeWav(lib / "Samples" / "zeta.wav", 441);

    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    app::EngineHost engine(12, 4, 44100.0, app::EngineHost::ChannelMap::UnitCodecs);
    samples.attach(engine);
    {
        Area a(&samples);
        REQUIRE(a.ctx.settings == nullptr);
        a.ctx.engine = &engine;
        auto& values = a.router.values();

        REQUIRE(a.cmd("browse.open", 0));
        CHECK(samples.preview().enabled());

        values.set("browse.sort", 0, 1.0f);
        values.set("browse.preview", 0, 0.0f);
        values.set("browse.previewVolume", 0, 90.0f);
        values.set("browse.previewMonitor", 0, 1.0f);
        values.set("browse.loadTo", 0, 2.0f);
        values.set("browse.previewMonitor", 0, std::numeric_limits<float>::infinity());
        values.set("browse.previewVolume", 0, -5.0f);

        CHECK(values.get("browse.sort", 0) == 1.0f);
        CHECK(values.get("browse.preview", 0) == 0.0f);
        CHECK(values.get("browse.previewVolume", 0) == 0.0f);
        CHECK(values.get("browse.previewMonitor", 0) == 1.0f);
        CHECK(values.get("browse.loadTo", 0) == 2.0f);
        CHECK_FALSE(samples.preview().enabled());
        engine.engine().processBlock();
        CHECK(engine.engine().previewPhonesOnly());

        // resume() keeps values[] fallback intact and expands in Z->A order.
        REQUIRE(a.cmd("browse.resume", 0));
        CHECK_FALSE(samples.preview().enabled());
        CHECK(engine.engine().previewPhonesOnly());
        REQUIRE(a.cmd("browse.toggle", 0, 1));
        auto rowOf = [&](std::string_view name)
        {
            const auto* b = a.view<gui::screens::BrowseView>("browse");
            for (std::size_t i = 0; i < b->rows.size(); ++i)
                if (b->rows[i].name == name)
                    return static_cast<int>(i);
            return -1;
        };
        const int sIdx = rowOf("Samples");
        REQUIRE(sIdx > 0);
        REQUIRE(a.cmd("browse.toggle", sIdx, 1));
        CHECK(rowOf("zeta.wav") < rowOf("alpha.wav"));

        REQUIRE(a.cmd("browse.setting", 1, 0));
        REQUIRE(a.cmd("browse.setting", 2, 1));
        REQUIRE(a.cmd("browse.setting", 4, 0));
        CHECK(values.get("browse.sort", 0) == 0.0f);
        CHECK(samples.preview().enabled());
        engine.engine().processBlock();
        CHECK_FALSE(engine.engine().previewPhonesOnly());
    }
    samples.detach();
    fs::remove_all(dir, ec);
}
