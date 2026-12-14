// PR-E1E-4 CLAP host memory, ARM alignment, DSO/timer lifetime & RT hardening: regression tests written
// against the production host APIs (no source-text inspection). Covers OutputEvents::tryPush size checks
// (P0-2C), timer pump churn (P0-2D), Choke/AllOff delivery with nothing held (P1-2E), the main-thread guard
// of host callbacks (P1-2E) and port/parameter caps plus a NaN/extreme-proof transport (P1-2E / P3).
#include "PluginTestUtil.h"

#include "plugin/clap/Events.h"

#include <clap/events.h>
#include <clap/ext/params.h>
#include <clap/ext/preset-load.h>
#include <clap/ext/remote-controls.h>
#include <clap/ext/state.h>
#include <clap/ext/timer-support.h>

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <thread>

using plugin::clap::OutputEvents;
using NK = engine::notes::NoteKind;

namespace
{
clap_event_header_t makeHeader(std::uint32_t size, std::uint16_t type, std::uint32_t space) noexcept
{
    clap_event_header_t hdr {};
    hdr.size = size;
    hdr.time = 0;
    hdr.space_id = space;
    hdr.type = type;
    hdr.flags = 0;
    return hdr;
}

// A header-only event buffer: a size-checked push must refuse it from the size field alone, without
// reading past the header (ASan/UBSan fail a build that does).
std::array<std::byte, sizeof(clap_event_header_t)> headerOnly(std::uint32_t size, std::uint16_t type)
{
    std::array<std::byte, sizeof(clap_event_header_t)> buf {};
    const clap_event_header_t hdr = makeHeader(size, type, CLAP_CORE_EVENT_SPACE_ID);
    std::memcpy(buf.data(), &hdr, sizeof hdr);
    return buf;
}

const clap_event_header_t* asHeader(const std::array<std::byte, sizeof(clap_event_header_t)>& buf) noexcept
{
    return reinterpret_cast<const clap_event_header_t*>(buf.data());
}
} // namespace

TEST_CASE("pr-e1e4: output events reject undersized plugin events without reading past them",
          "[plugin][pr-e1e4]")
{
    OutputEvents out;
    const clap_output_events_t* list = out.list();
    REQUIRE(list != nullptr);
    REQUIRE(list->try_push != nullptr);

    SECTION("null inputs never dereference")
    {
        clap_event_param_gesture_t g {};
        g.header = makeHeader(sizeof g, CLAP_EVENT_PARAM_GESTURE_BEGIN, CLAP_CORE_EVENT_SPACE_ID);
        CHECK_FALSE(list->try_push(nullptr, nullptr));
        CHECK_FALSE(list->try_push(list, nullptr));
        CHECK_FALSE(list->try_push(nullptr, &g.header));
        CHECK(out.paramCount() == 0u);
        CHECK(out.noteEnds() == 0u);
    }

    SECTION("undersized gesture and note-end events are refused")
    {
        const auto tinyBegin = headerOnly(sizeof(clap_event_header_t), CLAP_EVENT_PARAM_GESTURE_BEGIN);
        const auto tinyEnd = headerOnly(sizeof(clap_event_header_t), CLAP_EVENT_PARAM_GESTURE_END);
        const auto tinyNoteEnd = headerOnly(sizeof(clap_event_header_t), CLAP_EVENT_NOTE_END);
        const auto tinyValue = headerOnly(sizeof(clap_event_header_t), CLAP_EVENT_PARAM_VALUE);
        CHECK_FALSE(list->try_push(list, asHeader(tinyBegin)));
        CHECK_FALSE(list->try_push(list, asHeader(tinyEnd)));
        CHECK_FALSE(list->try_push(list, asHeader(tinyNoteEnd)));
        CHECK_FALSE(list->try_push(list, asHeader(tinyValue)));
        // Smaller than a header, and one byte short of a gesture: still refused.
        const auto smaller = headerOnly(sizeof(clap_event_header_t) - 1, CLAP_EVENT_PARAM_GESTURE_BEGIN);
        CHECK_FALSE(list->try_push(list, asHeader(smaller)));
        const auto shortGesture =
            headerOnly(sizeof(clap_event_param_gesture_t) - 1, CLAP_EVENT_PARAM_GESTURE_BEGIN);
        CHECK_FALSE(list->try_push(list, asHeader(shortGesture)));
        const auto shortNote = headerOnly(sizeof(clap_event_note_t) - 1, CLAP_EVENT_NOTE_END);
        CHECK_FALSE(list->try_push(list, asHeader(shortNote)));
        CHECK(out.paramCount() == 0u);
        CHECK(out.noteEnds() == 0u);
    }

    SECTION("well-formed gesture and note-end events are accepted")
    {
        clap_event_param_gesture_t begin {};
        begin.header = makeHeader(sizeof begin, CLAP_EVENT_PARAM_GESTURE_BEGIN, CLAP_CORE_EVENT_SPACE_ID);
        begin.param_id = 7;
        CHECK(list->try_push(list, &begin.header));
        clap_event_param_gesture_t end {};
        end.header = makeHeader(sizeof end, CLAP_EVENT_PARAM_GESTURE_END, CLAP_CORE_EVENT_SPACE_ID);
        end.param_id = 7;
        CHECK(list->try_push(list, &end.header));
        REQUIRE(out.paramCount() == 2u);
        CHECK(out.param(0).kind == OutputEvents::Param::Begin);
        CHECK(out.param(0).id == 7u);
        CHECK(out.param(1).kind == OutputEvents::Param::End);
        CHECK(out.param(1).id == 7u);

        clap_event_note_t note {};
        note.header = makeHeader(sizeof note, CLAP_EVENT_NOTE_END, CLAP_CORE_EVENT_SPACE_ID);
        note.note_id = 9;
        note.port_index = 0;
        CHECK(list->try_push(list, &note.header));
        REQUIRE(out.noteEnds() == 1u);
        CHECK(out.noteEnd(0).note_id == 9);

        // A foreign event space is accepted and ignored: nothing of ours is recorded.
        const clap_event_header_t foreign = makeHeader(sizeof(clap_event_header_t) + 4, CLAP_EVENT_PARAM_VALUE,
                                                      CLAP_CORE_EVENT_SPACE_ID + 1);
        CHECK(list->try_push(list, &foreign));
        CHECK(out.paramCount() == 2u);
        CHECK(out.noteEnds() == 1u);
    }

    SECTION("the lists are capped instead of growing")
    {
        std::uint32_t acceptedParams = 0;
        for (std::uint32_t i = 0; i < OutputEvents::kCapacity; ++i)
        {
            clap_event_param_gesture_t g {};
            g.header = makeHeader(sizeof g, CLAP_EVENT_PARAM_GESTURE_BEGIN, CLAP_CORE_EVENT_SPACE_ID);
            g.param_id = i;
            acceptedParams += list->try_push(list, &g.header) ? 1u : 0u;
        }
        CHECK(acceptedParams == OutputEvents::kCapacity);
        CHECK(out.paramCount() == OutputEvents::kCapacity);
        clap_event_param_gesture_t overflow {};
        overflow.header =
            makeHeader(sizeof overflow, CLAP_EVENT_PARAM_GESTURE_BEGIN, CLAP_CORE_EVENT_SPACE_ID);
        overflow.param_id = 999;
        CHECK_FALSE(list->try_push(list, &overflow.header));

        std::uint32_t acceptedEnds = 0;
        for (std::uint32_t i = 0; i < OutputEvents::kCapacity; ++i)
        {
            clap_event_note_t n {};
            n.header = makeHeader(sizeof n, CLAP_EVENT_NOTE_END, CLAP_CORE_EVENT_SPACE_ID);
            n.note_id = static_cast<std::int32_t>(i);
            acceptedEnds += list->try_push(list, &n.header) ? 1u : 0u;
        }
        CHECK(acceptedEnds == OutputEvents::kCapacity);
        CHECK(out.noteEnds() == OutputEvents::kCapacity);
        clap_event_note_t endOverflow {};
        endOverflow.header = makeHeader(sizeof endOverflow, CLAP_EVENT_NOTE_END, CLAP_CORE_EVENT_SPACE_ID);
        CHECK_FALSE(list->try_push(list, &endOverflow.header));

        out.clear();
        CHECK(out.paramCount() == 0u);
        CHECK(out.noteEnds() == 0u);
    }
}

TEST_CASE("pr-e1e4: timer registration churn across idle pumps never loses or double-fires",
          "[plugin][pr-e1e4]")
{
    plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
    auto& fx = plugintest::introspect(*h.inst);
    fx.reset();
    const auto* timers = static_cast<const clap_host_timer_support_t*>(
        h.inst->host()->get_extension(h.inst->host(), CLAP_EXT_TIMER_SUPPORT));
    REQUIRE(timers != nullptr);

    // The fixture registers one 10 ms timer at init; three more join it here.
    clap_id a = CLAP_INVALID_ID, b = CLAP_INVALID_ID, c = CLAP_INVALID_ID;
    REQUIRE(timers->register_timer(h.inst->host(), 10, &a));
    REQUIRE(timers->register_timer(h.inst->host(), 10, &b));
    REQUIRE(timers->register_timer(h.inst->host(), 10, &c));
    CHECK(a != CLAP_INVALID_ID);
    CHECK(b != CLAP_INVALID_ID);
    CHECK(c != CLAP_INVALID_ID);
    CHECK(a != b);
    CHECK(b != c);
    // A zero period is clamped, not refused; a null id slot is refused.
    clap_id clamped = CLAP_INVALID_ID;
    CHECK(timers->register_timer(h.inst->host(), 0, &clamped));
    CHECK(clamped != CLAP_INVALID_ID);
    CHECK_FALSE(timers->register_timer(h.inst->host(), 10, nullptr));
    CHECK(timers->unregister_timer(h.inst->host(), clamped));

    h.inst->idle(0); // every due timer fires once: the fixture's own plus the three above
    CHECK(fx.timerTicks.load() == 4);

    CHECK(timers->unregister_timer(h.inst->host(), b)); // gone: no second call, no stale fire
    CHECK_FALSE(timers->unregister_timer(h.inst->host(), b));
    CHECK_FALSE(timers->unregister_timer(h.inst->host(), 0xFFFFFFFEu));
    h.inst->idle(50);
    CHECK(fx.timerTicks.load() == 7);

    // Worst-case churn around the pump (the fixture's on_timer never mutates the list itself, so the
    // test drives registrations and unregistrations between pumps, exercising the snapshot path).
    const int before = fx.timerTicks.load();
    std::uint32_t now = 60;
    for (std::uint32_t i = 0; i < 50u; ++i)
    {
        clap_id id = CLAP_INVALID_ID;
        REQUIRE(timers->register_timer(h.inst->host(), 1, &id));
        h.inst->idle(now);
        now += 7u;
        CHECK(timers->unregister_timer(h.inst->host(), id));
    }
    CHECK(fx.timerTicks.load() > before);
    CHECK(h.inst->hostThreadViolations() == 0u);
    CHECK(h.inst->pluginThreadViolations() == 0u);
}

TEST_CASE("pr-e1e4: choke and all-off reach the plugin with nothing held", "[plugin][pr-e1e4]")
{
    SECTION("CLAP: a wildcard choke fires with nothing held")
    {
        plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
        auto& fx = plugintest::introspect(*h.inst);
        fx.reset();
        plugintest::Block out;
        h.audio.run([&] {
            h.inst->pushNote(plugintest::note(NK::Choke, 0, 60, 0, 0));
            out.wrote = h.inst->process(h.ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
        CHECK(out.wrote);
        CHECK(fx.chokes.load() == 1);
        CHECK(fx.lastOffNoteId.load() == -1);
    }
    SECTION("CLAP: a choke by id fires with nothing held")
    {
        plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
        auto& fx = plugintest::introspect(*h.inst);
        fx.reset();
        plugintest::Block out;
        h.audio.run([&] {
            h.inst->pushNote(plugintest::note(NK::Choke, 4, 62, 0, 77));
            out.wrote = h.inst->process(h.ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
        CHECK(out.wrote);
        CHECK(fx.chokes.load() == 1);
        CHECK(fx.lastOffNoteId.load() == 77);
    }
    SECTION("CLAP: all-off releases with nothing held")
    {
        plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
        auto& fx = plugintest::introspect(*h.inst);
        fx.reset();
        plugintest::Block out;
        h.audio.run([&] {
            h.inst->pushNote(plugintest::note(NK::AllOff, 1, 60, 0, 0));
            out.wrote = h.inst->process(h.ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
        CHECK(fx.noteOffs.load() == 1);
        CHECK(fx.chokes.load() == 0);
    }
    SECTION("CLAP: a lone note-off of nothing is still swallowed")
    {
        plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
        auto& fx = plugintest::introspect(*h.inst);
        fx.reset();
        plugintest::Block out;
        h.audio.run([&] {
            h.inst->pushNote(plugintest::note(NK::Off, 0, 60, 0, 1));
            out.wrote = h.inst->process(h.ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
        CHECK_FALSE(out.wrote); // asleep, nothing queued: the release is not worth waking for
        CHECK(fx.noteOffs.load() == 0);
    }
    SECTION("MIDI: choke and all-off arrive as controller messages with nothing held")
    {
        plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.midi");
        auto& fx = plugintest::introspect(*h.inst);
        fx.reset();
        plugintest::Block out;
        h.audio.run([&] {
            h.inst->pushNote(plugintest::note(NK::Choke, 0, 60, 0, 0));
            out.wrote = h.inst->process(h.ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
        CHECK(fx.midiCcs.load() == 1); // All Sound Off (CC 120)
        h.audio.run([&] {
            h.inst->pushNote(plugintest::note(NK::AllOff, 1, 60, 0, 0));
            out.wrote = h.inst->process(h.ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
        CHECK(fx.midiCcs.load() == 2); // All Notes Off (CC 123)
    }
}

TEST_CASE("pr-e1e4: off-main-thread host callbacks fail safe without touching main-thread state",
          "[plugin][pr-e1e4]")
{
    plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
    auto& fx = plugintest::introspect(*h.inst);
    fx.reset();
    const clap_host_t* host = h.inst->host();
    const auto* timers = static_cast<const clap_host_timer_support_t*>(
        host->get_extension(host, CLAP_EXT_TIMER_SUPPORT));
    const auto* params = static_cast<const clap_host_params_t*>(host->get_extension(host, CLAP_EXT_PARAMS));
    const auto* state = static_cast<const clap_host_state_t*>(host->get_extension(host, CLAP_EXT_STATE));
    const auto* remote = static_cast<const clap_host_remote_controls_t*>(
        host->get_extension(host, CLAP_EXT_REMOTE_CONTROLS));
    const auto* presets = static_cast<const clap_host_preset_load_t*>(
        host->get_extension(host, CLAP_EXT_PRESET_LOAD));
    REQUIRE(timers != nullptr);
    REQUIRE(params != nullptr);
    REQUIRE(state != nullptr);
    REQUIRE(remote != nullptr);
    REQUIRE(presets != nullptr);

    const std::uint64_t hostBefore = h.inst->hostThreadViolations();
    const std::uint64_t pluginBefore = h.inst->pluginThreadViolations();
    const std::uint32_t serialBefore = h.inst->paramsChanged();
    CHECK(h.inst->suggestedPage() == CLAP_INVALID_ID);

    bool regOk = true;
    bool unregOk = true;
    clap_id untouched = CLAP_INVALID_ID;
    std::thread worker([&] {
        regOk = timers->register_timer(host, 10, &untouched); // refused: never touches the timer list
        unregOk = timers->unregister_timer(host, 1);          // refused: never mutates the timer list
        params->rescan(host, CLAP_PARAM_RESCAN_VALUES);       // refused: no rescan flag is set
        state->mark_dirty(host);                              // refused: the dirty flag is untouched
        remote->changed(host);                                // refused: no remote flag is set
        remote->suggest_page(host, 99);                       // refused: the suggested page is untouched
        presets->on_error(host, 0, nullptr, nullptr, 0, "off-thread-boom"); // lock-free handoff, no string write
        presets->loaded(host, 0, nullptr, nullptr);                          // refused: no loaded flag is set
    });
    worker.join();

    CHECK_FALSE(regOk);
    CHECK_FALSE(unregOk);
    CHECK(untouched == CLAP_INVALID_ID);
    CHECK(h.inst->pluginThreadViolations() > pluginBefore); // each refusal is counted
    CHECK(h.inst->hostThreadViolations() == hostBefore);    // the test, not the host, misused the thread
    CHECK(h.inst->takeRemoteControlsChanged() == false);
    CHECK(h.inst->suggestedPage() == CLAP_INVALID_ID);
    CHECK(h.inst->takePresetLoaded() == false);
    CHECK(h.inst->presetError().empty()); // the std::string was never touched off the main thread
    CHECK_FALSE(h.inst->stateDirty());

    h.inst->idle(11); // back on the main thread: the handoff drains, nothing else changed
    CHECK(h.inst->presetError() == "off-thread-boom");
    CHECK(h.inst->paramsChanged() == serialBefore);
    CHECK(h.inst->takeRemoteControlsChanged() == false);

    // The timer list survived the off-thread calls intact: main-thread use works as before.
    clap_id id = CLAP_INVALID_ID;
    CHECK(timers->register_timer(host, 5, &id));
    CHECK(id != CLAP_INVALID_ID);
    const int ticksBefore = fx.timerTicks.load();
    h.inst->idle(1000);
    CHECK(fx.timerTicks.load() > ticksBefore);
    CHECK(timers->unregister_timer(host, id));
}

TEST_CASE("pr-e1e4: port and parameter bounds hold; the transport survives hostile values",
          "[plugin][pr-e1e4]")
{
    plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
    plugintest::Hosted eff(plugintest::effectFixture(), "test.instrument");
    auto& probe = plugintest::introspect(*h.inst);
    probe.reset();

    // Untrusted counts are clamped at the host boundary (fixtures declare a few; the caps are the contract).
    CHECK(h.inst->params().size() <= 4096u);
    CHECK(eff.inst->params().size() <= 4096u);
    CHECK(h.inst->ports().inputs.size() <= 64u);
    CHECK(h.inst->ports().outputs.size() <= 64u);
    CHECK(h.inst->ports().inChannels <= 32u);
    CHECK(h.inst->ports().outChannels <= 32u);

    // Hostile transports: NaN, non-positive and infinite tempos fall back; huge or NaN positions are
    // clamped before any integer conversion (no overflow/UB, UBSan-clean).
    plugintest::Block out;
    const auto runTransport = [&](double bpm, double ppq, bool playing) {
        engine::BlockContext ctx;
        ctx.bpm = bpm;
        ctx.ppqStart = ppq;
        ctx.ppqEnd = ppq;
        ctx.playing = playing;
        ctx.startedThisBlock = true; // wake the sleeping plug-in so the transport reaches it
        h.audio.run([&] {
            out = plugintest::Block {};
            out.wrote = h.inst->process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
    };
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    runTransport(nan, 0.0, true);
    CHECK(probe.lastTempo.load() == 120.0);
    CHECK(probe.lastPlaying.load() == true);
    runTransport(-10.0, 0.0, true);
    CHECK(probe.lastTempo.load() == 120.0);
    runTransport(inf, 0.0, true);
    CHECK(probe.lastTempo.load() == 120.0);
    runTransport(96.0, 1.0e300, true); // far past int32 bars / int64 beats: clamped, no UB
    CHECK(probe.lastTempo.load() == 96.0);
    CHECK(probe.lastPlaying.load() == true);
    runTransport(96.0, -1.0e300, false);
    CHECK(probe.lastTempo.load() == 96.0);
    CHECK(probe.lastPlaying.load() == false);
    runTransport(100.0, nan, true);
    CHECK(probe.lastTempo.load() == 100.0);
    runTransport(100.0, inf, true);
    CHECK(probe.lastTempo.load() == 100.0);

    // A normal block afterwards still renders: the extremes left no stuck state behind.
    runTransport(120.0, 4.0, true);
    CHECK(probe.lastTempo.load() == 120.0);
    CHECK(h.inst->hostThreadViolations() == 0u);
    CHECK(h.inst->pluginThreadViolations() == 0u);
}
