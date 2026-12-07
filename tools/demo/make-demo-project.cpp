// The SP16:LIVE documentation demo: a techno live set of 6 named, coloured racks with programmed patterns and device
// chains, saved as a native project bundle and marked as the resume project of a data folder, so both the desktop app
// (data_dir=<folder>) and tools/media/capture-media.cpp open it at start-up exactly as a user's last project.
//
//   sp16live-demo-project <data folder>
//
// The samples must already be in <data folder>/Samples/SP16LIVE Demo/ (tools/demo/synth-samples.py synthesises them;
// no third-party or factory material). Every effect goes through the domain's own edits (domain/FxEdits), so slots get
// the defaults and rules a user's edit would give them.
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "model/Project.h"
#include "services/library/Locations.h"
#include "services/store/Bundle.h"
#include "services/store/Resume.h"

#include <array>
#include <cstdio>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <vector>

namespace
{
namespace fs = std::filesystem;
using model::EffectType;
using model::Trig;

constexpr const char* kKitFolder = "SP16LIVE Demo";
constexpr const char* kProjectName = "SP16LIVE Techno Demo";
constexpr double kTempo = 128.0;

struct Steps
{
    Steps(std::vector<int> onSteps, int vel, std::vector<int> softSteps = {}, std::vector<int> halfSteps = {})
        : on(std::move(onSteps)), velocity(vel), soft(std::move(softSteps)), half(std::move(halfSteps))
    {
    }
    std::vector<int> on;   // 0-based steps
    int velocity = 112;
    std::vector<int> soft; // 0-based steps at a lower velocity (ghost notes)
    std::vector<int> half; // 0-based steps as half triggers
};

struct TrackSpec
{
    const char* sample; // file stem in the kit folder
    const char* name;   // the pool name shown on the tiles
    int volume;         // 0..127
    int pan;            // -64..+64
    Steps steps;
    int pitchCents = 0;
    bool loop = false;
    int slices = 0;     // > 0: slice grid count
};

struct DeviceSpec
{
    EffectType type;
    std::vector<std::pair<int, double>> knobs; // knob index, step fraction 0..1
};

struct RackSpec
{
    const char* name;
    int colour;  // palette index 0..15 (RED ... ROSE)
    int volume;
    int sendA, sendB;
    std::vector<TrackSpec> tracks;
    std::vector<DeviceSpec> rackChain; // <= base::kRackChainMax
};

std::vector<RackSpec> demoSet()
{
    const std::vector<int> fours {0, 4, 8, 12};
    const std::vector<int> offbeats {2, 6, 10, 14};
    std::vector<int> sixteenths;
    for (int s = 0; s < 16; ++s)
        sixteenths.push_back(s);
    return {
        {"KICK", 0, 108, 0, 6,
         {
             {"kick-main", "Kick Main", 118, 0, {fours, 120}},
             {"kick-rumble", "Kick Rumble", 84, 0, {{3, 7, 11, 15}, 96, {}, {}}},
             {"sub-thump", "Sub Thump", 92, 0, {fours, 100}},
         },
         {{EffectType::StudioEq, {}}, {EffectType::StudioComp, {}}, {EffectType::Saturator, {}}}},
        {"PERC", 2, 98, 18, 22,
         {
             {"hat-closed", "Hat Closed", 96, -10, {{0, 4, 8, 12}, 70, {1, 3, 5, 7, 9, 11, 13, 15}, {}}},
             {"hat-open", "Hat Open", 90, 12, {offbeats, 104}},
             {"clap-wide", "Clap Wide", 104, 0, {{4, 12}, 116}},
             {"rim-click", "Rim Click", 82, 20, {{3, 11, 14}, 96}},
             {"shaker-16th", "Shaker 16th", 70, -24, {sixteenths, 72, {}, {}}},
             {"ride-bell", "Ride Bell", 74, 28, {{2, 6, 10, 14}, 88}},
             {"tom-low", "Tom Low", 80, -18, {{7, 15}, 92}},
         },
         {{EffectType::StudioEq, {}}, {EffectType::AutoFilter, {}}}},
        {"BASS", 4, 104, 0, 4,
         {
             {"bass-sub", "Bass Sub", 110, 0, {{2, 6, 10, 14}, 112, {3, 11}, {}}},
             {"bass-rumble", "Bass Rumble", 88, 0, {{0, 8}, 100}},
         },
         {{EffectType::StudioComp, {}}, {EffectType::Saturator, {}}}},
        {"ACID", 6, 100, 30, 24,
         {
             {"acid-a1", "Acid Line", 104, 0, {{0, 3, 6, 8, 10, 14}, 118, {1, 11}, {}}},
             {"acid-c2", "Acid Up", 92, 8, {{5, 13}, 104}},
             {"acid-e2", "Acid Peak", 90, -8, {{7, 15}, 110}},
             {"stab-fm-minor", "Stab FM", 88, 16, {{3, 10}, 104}},
             {"pluck-ks", "Pluck KS", 80, -16, {{1, 9, 12}, 96}},
         },
         {{EffectType::AutoFilter, {}}}},
        {"PADS", 9, 92, 20, 60,
         {
             {"pad-warm", "Pad Warm", 96, 0, {{0}, 100}},
             {"atmos-air", "Atmos Air", 80, 0, {{8}, 96}},
         },
         {{EffectType::AutoFilter, {}}, {EffectType::StudioEq, {}}}},
        {"FX VOX", 13, 94, 40, 50,
         {
             {"vox-ah", "Vox Ah", 98, 10, {{7, 15}, 110}},
             {"break-128", "Break 128", 92, 0, {{0}, 112}, 0, false, 8},
             {"fx-riser", "FX Riser", 76, 0, {{0}, 96}},
             {"fx-impact", "FX Impact", 82, 0, {{0}, 104}},
         },
         {{EffectType::StudioEq, {}}, {EffectType::Saturator, {}}}},
    };
}

void program(model::Pattern& pattern, int track, const Steps& s)
{
    auto& cells = pattern.cells[static_cast<std::size_t>(track)];
    const auto set = [&](int step, Trig trig, int velocity)
    {
        auto& c = cells[static_cast<std::size_t>(step)];
        c.trig = trig;
        c.velocity = static_cast<std::uint8_t>(velocity);
    };
    for (int step : s.on)
        set(step, Trig::Full, s.velocity);
    for (int step : s.soft)
        set(step, Trig::Full, s.velocity * 2 / 3);
    for (int step : s.half)
        set(step, Trig::Half, s.velocity);
}

bool addDevice(edit::CommandBus& bus, int scene, domain::ChainAddress addr, const DeviceSpec& d)
{
    std::string error;
    if (! domain::insertDevice(bus, scene, addr, d.type, &error))
    {
        std::fprintf(stderr, "demo: device %d at rack %d target %d bus %d unit %d refused: %s\n",
                     static_cast<int>(d.type), scene + 1, static_cast<int>(addr.target), addr.busIndex, addr.unitIndex,
                     error.c_str());
        return false;
    }
    for (const auto& [k, v] : d.knobs)
        domain::setChainFxKnob(bus, scene, addr, k, v);
    return true;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::fputs("usage: sp16live-demo-project <data folder>\n", stderr);
        return 2;
    }
    namespace store = services::store;
    const fs::path data = fs::absolute(argv[1]);
    const fs::path kit = data / "Samples" / kKitFolder;
    if (! fs::is_directory(kit))
    {
        std::fprintf(stderr, "demo: no sample kit in Samples/%s (run tools/demo/synth-samples.py first)\n", kKitFolder);
        return 1;
    }

    auto project = model::newProject();
    project->settings.tempo = kTempo;
    project->settings.swing = 8;
    project->settings.currentScene = 0;
    project->settings.currentPattern = 0;
    const auto set = demoSet();

    for (std::size_t r = 0; r < set.size(); ++r)
    {
        const auto& spec = set[r];
        auto& rack = project->scenes[r];
        rack.name = spec.name;
        rack.colour = spec.colour;
        rack.bus.name = spec.name;
        rack.bus.colour = spec.colour;
        rack.bus.volume = spec.volume;
        rack.bus.sendA = spec.sendA;
        rack.bus.sendB = spec.sendB;
        rack.bus.launchMode = model::LaunchMode::Layered;
        auto& pattern = rack.patterns[0];
        pattern.length = 16;
        for (std::size_t t = 0; t < spec.tracks.size(); ++t)
        {
            const auto& ts = spec.tracks[t];
            const fs::path file = kit / (std::string(ts.sample) + ".wav");
            const auto id = services::library::contentIdOfFile(file);
            if (! id)
            {
                std::fprintf(stderr, "demo: %s.wav: %s\n", ts.sample, id.error().message.c_str());
                return 1;
            }
            const std::string alias = std::string(services::library::kLibPrefix) + "/Samples/" + kKitFolder + "/" +
                                      ts.sample + ".wav";
            bool known = false;
            for (const auto& s : project->samples)
                known = known || s.id == id.value();
            if (! known)
                project->samples.push_back({id.value(), alias, ts.name, {}});
            auto& track = rack.tracks[t];
            track.type = model::TrackType::Sample;
            track.name = ts.name;
            track.colour = spec.colour + 1; // track colours are 1-based (0 = the track's own number)
            track.volume = ts.volume;
            track.pan = ts.pan;
            track.playback.sample = id.value();
            track.playback.pitchCents = ts.pitchCents;
            track.playback.loop = ts.loop;
            if (ts.slices > 0)
                track.slices.gridCount = ts.slices;
            track.send.amount = spec.sendA;
            track.send.amountB = spec.sendB;
            program(pattern, static_cast<int>(t), ts.steps);
        }
    }

    // The FX: through the domain's edits, as a user's SELECT FX would set them.
    edit::CommandBus bus(std::move(project));
    bool ok = true;
    for (std::size_t r = 0; r < set.size(); ++r)
    {
        const int scene = static_cast<int>(r);
        for (std::size_t u = 0; u < set[r].rackChain.size(); ++u)
            ok = addDevice(bus, scene,
                           {domain::ChainTarget::Rack, static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(u)},
                           set[r].rackChain[u]) &&
                 ok;
    }
    // The showcase chain (DeviceView): ACID rack, track 1 "Acid Line" — EQ, compressor, saturator, delay, reverb.
    const std::array<DeviceSpec, 5> acidChain {{{EffectType::StudioEq, {}},
                                                {EffectType::StudioComp, {}},
                                                {EffectType::Saturator, {}},
                                                {EffectType::MultiDelay, {}},
                                                {EffectType::MultiReverb, {}}}};
    for (std::size_t u = 0; u < acidChain.size(); ++u)
        ok = addDevice(bus, 3, {domain::ChainTarget::Track, 0, static_cast<std::uint8_t>(u)}, acidChain[u]) && ok;
    // KICK track 1: a compressor; PERC clap: an EQ (a few track chains, as a real set has).
    ok = addDevice(bus, 0, {domain::ChainTarget::Track, 0, 0}, {EffectType::StudioComp, {}}) && ok;
    ok = addDevice(bus, 1, {domain::ChainTarget::Track, 2, 0}, {EffectType::StudioEq, {}}) && ok;
    // Send A: delay, Send B: reverb, master: EQ + limiter.
    ok = addDevice(bus, 0, {domain::ChainTarget::Send, 0, 0}, {EffectType::MultiDelay, {}}) && ok;
    ok = addDevice(bus, 0, {domain::ChainTarget::Send, 1, 0}, {EffectType::MultiReverb, {}}) && ok;
    ok = addDevice(bus, 0, {domain::ChainTarget::Master, 0, 0}, {EffectType::StudioEq, {}}) && ok;
    ok = addDevice(bus, 0, {domain::ChainTarget::Master, 0, 1}, {EffectType::MasterLimiter, {}}) && ok;
    if (! ok)
        return 1;

    const fs::path projects = data / "Projects";
    const fs::path system = data / "System";
    fs::create_directories(projects);
    fs::create_directories(system);
    const fs::path bundle = projects / (std::string(kProjectName) + ".sixteen");
    if (const auto saved = store::saveBundle(bus.project(), bundle); ! saved)
    {
        std::fprintf(stderr, "demo: save: %s\n", saved.error().message.c_str());
        return 1;
    }
    // The resume record: the app (and the capture driver) reopen the demo at start-up, rack 1 pattern 1 track 1.
    store::Resume resume({system, system / "autosave"});
    if (const auto marked = resume.markLoaded(bundle, {}); ! marked)
    {
        std::fprintf(stderr, "demo: resume: %s\n", marked.error().message.c_str());
        return 1;
    }
    if (const auto copy = store::saveBundle(bus.project(), resume.copyBundle()); ! copy)
    {
        std::fprintf(stderr, "demo: resume copy: %s\n", copy.error().message.c_str());
        return 1;
    }
    int tracks = 0;
    for (const auto& r : set)
        tracks += static_cast<int>(r.tracks.size());
    std::printf("demo: \"%s\": %zu racks, %d tracks, %zu samples, %.0f BPM\n", kProjectName, set.size(), tracks,
                bus.project().samples.size(), kTempo);
    return 0;
}
