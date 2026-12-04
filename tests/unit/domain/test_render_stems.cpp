// C27 (domain::render): multi-bus stem & mix routing (Master OUT1-2, Out34, Out56, Out78), Source::Track forced
// onto Main, fileFor() output bus suffixes, and Source::Arrangement honoring OutputBus.
#include "domain/Render.h"

#include "dsp/SampleBuffer.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <vector>

using namespace domain::render;
namespace fs = std::filesystem;

namespace
{
constexpr float kMinus90Dbfs = 3.1622776e-5f;

struct Burst
{
    explicit Burst(std::int64_t frames, float amp = 0.5f)
    {
        buffer = dsp::allocateSampleBuffer(frames, 1, 44100.0);
        float* c = dsp::writableChannel(buffer, 0);
        for (std::int64_t i = 0; i < frames; ++i)
            c[i] = amp;
    }
    ~Burst() { dsp::freeSampleBuffer(buffer); }
    dsp::SampleBuffer* buffer = nullptr;
};

float windowPeak(const Rendered& r, std::size_t from, std::size_t to)
{
    float m = 0.0f;
    for (std::size_t i = from; i < std::min(to, r.left.size()); ++i)
        m = std::max(m, std::max(std::fabs(r.left[i]), std::fabs(r.right[i])));
    return m;
}

Rendered runRender(const model::Project& p, const Job& job, const SampleLookup& lookup)
{
    OfflineRender r(p, job, lookup);
    int guard = 0;
    while (r.step(256) && ++guard < 100000)
    {
    }
    REQUIRE(r.done());
    return r.take();
}
} // namespace

TEST_CASE("render stems: Pattern OutputBus isolates Master, Out34, Out56 and Out78", "[domain][render]")
{
    Burst b0(2000, 0.5f), b1(2000, 0.4f), b2(2000, 0.35f), b3(2000, 0.3f);
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    auto& sc = p->scenes[0];
    // EightChannel (8CH): every pair OUT1-2..OUT7-8 is mutually isolated.
    sc.routing.assignMode = model::AssignMode::EightChannel;
    sc.tracks[0].output = model::OutputAssign::Master;
    sc.tracks[1].output = model::OutputAssign::Out34;
    sc.tracks[2].output = model::OutputAssign::Out56;
    sc.tracks[3].output = model::OutputAssign::Out78;

    auto& pat = sc.patterns[0];
    pat.length = 16;
    pat.cells[0][0].trig = model::Trig::Full;   // frame 0
    pat.cells[1][4].trig = model::Trig::Full;   // frame 22050
    pat.cells[2][8].trig = model::Trig::Full;   // frame 44100
    pat.cells[3][12].trig = model::Trig::Full;  // frame 66150

    const auto lookup = [&](int s, int t) -> const dsp::SampleBuffer* {
        if (s != 0)
            return nullptr;
        switch (t)
        {
        case 0: return b0.buffer;
        case 1: return b1.buffer;
        case 2: return b2.buffer;
        case 3: return b3.buffer;
        default: return nullptr;
        }
    };

    struct Window
    {
        OutputBus bus;
        std::size_t from, to;
    };
    const std::array<Window, 4> windows {{
        {OutputBus::Main, 0, 3000},
        {OutputBus::Out34, 22050, 25050},
        {OutputBus::Out56, 44100, 47100},
        {OutputBus::Out78, 66150, 69150},
    }};

    for (std::size_t targetIdx = 0; targetIdx < windows.size(); ++targetIdx)
    {
        INFO("8CH target bus index " << targetIdx);
        Job job;
        job.source = Source::Pattern;
        job.outputBus = windows[targetIdx].bus;
        job.repeats = 1;
        const auto r = runRender(*p, job, lookup);
        for (std::size_t w = 0; w < windows.size(); ++w)
        {
            const float pk = windowPeak(r, windows[w].from, windows[w].to);
            if (w == targetIdx)
                CHECK(pk > 0.05f);
            else
                CHECK(pk < kMinus90Dbfs);
        }
    }

    // MasterPlus6 (M+6CH): Out34/Out56/Out78 carry only their assigned tracks (< -90 dBFS for others),
    // while Main carries the master mix.
    sc.routing.assignMode = model::AssignMode::MasterPlus6;
    for (std::size_t targetIdx = 1; targetIdx < windows.size(); ++targetIdx)
    {
        INFO("M+6CH target bus index " << targetIdx);
        Job job;
        job.source = Source::Pattern;
        job.outputBus = windows[targetIdx].bus;
        job.repeats = 1;
        const auto r = runRender(*p, job, lookup);
        for (std::size_t w = 0; w < windows.size(); ++w)
        {
            const float pk = windowPeak(r, windows[w].from, windows[w].to);
            if (w == targetIdx)
                CHECK(pk > 0.05f);
            else
                CHECK(pk < kMinus90Dbfs);
        }
    }

    // Complete-buffer silence check in 8CH: a project with only track 1 on Out34 produces < -90 dBFS on Main/Out56/Out78.
    auto pSolo = model::newProject();
    pSolo->settings.tempo = 120.0;
    pSolo->scenes[0].routing.assignMode = model::AssignMode::EightChannel;
    pSolo->scenes[0].tracks[1].output = model::OutputAssign::Out34;
    pSolo->scenes[0].patterns[0].length = 16;
    pSolo->scenes[0].patterns[0].cells[1][0].trig = model::Trig::Full;

    Job soloJob;
    soloJob.source = Source::Pattern;
    soloJob.outputBus = OutputBus::Out34;
    CHECK(windowPeak(runRender(*pSolo, soloJob, lookup), 0, 88200) > 0.05f);
    for (const auto otherBus : {OutputBus::Main, OutputBus::Out56, OutputBus::Out78})
    {
        soloJob.outputBus = otherBus;
        CHECK(windowPeak(runRender(*pSolo, soloJob, lookup), 0, 88200) < kMinus90Dbfs);
    }
}

TEST_CASE("render stems: Source::Track forces track onto Main even when routed to Out34/Out56/Out78",
          "[domain][render]")
{
    Burst b(2000, 0.5f);
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    p->scenes[0].tracks[1].output = model::OutputAssign::Out34;
    p->scenes[0].tracks[2].output = model::OutputAssign::Out56;
    p->scenes[0].tracks[3].output = model::OutputAssign::Out78;

    auto& pat = p->scenes[0].patterns[0];
    pat.length = 16;
    pat.cells[1][0].trig = model::Trig::Full;
    pat.cells[2][0].trig = model::Trig::Full;
    pat.cells[3][0].trig = model::Trig::Full;

    const auto lookup = [&](int s, int t) -> const dsp::SampleBuffer* {
        return (s == 0 && t >= 1 && t <= 3) ? b.buffer : nullptr;
    };

    const std::array<std::pair<int, OutputBus>, 3> cases {{
        {1, OutputBus::Out34},
        {2, OutputBus::Out56},
        {3, OutputBus::Out78},
    }};
    for (const auto& [track, bus] : cases)
    {
        INFO("track " << track);
        Job job;
        job.source = Source::Track;
        job.track = track;
        job.outputBus = bus; // even if caller sets a non-Main bus, Source::Track renders on Main
        const auto r = runRender(*p, job, lookup);
        CHECK(windowPeak(r, 0, 3000) > 0.05f);
    }
}

TEST_CASE("render stems: fileFor suffixes and Source::Arrangement OutputBus", "[domain][render]")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "domain" / "render-stems-files";
    fs::remove_all(dir);

    Job job;
    job.scene = 0;
    job.pattern = 0;

    job.source = Source::Pattern;
    job.outputBus = OutputBus::Main;
    CHECK(fileFor(dir, "Song", job).filename() == "Song_01_01_1.wav");
    job.outputBus = OutputBus::Out34;
    CHECK(fileFor(dir, "Song", job).filename() == "Song_01_01_OUT34_1.wav");
    job.outputBus = OutputBus::Out56;
    CHECK(fileFor(dir, "Song", job).filename() == "Song_01_01_OUT56_1.wav");
    job.outputBus = OutputBus::Out78;
    CHECK(fileFor(dir, "Song", job).filename() == "Song_01_01_OUT78_1.wav");

    job.source = Source::Arrangement;
    job.outputBus = OutputBus::Main;
    CHECK(fileFor(dir, "Song", job).filename() == "Song_ARR_1.wav");
    job.outputBus = OutputBus::Out34;
    CHECK(fileFor(dir, "Song", job).filename() == "Song_ARR_OUT34_1.wav");
    job.outputBus = OutputBus::Out56;
    CHECK(fileFor(dir, "Song", job).filename() == "Song_ARR_OUT56_1.wav");
    job.outputBus = OutputBus::Out78;
    CHECK(fileFor(dir, "Song", job).filename() == "Song_ARR_OUT78_1.wav");

    job.source = Source::Track;
    job.track = 2;
    job.outputBus = OutputBus::Out56; // stem filenames ignore outputBus
    CHECK(fileFor(dir, "Song", job).filename() == "Song_01_01_T03_1.wav");

    // Source::Arrangement honors OutputBus.
    Burst b(2000, 0.5f);
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    p->scenes[0].tracks[0].output = model::OutputAssign::Master;
    p->scenes[0].tracks[1].output = model::OutputAssign::Out34;
    p->scenes[0].tracks[2].output = model::OutputAssign::Out56;
    p->scenes[0].tracks[3].output = model::OutputAssign::Out78;
    auto& pat = p->scenes[0].patterns[0];
    pat.length = 16;
    pat.cells[0][0].trig = model::Trig::Full;
    pat.cells[1][4].trig = model::Trig::Full;
    pat.cells[2][8].trig = model::Trig::Full;
    pat.cells[3][12].trig = model::Trig::Full;
    p->arrangement.sections.push_back({0, 0, 1, {}, {}});

    const auto lookup = [&](int s, int t) -> const dsp::SampleBuffer* {
        return (s == 0 && t >= 0 && t <= 3) ? b.buffer : nullptr;
    };

    Job arrJob;
    arrJob.source = Source::Arrangement;
    arrJob.outputBus = OutputBus::Out56;
    const auto r56 = runRender(*p, arrJob, lookup);
    CHECK(windowPeak(r56, 0, 3000) < kMinus90Dbfs);
    CHECK(windowPeak(r56, 22050, 25050) < kMinus90Dbfs);
    CHECK(windowPeak(r56, 44100, 47100) > 0.05f);
    CHECK(windowPeak(r56, 66150, 69150) < kMinus90Dbfs);

    arrJob.outputBus = OutputBus::Out78;
    const auto r78 = runRender(*p, arrJob, lookup);
    CHECK(windowPeak(r78, 0, 47100) < kMinus90Dbfs);
    CHECK(windowPeak(r78, 66150, 69150) > 0.05f);
}
