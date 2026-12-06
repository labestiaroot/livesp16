// domain::render: the offline render on a private engine — a pattern's length × repeats at the scene tempo, a stem
// with only its track audible, the arrangement until the song stops, the REMAINDER modes, the WAV encoding and the
// file names; the same job twice gives the same samples.
#include "domain/Render.h"

#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace domain::render;
namespace fs = std::filesystem;

namespace
{
// A burst of `frames` at 0.5 (mono).
struct Burst
{
    explicit Burst(std::int64_t frames)
    {
        buffer = dsp::allocateSampleBuffer(frames, 1, 44100.0);
        float* c = dsp::writableChannel(buffer, 0);
        for (std::int64_t i = 0; i < frames; ++i)
            c[i] = 0.5f;
    }
    ~Burst() { dsp::freeSampleBuffer(buffer); }
    dsp::SampleBuffer* buffer = nullptr;
};

std::unique_ptr<model::Project> project()
{
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    auto& pat = p->scenes[0].patterns[0];
    pat.length = 16;
    for (int s = 0; s < 16; s += 4)
        pat.cells[0][static_cast<std::size_t>(s)].trig = model::Trig::Full;
    return p;
}

Rendered run(const model::Project& p, const Job& job, const Burst& b)
{
    OfflineRender r(p, job, [&](int s, int t) { return s == 0 && t == 0 ? b.buffer : nullptr; });
    int guard = 0;
    while (r.step(256) && ++guard < 100000)
    {
    }
    REQUIRE(r.done());
    return r.take();
}

float peak(const std::vector<float>& v, std::size_t from, std::size_t to)
{
    float m = 0;
    for (std::size_t i = from; i < std::min(to, v.size()); ++i)
        m = std::max(m, std::fabs(v[i]));
    return m;
}
} // namespace

TEST_CASE("render: a pattern for its length × repeats, deterministic")
{
    Burst b(2000);
    auto p = project();
    Job job;
    job.repeats = 2;
    const auto r = run(*p, job, b);
    CHECK(r.nominalFrames == 2 * 88200); // 2 × 16 steps at 120 BPM
    CHECK(r.left.size() == static_cast<std::size_t>(r.nominalFrames));
    CHECK(r.sixteenths == 32);
    CHECK(r.bpm == Catch::Approx(120.0));
    CHECK(peak(r.left, 0, 3000) > 0.05f);       // step 1
    CHECK(peak(r.left, 6000, 21000) < 1e-4f);    // between the hits
    CHECK(peak(r.left, 22050, 25000) > 0.05f);  // step 5
    CHECK(peak(r.left, 88200, 91000) > 0.05f);  // the second pass
    const auto again = run(*p, job, b);
    CHECK(again.left == r.left);

    p->scenes[0].bpm = 60.0; // deprecated per-scene metadata ignored by transport
    job.repeats = 1;
    CHECK(run(*p, job, b).nominalFrames == 88200);

    p->settings.tempo = 60.0; // global project tempo controls transport
    CHECK(run(*p, job, b).nominalFrames == 2 * 88200);
}

TEST_CASE("render: a stem hears only its track")
{
    Burst b(2000);
    auto p = project();
    p->scenes[0].tracks[0].mute = true; // a muted track still renders as its stem
    Job job;
    job.source = Source::Track;
    job.track = 0;
    CHECK(peak(run(*p, job, b).left, 0, 3000) > 0.05f);
    job.track = 1;
    CHECK(peak(run(*p, job, b).left, 0, 88200) < 1e-6f);
}

TEST_CASE("render: the arrangement until the song stops")
{
    Burst b(2000);
    auto p = project();
    p->arrangement.sections.push_back({0, 0, 1, {}, {}});
    p->arrangement.sections.push_back({0, 0, 2, {}, {}});
    Job job;
    job.source = Source::Arrangement;
    const auto r = run(*p, job, b);
    CHECK(r.sixteenths == 48);
    CHECK(std::llabs(r.nominalFrames - 3 * 88200) <= 2 * 64); // block-exact
    CHECK(peak(r.left, 2 * 88200, 2 * 88200 + 3000) > 0.05f); // row 2, pass 2
}

TEST_CASE("render: REMAINDER CUT / LEAVE / WRAP")
{
    Burst b(20000); // longer than a step: the last hit rings past the end
    auto p = project();
    p->scenes[0].patterns[0].cells[0][15].trig = model::Trig::Full;
    Job job;
    const auto cut = run(*p, job, b);
    job.remainder = Remainder::Leave;
    const auto leave = run(*p, job, b);
    CHECK(leave.nominalFrames == 88200);
    CHECK(leave.left.size() > cut.left.size() + 5000);
    CHECK(leave.left.size() < cut.left.size() + 44100);
    job.remainder = Remainder::Wrap;
    const auto wrap = run(*p, job, b);
    CHECK(wrap.left.size() == cut.left.size());
    CHECK(peak(wrap.left, 3000, 5000) > peak(cut.left, 3000, 5000) + 0.05f); // the tail lands on the start
}

TEST_CASE("render: WAV encoding and file names")
{
    Rendered r;
    r.left = {0.5f, -0.25f};
    r.right = {0.0f, 1.0f};
    double peakDb = 0;
    auto wav = encodeWav(r, 16, false, peakDb);
    REQUIRE(wav.size() == 44 + 2 * 2 * 2);
    CHECK(std::memcmp(wav.data(), "RIFF", 4) == 0);
    CHECK(std::memcmp(wav.data() + 8, "WAVE", 4) == 0);
    const auto s16 = [&](std::size_t at) {
        return static_cast<std::int16_t>(static_cast<unsigned>(wav[at]) | static_cast<unsigned>(wav[at + 1]) << 8);
    };
    CHECK(s16(44) == 16384);  // 0.5
    CHECK(s16(46) == 0);
    CHECK(s16(50) == 32767);  // 1.0
    CHECK(peakDb == Catch::Approx(0.0).margin(1e-6));
    CHECK(encodeWav(r, 24, false, peakDb).size() == 44 + 2 * 2 * 3);
    CHECK(encodeWav(r, 32, false, peakDb).size() == 44 + 2 * 2 * 4);
    encodeWav(r, 24, true, peakDb);
    CHECK(peakDb == Catch::Approx(-1.0).margin(1e-6));

    const auto dir = fs::path(APP_ARTIFACT_DIR) / "domain" / "render-files";
    fs::remove_all(dir);
    Job job;
    job.scene = 1;
    job.pattern = 2;
    const auto f = fileFor(dir, "My Song", job);
    CHECK(f.filename() == "My Song_02_03_1.wav");
    REQUIRE(writeWav(f, r, 16, false, peakDb));
    CHECK(fs::file_size(f) == 52);
    CHECK(fileFor(dir, "My Song", job).filename() == "My Song_02_03_2.wav");
    job.source = Source::Arrangement;
    CHECK(fileFor(dir, "My Song", job).filename() == "My Song_ARR_1.wav");
    job.source = Source::Track;
    job.track = 4;
    CHECK(fileFor(dir, "My Song", job).filename() == "My Song_02_03_T05_1.wav");
}

TEST_CASE("render: TO TRACK puts the files on the free SAMPLE tracks, one undo step")
{
    auto p = model::newProject();
    p->samples.push_back(model::SampleRef {"sha256:kick", "$Lib/Samples/kick.wav", "kick", {}});
    p->scenes[1].tracks[0].playback.sample = "sha256:kick";
    p->scenes[1].tracks[1].type = model::TrackType::Midi;
    edit::CommandBus bus(std::move(p));
    const auto original = bus.project();

    const auto free = freeTracks(bus.project(), 1);
    REQUIRE(free.size() == static_cast<std::size_t>(base::kTracks - 2));
    CHECK(free.front() == 2);
    CHECK(freeTracks(bus.project(), -1).empty());

    const std::vector<model::SampleRef> refs {
        {"sha256:mix", "$Lib/RenderedAudio/a_1.wav", "a_1", {}},
        {"sha256:kick", "$Lib/RenderedAudio/a_T01_1.wav", "a_T01_1", {}}, // the same bytes as a pool sample
    };
    CHECK_FALSE(placeOnTracks(bus.project(), 1, {}));
    auto cmd = placeOnTracks(bus.project(), 1, refs);
    REQUIRE(cmd);
    bus.execute(std::move(cmd));
    const auto& sc = bus.project().scenes[1];
    CHECK(sc.tracks[2].playback.sample == "sha256:mix");
    CHECK(sc.tracks[3].playback.sample == "sha256:kick");
    CHECK(bus.project().samples.size() == 2); // the known id is reused
    REQUIRE(bus.project().sample("sha256:mix") != nullptr);
    CHECK(bus.project().sample("sha256:mix")->path == "$Lib/RenderedAudio/a_1.wav");
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    // Not enough free tracks: refused.
    std::vector<model::SampleRef> many(free.size() + 1, refs[0]);
    CHECK_FALSE(placeOnTracks(bus.project(), 1, many));
}
