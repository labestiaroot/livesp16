// BUG-04c regression tests: SampleHost automatic retry of installSample() + sliceMap when EngineBridge::msgs_
// saturates during installLiveBuffer() / clearLiveBuffer(), recovering cleanly on the next SampleHost::frame().
#include "app/EngineHost.h"
#include "app/SampleHost.h"

#include "base/threads/ThreadMap.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;

namespace
{
void put32(std::ofstream& f, std::uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); }
void put16(std::ofstream& f, std::uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); }

void writeTone(const fs::path& file, int frames)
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
        put16(f, static_cast<std::uint16_t>(static_cast<std::int16_t>(
                     16000.0 * std::sin(2.0 * 3.14159265358979 * 220.0 * i / 44100.0))));
}

struct RetryRig
{
    explicit RetryRig(const fs::path& lib)
        : samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; }), engine(2, 0, 44100)
    {
        samples.attach(engine);
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    }
    ~RetryRig()
    {
        bus.setApplyHook({});
        samples.detach();
    }

    void drainEngine(int periods)
    {
        std::vector<float> l(256), r(256);
        float* outs[] = {l.data(), r.data()};
        hal::AudioIO io;
        io.outputs = std::span<float* const>(outs, 2);
        io.frames = 256;
        for (int i = 0; i < periods; ++i)
        {
            engine.process(io);
            engine.collect();
        }
    }

    void run(int periods)
    {
        for (int i = 0; i < periods; ++i)
        {
            drainEngine(1);
            samples.frame();
        }
    }

    void saturateBridgeQueue()
    {
        const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0});
        for (int i = 0; i < 8192; ++i)
        {
            if (! engine.bridge().setParam(params::ParamId::TrackColour, scope, 1.0f))
                return;
        }
        FAIL("Expected EngineBridge::msgs_ ring queue to saturate within kMsgCapacity");
    }

    bool waitLoaded()
    {
        for (int i = 0; i < 2000; ++i)
        {
            samples.workers().drain();
            run(1);
            if (samples.tracks().current(base::SceneIndex(0), base::TrackIndex(0)) != nullptr &&
                ! samples.tracks().loading(base::SceneIndex(0), base::TrackIndex(0)))
                return true;
        }
        return false;
    }

    app::SampleHost samples;
    app::EngineHost engine;
    edit::CommandBus bus;
};
} // namespace

TEST_CASE("app.sample_host.bug04c: saturated EngineBridge retries installLiveBuffer & slice map on frame()",
          "[app][sample_host][bug-04c]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "sample-host-retry-live";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");

    RetryRig rig(lib);
    rig.saturateBridgeQueue();

    auto* liveBuf = dsp::allocateSampleBuffer(1234, 1, base::kEngineRate);
    REQUIRE(liveBuf != nullptr);
    std::fill_n(dsp::writableChannel(liveBuf, 0), liveBuf->frames, 0.33f);

    // Bridge queue is full: installLiveBuffer queues pendingInstall_ and slice retry without crashing.
    rig.samples.adoptAndInstallLiveBuffer(2, 5, liveBuf);
    CHECK(rig.engine.engine().sample(2, 5) == nullptr);

    // Drain engine messages (without calling samples.frame() yet): sample still not installed.
    rig.drainEngine(16);
    CHECK(rig.engine.bridge().queuedApprox() == 0);
    CHECK(rig.engine.engine().sample(2, 5) == nullptr);

    // Single frame() tick retries pendingInstall_ + slice map automatically without user action.
    rig.samples.frame();
    rig.drainEngine(2);
    CHECK(rig.engine.engine().sample(2, 5) == liveBuf);
    REQUIRE(rig.engine.engine().sliceMap(2, 5) != nullptr);
    CHECK(rig.engine.engine().sliceMap(2, 5)->frames == 1234);
}

TEST_CASE("app.sample_host.bug04c: saturated EngineBridge retries clearLiveBuffer fallback & slice map on frame()",
          "[app][sample_host][bug-04c]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "sample-host-retry-clear";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeTone(lib / "Samples" / "tone.wav", 4096);

    RetryRig rig(lib);
    auto project = std::make_unique<model::Project>(rig.bus.project());
    model::SampleRef ref {"sha256:tone", "$Lib/Samples/tone.wav", "tone", {}};
    project->samples.push_back(ref);
    project->scenes[0].tracks[0].playback.sample = ref.id;
    rig.engine.sync().installProject(*project);
    REQUIRE(rig.waitLoaded());
    rig.run(8);

    const auto* diskBuf = rig.engine.engine().sample(0, 0);
    REQUIRE(diskBuf != nullptr);
    REQUIRE(diskBuf->frames == 4096);

    auto* overrideBuf = dsp::allocateSampleBuffer(777, 1, base::kEngineRate);
    REQUIRE(overrideBuf != nullptr);
    rig.samples.adoptAndInstallLiveBuffer(0, 0, overrideBuf);
    rig.run(4);
    REQUIRE(rig.engine.engine().sample(0, 0) == overrideBuf);
    REQUIRE(rig.engine.engine().sliceMap(0, 0) != nullptr);
    REQUIRE(rig.engine.engine().sliceMap(0, 0)->frames == 777);

    // Saturate bridge queue before clearLiveBuffer(0, 0), then drain engine and verify frame() restores fallback.
    rig.saturateBridgeQueue();
    rig.samples.clearLiveBuffer(0, 0);

    rig.drainEngine(16);
    CHECK(rig.engine.bridge().queuedApprox() == 0);
    CHECK(rig.engine.engine().sample(0, 0) == overrideBuf);

    rig.samples.frame();
    rig.drainEngine(2);
    CHECK(rig.engine.engine().sample(0, 0) == diskBuf);
    REQUIRE(rig.engine.engine().sliceMap(0, 0) != nullptr);
    CHECK(rig.engine.engine().sliceMap(0, 0)->frames == diskBuf->frames);
}
