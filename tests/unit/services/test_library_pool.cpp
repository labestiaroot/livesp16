// Sample pool, worker loads and the per-track slots (LIB-012/030/031; ported from v1 tests/unit/library/test_pool.cpp):
// the same file on 16 tracks is resident once, concurrent requests share one decode, editing a file on disk reloads
// it on every track, the memory limit refuses, references are counted and nothing is freed while referenced; cancel,
// progress, supersede, missing files, stock sidecars; worker loads end to end through the completion queue.
#include "LibraryTestAudio.h"

#include "services/interop/sp16/ValueTreeCodec.h"
#include "services/library/Decoder.h"
#include "services/library/TrackSamples.h"
#include "services/library/Workers.h"

#include <catch_amalgamated.hpp>

#include <chrono>
#include <cstring>
#include <map>
#include <thread>

using namespace services::library;
using base::SceneIndex;
using base::TrackIndex;
namespace fs = std::filesystem;

namespace
{
// Writes a generated sample (mono 16-bit sine unless told otherwise) and returns the file.
fs::path writeSample(const fs::path& file, std::int64_t frames = 4410, double hz = 440, int channels = 1,
                     double rate = 44100)
{
    libtest::Spec s;
    s.channels = channels;
    s.rate = rate;
    std::vector<std::vector<float>> src;
    for (int c = 0; c < channels; ++c)
        src.push_back(libtest::sine(frames, hz * (c + 1), rate));
    REQUIRE(libtest::writeFile(file, libtest::encode(s, src)));
    return file;
}

// The engine side as EngineBridge::installSample treats it: one reference per installed slot, the replaced one given
// back.
struct FakeEngine
{
    ~FakeEngine()
    {
        for (auto& [k, b] : slots)
            dsp::release(b);
    }
    void install(SceneIndex s, TrackIndex t, const dsp::SampleBuffer* b)
    {
        dsp::retain(b);
        auto& slot = slots[s.value() * base::kTracks + t.value()];
        dsp::release(std::exchange(slot, b));
        ++installs;
    }
    const dsp::SampleBuffer* at(int s, int t) const
    {
        const auto it = slots.find(s * base::kTracks + t);
        return it == slots.end() ? nullptr : it->second;
    }
    std::map<int, const dsp::SampleBuffer*> slots;
    int installs = 0;
};

struct Fixture
{
    explicit Fixture(SamplePool::Config config = {}) : pool(workers, config), tracks(pool, roots())
    {
        tracks.onInstalled = [this](SceneIndex s, TrackIndex t, const dsp::SampleBuffer* b) { engine.install(s, t, b); };
        pool.onReplaced = [this](const dsp::SampleBuffer* a, const dsp::SampleBuffer* b) { tracks.replace(a, b); };
    }
    ~Fixture()
    {
        workers.drain();
        tracks.clearAll();
    }
    SampleRoots roots() const
    {
        SampleRoots r;
        r.library = tmp.dir() / "Lib";
        r.bundle = tmp.dir() / "Song.sixteen";
        r.externals["INTERNAL"] = tmp.dir() / "emmc";
        return r;
    }
    fs::path samples() const { return tmp.dir() / "Lib" / "Samples"; }

    libtest::TempDir tmp {"pool"};
    Workers workers {2};
    FakeEngine engine; // destroyed after the slots and before the pool
    SamplePool pool;
    TrackSamples tracks;
};

SceneIndex sc(int s) { return SceneIndex {s}; }
TrackIndex tr(int t) { return TrackIndex {t}; }

std::unique_ptr<model::Project> projectWith(const std::vector<std::pair<int, model::SampleRef>>& tracks)
{
    auto p = model::newProject();
    for (const auto& [t, ref] : tracks)
    {
        if (p->sample(ref.id) == nullptr)
            p->samples.push_back(ref);
        p->scenes[0].tracks[static_cast<std::size_t>(t)].playback.sample = ref.id;
    }
    return p;
}
} // namespace

TEST_CASE("lib.pool: the same file on every track is resident once and installed on every slot", "[library][pool]")
{
    Fixture f;
    const auto file = writeSample(f.samples() / "kick.wav");
    model::SampleRef ref {"sha256:kick", "$Lib/Samples/kick.wav", "kick", {}};
    std::vector<std::pair<int, model::SampleRef>> all;
    for (int t = 0; t < base::kTracks; ++t)
        all.push_back({t, ref});
    auto project = projectWith(all);
    int done = 0;
    f.tracks.syncAll(*project, 44100, [&](SceneIndex, TrackIndex, base::Result<SampleHandle> r, const LoadInfo&) {
        CHECK(r.ok());
        ++done;
    });
    for (int t = 0; t < base::kTracks; ++t)
        CHECK(f.tracks.loading(sc(0), tr(t)));
    CHECK(f.pool.pendingCount() == 1); // one decode serves all of them
    f.workers.drain();
    CHECK(done == base::kTracks);
    CHECK(f.pool.bufferCount() == 1);
    const auto* buffer = f.tracks.current(sc(0), tr(0));
    REQUIRE(buffer != nullptr);
    for (int t = 0; t < base::kTracks; ++t)
    {
        CHECK(f.tracks.current(sc(0), tr(t)) == buffer);
        CHECK(f.engine.at(0, t) == buffer);
        CHECK_FALSE(f.tracks.loading(sc(0), tr(t)));
        CHECK(f.tracks.progress(sc(0), tr(t)) == 1.0f);
    }
    CHECK(buffer->refs.load() == 2u * base::kTracks); // the document's uses + the engine's slots
    CHECK(f.pool.residentBytes() == static_cast<std::int64_t>(dsp::sampleBufferBytes(buffer)));
    CHECK(f.pool.uses(file));
    CHECK(f.pool.find(file, 44100) == buffer);
    CHECK(f.pool.find(file, 48000) == nullptr);
    REQUIRE_FALSE(f.pool.overview(buffer).levels.empty());
    CHECK(f.pool.overview(buffer).levels.back().min.size() == 1);
    CHECK(f.pool.overview(buffer).levels.back().max[0] > 0.4f);

    // Syncing again changes nothing (no reload, no install).
    const int installs = f.engine.installs;
    f.tracks.syncAll(*project, 44100);
    CHECK(f.pool.pendingCount() == 0);
    CHECK(f.engine.installs == installs);

    // A second file with the same audio shares the buffer (content key).
    fs::copy_file(file, f.samples() / "kick copy.wav");
    bool shared = false;
    f.pool.request({f.samples() / "kick copy.wav", 44100}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
        shared = r.ok() && r.value().get() == buffer;
    });
    f.workers.drain();
    CHECK(shared);
    CHECK(f.pool.bufferCount() == 1);
}

TEST_CASE("lib.pool: requests for one file while it decodes are served by one decode", "[library][pool]")
{
    Fixture f;
    const auto file = writeSample(f.samples() / "a.wav", 44100);
    std::vector<const dsp::SampleBuffer*> got;
    std::string id;
    for (int i = 0; i < 5; ++i)
        f.pool.request({file, 44100, i == 4}, [&, i](base::Result<SampleHandle> r, const LoadInfo& info) {
            REQUIRE(r.ok());
            got.push_back(r.value().get());
            if (i == 4)
                id = info.contentId;
        });
    CHECK(f.pool.pendingCount() == 1);
    CHECK(f.pool.bufferCount() == 0); // nothing is delivered inside request()
    f.workers.drain();
    REQUIRE(got.size() == 5);
    for (const auto* h : got)
        CHECK(h == got[0]);
    CHECK(id == contentIdOfFile(file).value());
    CHECK(got[0]->refs.load() == 0); // nobody kept it: cached, not freed
    CHECK(f.pool.bufferCount() == 1);
    CHECK(f.pool.cachedBytes() == f.pool.residentBytes());

    // Cached: served without decoding, on the next pump; the hash is kept.
    bool cached = false;
    std::string again;
    f.pool.request({file, 44100, true}, [&](base::Result<SampleHandle>, const LoadInfo& info) {
        cached = info.cached;
        again = info.contentId;
    });
    CHECK_FALSE(cached);
    f.workers.drain();
    CHECK(cached);
    CHECK(again == id);

    // Another engine rate is another buffer (resampled).
    const dsp::SampleBuffer* at48 = nullptr;
    f.pool.request({file, 48000}, [&](base::Result<SampleHandle> r, const LoadInfo& info) {
        REQUIRE(r.ok());
        at48 = r.value().get();
        CHECK(info.resampled);
    });
    f.workers.drain();
    REQUIRE(at48 != nullptr);
    CHECK(at48 != got[0]);
    CHECK(at48->sampleRate == 48000);
    CHECK(at48->frames == 48000);
    CHECK(f.pool.bufferCount() == 2);
    CHECK(f.pool.purge() == 2);
    CHECK(f.pool.residentBytes() == 0);
}

TEST_CASE("lib.pool: editing a file on disk reloads it on every track", "[library][pool]")
{
    Fixture f;
    const auto file = writeSample(f.samples() / "loop.wav", 4410, 440);
    model::SampleRef ref {"sha256:loop", "$Lib/Samples/loop.wav", "loop", {}};
    auto project = projectWith({{2, ref}, {9, ref}});
    f.tracks.syncAll(*project, 44100);
    f.workers.drain();
    const auto* before = f.tracks.current(sc(0), tr(2));
    REQUIRE(before != nullptr);

    f.pool.reloadAllIfChanged(); // unchanged file: nothing happens
    f.workers.drain();
    CHECK(f.tracks.current(sc(0), tr(2)) == before);

    writeSample(file, 8820, 880); // edited (new size and content)
    fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(5));
    f.pool.reloadIfChanged(file);
    f.workers.drain();
    const auto* after = f.tracks.current(sc(0), tr(2));
    REQUIRE(after != nullptr);
    CHECK(after != before);
    CHECK(after->frames == 8820);
    CHECK(f.tracks.current(sc(0), tr(9)) == after);
    CHECK(f.engine.at(0, 2) == after);
    CHECK(f.engine.at(0, 9) == after);
    CHECK(before->refs.load() == 0);
    CHECK(f.pool.collect() == 1); // the replaced buffer goes at once
    CHECK(f.pool.bufferCount() == 1);
}

TEST_CASE("lib.pool: the memory limit refuses a sample; unreferenced buffers are evicted first", "[library][pool]")
{
    SamplePool::Config config;
    config.limitBytes = 180 * 1024; // room for one 1.5 s mono Int16 sample (~132 KB), not two
    config.cacheBytes = 0;
    Fixture f(config);
    const auto a = writeSample(f.samples() / "a.wav", 66150, 100);
    const auto b = writeSample(f.samples() / "b.wav", 66150, 200);
    SampleHandle held;
    f.pool.request({a, 44100}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
        REQUIRE(r.ok());
        held = r.value();
    });
    f.workers.drain();
    std::string error;
    f.pool.request({b, 44100}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
        if (! r)
            error = r.error().message;
    });
    f.workers.drain();
    CHECK(error == Decoder::kNoMemory);
    CHECK(f.pool.residentBytes() <= f.pool.limitBytes());

    held.reset(); // a is unreferenced now: b may evict it
    bool ok = false;
    f.pool.request({b, 44100}, [&](base::Result<SampleHandle> r, const LoadInfo&) { ok = r.ok(); });
    f.workers.drain();
    CHECK(ok);
    CHECK(f.pool.find(a, 44100) == nullptr);
    CHECK(f.pool.bufferCount() == 1);
    CHECK(f.pool.collect() == 1); // cache budget 0: b (unreferenced) goes too
    CHECK(f.pool.collect() == 0); // nothing reached zero since
    CHECK(f.pool.residentBytes() == 0);
}

TEST_CASE("lib.pool: a cancelled request gets Cancelled at once; the decode stops when nobody waits",
          "[library][pool]")
{
    Fixture f;
    const auto file = writeSample(f.samples() / "long.wav", 44100 * 20, 100, 2); // 20 s stereo
    std::vector<std::string> results;
    const auto a = f.pool.request({file, 48000}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
        results.push_back(r ? "ok" : r.error().message);
    });
    const auto b = f.pool.request({file, 48000}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
        results.push_back(r ? "ok" : r.error().message);
    });
    CHECK(f.pool.progress(a) >= 0.0f);
    CHECK(f.pool.progress(a) <= 1.0f);
    f.pool.cancel(a);
    REQUIRE(results.size() == 1);
    CHECK(results[0] == Decoder::kCancelled);
    CHECK(f.pool.progress(a) == 1.0f); // unknown now
    f.pool.cancel(a);                  // twice: nothing
    f.pool.cancel(b);
    REQUIRE(results.size() == 2);
    f.workers.drain();
    CHECK(results.size() == 2); // no late delivery
    // A request after the cancel decodes afresh (never joins the cancelled job).
    bool ok = false;
    f.pool.request({file, 48000}, [&](base::Result<SampleHandle> r, const LoadInfo&) { ok = r.ok(); });
    f.workers.drain();
    CHECK(ok);
}

TEST_CASE("lib.tracks: loads install, supersede and clear slots; missing files and ids report an error",
          "[library][tracks]")
{
    Fixture f;
    writeSample(f.samples() / "a.wav", 1000, 100);
    writeSample(f.samples() / "b.wav", 1000, 300);
    model::SampleRef a {"sha256:a", "$Lib/Samples/a.wav", "a", {}};
    model::SampleRef b {"sha256:b", "$Lib/Samples/b.wav", "b", {}};
    model::SampleRef gone {"sha256:c", "$Lib/Samples/gone.wav", "gone", {}};
    auto project = projectWith({{3, a}});
    f.tracks.sync(*project, sc(0), tr(3), 44100);
    CHECK(f.tracks.loading(sc(0), tr(3)));
    CHECK(f.tracks.path(sc(0), tr(3)) == a.path);
    f.workers.drain();
    const auto* ba = f.tracks.current(sc(0), tr(3));
    REQUIRE(ba != nullptr);
    CHECK(f.engine.at(0, 3) == ba);

    // Two quick changes: only the last one is installed, and only its done runs.
    project->samples.push_back(b);
    std::vector<std::string> done;
    auto record = [&](SceneIndex, TrackIndex, base::Result<SampleHandle> r, const LoadInfo& info) {
        done.push_back(r ? info.file.filename().string() : r.error().message);
    };
    project->scenes[0].tracks[3].playback.sample = b.id;
    f.tracks.sync(*project, sc(0), tr(3), 44100, record);
    project->scenes[0].tracks[3].playback.sample = a.id;
    f.tracks.sync(*project, sc(0), tr(3), 44100, record); // same as held, but a load is in flight: supersedes it
    f.workers.drain();
    CHECK(f.tracks.current(sc(0), tr(3)) == ba);
    CHECK(done == std::vector<std::string> {"a.wav"});

    project->scenes[0].tracks[3].playback.sample = {};
    f.tracks.sync(*project, sc(0), tr(3), 44100);
    CHECK(f.tracks.current(sc(0), tr(3)) == nullptr);
    CHECK(f.engine.at(0, 3) == nullptr);
    CHECK(ba->refs.load() == 0);

    // A file that is gone, an id the pool does not list, a path outside every root: errors, empty slots.
    project->samples.push_back(gone);
    project->scenes[0].tracks[4].playback.sample = gone.id;
    project->scenes[0].tracks[5].playback.sample = "sha256:unknown";
    done.clear();
    f.tracks.sync(*project, sc(0), tr(4), 44100, record);
    f.tracks.sync(*project, sc(0), tr(5), 44100, record);
    f.tracks.load(sc(1), tr(0), "$Lib/../../etc/passwd", 44100, record);
    f.workers.drain();
    CHECK(done == std::vector<std::string>(3, SamplePool::kNotFound));
    CHECK(f.tracks.current(sc(0), tr(4)) == nullptr);
    CHECK(f.tracks.error(sc(0), tr(4)) == SamplePool::kNotFound);
    CHECK(f.tracks.error(sc(1), tr(0)) == SamplePool::kNotFound);
    // The failed slot is not retried by every sync (only an explicit load or a model change retries).
    f.tracks.sync(*project, sc(0), tr(4), 44100, record);
    CHECK_FALSE(f.tracks.loading(sc(0), tr(4)));

    // A non-SAMPLE track plays no sample.
    project->scenes[0].tracks[6].playback.sample = b.id;
    project->scenes[0].tracks[6].type = model::TrackType::Midi;
    f.tracks.sync(*project, sc(0), tr(6), 44100);
    CHECK_FALSE(f.tracks.loading(sc(0), tr(6)));

    // cancel() keeps what the slot holds.
    f.tracks.load(sc(2), tr(0), b.path, 44100);
    f.workers.drain();
    const auto* bb = f.tracks.current(sc(2), tr(0));
    REQUIRE(bb != nullptr);
    f.tracks.load(sc(2), tr(0), a.path, 44100, record);
    f.tracks.cancel(sc(2), tr(0));
    f.workers.drain();
    CHECK(f.tracks.current(sc(2), tr(0)) == bb);
    CHECK_FALSE(f.tracks.loading(sc(2), tr(0)));
}

TEST_CASE("lib.tracks: a BROWSE load hashes the file and makes its pool entry; aliases and the bundle resolve",
          "[library][tracks]")
{
    Fixture f;
    const auto file = writeSample(f.samples() / "Drums" / "snare.wav", 2205, 200, 2, 48000);
    model::SampleRef ref;
    f.tracks.loadFile(sc(4), tr(7), file, 44100,
                      [&](SceneIndex s, TrackIndex t, base::Result<SampleHandle> r, const LoadInfo& info) {
                          REQUIRE(r.ok());
                          CHECK(s.value() == 4);
                          CHECK(t.value() == 7);
                          CHECK(r.value()->channels == 2);
                          CHECK(r.value()->sampleRate == 44100);
                          CHECK(info.resampled);
                          ref = f.tracks.refFor(file, info);
                      });
    f.workers.drain();
    CHECK(ref.id == contentIdOfFile(file).value());
    CHECK(ref.path == "$Lib/Samples/Drums/snare.wav");
    CHECK(ref.name == "snare");
    CHECK(f.tracks.path(sc(4), tr(7)) == ref.path);

    // The same sample through the bundle and an external volume.
    const auto inBundle = writeSample(f.tmp.dir() / "Song.sixteen" / "samples" / "x.wav", 500);
    const auto onDisk = writeSample(f.tmp.dir() / "emmc" / "Samples" / "y.wav", 600);
    int ok = 0;
    auto count = [&](SceneIndex, TrackIndex, base::Result<SampleHandle> r, const LoadInfo&) { ok += r ? 1 : 0; };
    f.tracks.load(sc(0), tr(0), "$Bundle/x.wav", 44100, count);
    f.tracks.load(sc(0), tr(1), "$Ext:INTERNAL/Samples/y.wav", 44100, count);
    f.tracks.load(sc(0), tr(2), onDisk.string(), 44100, count); // absolute (an imported stock sample)
    f.workers.drain();
    CHECK(ok == 3);
    CHECK(f.tracks.current(sc(0), tr(0))->frames == 500);
    CHECK(f.tracks.current(sc(0), tr(1)) == f.tracks.current(sc(0), tr(2)));
    CHECK(f.tracks.refFor(inBundle, {}).path == "$Bundle/x.wav");
    CHECK(f.tracks.refFor(onDisk, {}).path == "$Ext:INTERNAL/Samples/y.wav");
}

TEST_CASE("lib.tracks: retryFailed loads the samples that were missing once their volume is back", "[library][tracks]")
{
    Fixture f;
    model::SampleRef ref;
    ref.id = "sha256:stick";
    ref.path = "$Ext:sda1/Kicks/k.wav";
    auto p = projectWith({{3, ref}});
    f.tracks.sync(*p, sc(0), tr(3), 44100);
    f.workers.drain();
    CHECK(f.tracks.current(sc(0), tr(3)) == nullptr);
    CHECK_FALSE(f.tracks.error(sc(0), tr(3)).empty());
    f.tracks.syncAll(*p, 44100); // the same path again: left alone
    CHECK_FALSE(f.tracks.loading(sc(0), tr(3)));

    writeSample(f.tmp.dir() / "stick" / "Kicks" / "k.wav", 700);
    auto roots = f.tracks.roots();
    roots.externals["sda1"] = f.tmp.dir() / "stick";
    f.tracks.setRoots(roots);
    CHECK(f.tracks.retryFailed(*p, 44100) == 1);
    f.workers.drain();
    REQUIRE(f.tracks.current(sc(0), tr(3)) != nullptr);
    CHECK(f.tracks.current(sc(0), tr(3))->frames == 700);
    CHECK(f.tracks.error(sc(0), tr(3)).empty());
    CHECK(f.tracks.retryFailed(*p, 44100) == 0);
}

TEST_CASE("lib.tracks: a stock .wav.dat sidecar gives the sample's BPM and bars", "[library][tracks]")
{
    using namespace services::interop::sp16;
    Fixture f;
    const auto file = writeSample(f.samples() / "loop.wav", 4410);
    Node n;
    n.type = "SampleAdjunctData";
    n.props = {{"bar", Var::ofDouble(2.0)}, {"bpm", Var::ofDouble(126.5)}, {"sampleNum", Var::ofInt(4410)}};
    const auto bytes = encodeTree(n);
    std::vector<unsigned char> raw(bytes.size());
    std::memcpy(raw.data(), bytes.data(), bytes.size());
    REQUIRE(libtest::writeFile(fs::path(file.string() + ".dat"), raw));
    LoadInfo got;
    f.tracks.loadFile(sc(0), tr(0), file, 44100,
                      [&](SceneIndex, TrackIndex, base::Result<SampleHandle> r, const LoadInfo& info) {
                          REQUIRE(r.ok());
                          got = info;
                      });
    f.workers.drain();
    CHECK(got.sidecarBpm == 126.5);
    CHECK(got.sidecarBars == 2.0);
}

TEST_CASE("lib.tracks: syncAll at a new engine rate reloads every slot; collect frees the old buffers",
          "[library][tracks]")
{
    SamplePool::Config config;
    config.cacheBytes = 0;
    Fixture f(config);
    writeSample(f.samples() / "a.wav", 4410);
    model::SampleRef ref {"sha256:a", "$Lib/Samples/a.wav", "a", {}};
    auto project = projectWith({{0, ref}, {15, ref}});
    f.tracks.syncAll(*project, 44100);
    f.workers.drain();
    const auto* at44 = f.tracks.current(sc(0), tr(0));
    REQUIRE(at44 != nullptr);
    f.tracks.syncAll(*project, 48000);
    CHECK(f.tracks.current(sc(0), tr(0)) == at44); // keeps playing until the new one is in
    f.workers.drain();
    const auto* at48 = f.tracks.current(sc(0), tr(15));
    REQUIRE(at48 != nullptr);
    CHECK(at48->sampleRate == 48000);
    CHECK(f.engine.at(0, 0) == at48);
    CHECK(at44->refs.load() == 0);
    CHECK(f.pool.collect() == 1);
    CHECK(f.pool.bufferCount() == 1);
}

TEST_CASE("lib.workers: jobs run off the caller's thread; completions run on pump(); the event wakes a loop",
          "[library][workers]")
{
    Workers w(2);
    REQUIRE(w.threads() == 2);
    const auto self = std::this_thread::get_id();
    std::atomic<int> ran {0}, onCaller {0}; // Catch2 assertions are not thread-safe: count, check here
    int completed = 0;
    for (int i = 0; i < 20; ++i)
        w.run(
            [&] {
                onCaller += std::this_thread::get_id() == self ? 1 : 0;
                ++ran;
            },
            [&] {
                CHECK(std::this_thread::get_id() == self);
                ++completed;
            });
    while (ran.load() < 20)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    while (! w.idle() && w.completionEvent().consume() == 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    w.drain();
    CHECK(onCaller.load() == 0);
    CHECK(completed == 20);
    CHECK(w.idle());
    CHECK(w.pump() == 0);
    w.post([&] { ++completed; });
    CHECK(w.pump() == 1);
    CHECK(completed == 21);
}

TEST_CASE("lib.locations: aliases split, join and resolve; unsafe paths never leave their root", "[library][locations]")
{
    SampleRoots roots;
    roots.library = "/lib";
    roots.bundle = "/songs/A.sixteen";
    roots.externals["sda1"] = "/media/stick";
    for (const char* s : {"$Lib/Samples/k.wav", "$Bundle/x.wav", "$Ext:sda1/PIONEER DJ SAMPLER/Samples/a.wav",
                          "/abs/olute.wav", "relative.wav", "$Lib", "$Lib/", "$Ext:/x", "$Ext:name", "", "$Int0/%Smp/a"})
        CHECK(joinLocation(splitLocation(s)) == s);
    CHECK(splitLocation("$Ext:sda1/a/b.wav") == SampleLocation {LocationKind::External, "sda1", "a/b.wav"});
    CHECK(resolveSamplePath("$Lib/Samples/k.wav", roots) == fs::path("/lib/Samples/k.wav"));
    CHECK(resolveSamplePath("$Bundle/x.wav", roots) == fs::path("/songs/A.sixteen/samples/x.wav"));
    CHECK(resolveSamplePath("$Ext:sda1/a/b.wav", roots) == fs::path("/media/stick/a/b.wav"));
    CHECK(resolveSamplePath("/abs/olute.wav", roots) == fs::path("/abs/olute.wav"));
    for (const char* bad : {"$Lib/../etc/passwd", "$Lib/a//b.wav", "$Lib/./a.wav", "$Lib/a\\..\\b", "$Ext:nope/a.wav",
                            "$Bundle/a/..", "relative.wav", "$Int0/%Smp/Kicks/k1.wav", ""})
    {
        INFO(bad);
        CHECK_FALSE(resolveSamplePath(bad, roots).has_value());
    }
    CHECK_FALSE(resolveSamplePath("$Bundle/x.wav", SampleRoots {}).has_value());

    CHECK(modelPathOf("/lib/Samples/k.wav", roots) == "$Lib/Samples/k.wav");
    CHECK(modelPathOf("/songs/A.sixteen/samples/sub/x.wav", roots) == "$Bundle/sub/x.wav");
    CHECK(modelPathOf("/media/stick/a.wav", roots) == "$Ext:sda1/a.wav");
    CHECK(modelPathOf("/libx/a.wav", roots) == "/libx/a.wav");
    roots.externals["inner"] = "/lib/Samples/Stock";
    CHECK(modelPathOf("/lib/Samples/Stock/a.wav", roots) == "$Ext:inner/a.wav"); // the most specific root

    CHECK(safeFileName("a/b:c*?.wav") == "a_b_c__.wav");
    CHECK(safeFileName(" ..x.. ") == "x");
    CHECK(safeFileName("...") == "sample");
    CHECK(safeFileName(std::string(100, 'k') + ".wav").size() == 64);
    CHECK(safeFileName(std::string(100, 'k') + ".wav").ends_with(".wav"));
    CHECK_FALSE(contentIdOfFile("/nonexistent/file.wav").ok());
}

TEST_CASE("lib.audiofile: the header probe reads a file; audio file names", "[library][decoder]")
{
    libtest::TempDir tmp("probe");
    libtest::Spec s;
    s.container = libtest::Container::Aiff;
    s.channels = 2;
    s.encoding = PcmEncoding::S24;
    const auto file = tmp / "a.aif";
    REQUIRE(libtest::writeFile(file, libtest::encode(s, {libtest::noise(10000, 1), libtest::noise(10000, 2)})));
    auto info = probeAudioFile(file); // larger than the 4 KB head: reads past it
    REQUIRE(info.ok());
    CHECK(info.value().container == AudioContainer::Aiff);
    CHECK(info.value().frames == 10000);
    CHECK(probeAudioFile(tmp / "missing.wav").error().message == "File not found");
    CHECK_FALSE(probeAudioFile(tmp.dir()).ok()); // a folder
    CHECK(isAudioFileName("x.AIFC"));
    CHECK(isAudioFileName("x.wave"));
    CHECK_FALSE(isAudioFileName("wav"));
    CHECK_FALSE(isAudioFileName(""));
}
