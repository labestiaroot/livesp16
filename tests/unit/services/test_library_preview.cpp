// Preview feed (LIB-011, UID-677; ported from v1 tests/unit/library/test_preview.cpp): the focus settles 120 ms
// before a decode starts, a new focus cancels the old one, PREVIEW off is silent and switching it on plays the focused
// file once, preview buffers are freed once the engine lets go, a resident file previews from the pool.
#include "LibraryTestAudio.h"

#include "services/library/PreviewService.h"

#include <catch_amalgamated.hpp>

using namespace services::library;
namespace fs = std::filesystem;

namespace
{
fs::path writeSample(const fs::path& file, std::int64_t frames, double hz)
{
    libtest::Spec s;
    REQUIRE(libtest::writeFile(file, libtest::encode(s, {libtest::sine(frames, hz, 44100)})));
    return file;
}

// The engine's preview slot: one reference while installed.
struct PreviewSlot
{
    ~PreviewSlot() { dsp::release(installed); }
    bool play(const dsp::SampleBuffer* b)
    {
        if (! accept && b != nullptr)
            return false;
        dsp::retain(b);
        dsp::release(std::exchange(installed, b));
        ++plays;
        return true;
    }
    const dsp::SampleBuffer* installed = nullptr;
    int plays = 0;
    bool accept = true;
};

struct Fixture
{
    libtest::TempDir tmp {"preview"};
    Workers workers {2};
    SamplePool pool {workers};
    PreviewSlot engine;
    double now = 0;
    PreviewService preview {pool, workers, 44100, [this] { return now; }};
    Fixture()
    {
        preview.onPlay = [this](const dsp::SampleBuffer* b) { return engine.play(b); };
    }
    ~Fixture()
    {
        workers.drain();
        preview.stop();
    }
};
} // namespace

TEST_CASE("lib.preview: debounced focus, cancel on refocus, stop", "[library][preview]")
{
    Fixture f;
    const auto a = writeSample(f.tmp / "a.wav", 44100 * 40, 100); // 40 s: 30 s decoded
    const auto b = writeSample(f.tmp / "b.wav", 2000, 200);
    f.preview.focus(a);
    f.now = 100;
    f.preview.tick();
    f.workers.drain();
    CHECK(f.engine.plays == 0); // still settling

    f.preview.focus(b); // fast scrolling: a never plays
    f.now = 150;
    f.preview.tick();
    f.now = 210;
    f.preview.tick();
    f.workers.drain();
    CHECK(f.engine.plays == 0);
    f.now = 221;
    f.preview.tick();
    f.workers.drain();
    REQUIRE(f.engine.plays == 1);
    REQUIRE(f.engine.installed != nullptr);
    CHECK(f.engine.installed->frames == 2000);
    CHECK(f.preview.playing() == b);

    f.preview.focus(a);
    f.now = 500;
    f.preview.tick();
    f.workers.drain();
    REQUIRE(f.engine.installed != nullptr);
    CHECK(f.engine.installed->frames == 44100 * 30); // the first 30 s only
    f.preview.tick();
    CHECK(f.preview.ownedBuffers() == 1); // b's buffer was released by the engine and freed

    f.preview.stop();
    CHECK(f.engine.installed == nullptr);
    CHECK(f.preview.playing().empty());
    f.preview.tick();
    CHECK(f.preview.ownedBuffers() == 0);
}

TEST_CASE("lib.preview: PREVIEW off is silent, switching it on plays at once; pooled, folders, damaged files",
          "[library][preview]")
{
    Fixture f;
    const auto a = writeSample(f.tmp / "a.wav", 1000, 100);
    f.preview.setEnabled(false);
    f.preview.focus(a);
    f.now = 1000;
    f.preview.tick();
    f.workers.drain();
    CHECK(f.engine.installed == nullptr);
    f.preview.setEnabled(true); // no debounce
    f.workers.drain();
    CHECK(f.engine.installed != nullptr);

    // A resident file previews from the pool (no decode, no own buffer).
    const auto c = writeSample(f.tmp / "c.wav", 3000, 100);
    SampleHandle pooled;
    f.pool.request({c, 44100}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
        if (r)
            pooled = std::move(r.value());
    });
    f.workers.drain();
    f.now = 2000;
    f.preview.focus(c);
    f.now = 2200;
    f.preview.tick();
    CHECK(f.engine.installed == pooled.get());
    f.preview.tick();
    CHECK(f.preview.ownedBuffers() == 0);

    // Focus on a folder stops; an undecodable file reports and stays silent.
    f.preview.focus(f.tmp.dir());
    CHECK(f.engine.installed == nullptr);
    std::string error;
    f.preview.onError = [&](const base::Error& e) { error = e.message; };
    const auto bad = f.tmp / "bad.wav";
    REQUIRE(libtest::writeFile(bad, {'n', 'o', 'p', 'e', ' ', 'n', 'o', 'p', 'e', ' ', 'n', 'o', 'p', 'e'}));
    f.now = 3000;
    f.preview.focus(bad);
    f.now = 3200;
    f.preview.tick();
    f.workers.drain();
    CHECK_FALSE(error.empty());
    CHECK(f.engine.installed == nullptr);

    // A refused hand-over (the engine's queue full) is retried on tick() with a bounded budget (SSOT-09):
    // while accept stays false, kMaxPublishRetries+1 ticks exhaust the budget and reclaim with zero leak.
    f.engine.accept = false;
    f.preview.focus(a);
    f.now = 4000;
    f.preview.tick();
    f.workers.drain();
    CHECK(f.preview.playing().empty());
    for (int i = 0; i < PreviewService::kMaxPublishRetries + 1; ++i)
        f.preview.tick();
    CHECK(f.preview.ownedBuffers() == 0);

    // If the sink becomes ready before exhaustion, the held preview publishes cleanly on the next tick.
    f.engine.accept = false;
    f.preview.stop();
    f.preview.focus(a);
    f.now = 5000;
    f.preview.tick();
    f.workers.drain();
    CHECK(f.preview.playing().empty());
    f.preview.tick(); // fails once (retry 1) while still refused
    CHECK(f.preview.playing().empty());
    f.engine.accept = true;
    f.preview.tick(); // next tick succeeds
    CHECK_FALSE(f.preview.playing().empty());
    f.preview.stop();
    f.preview.tick();
    CHECK(f.preview.ownedBuffers() == 0);
}
