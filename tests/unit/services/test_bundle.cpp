// The native bundle: manifest + project + 16 scene chunks, dirty-only saves, damage contained to one chunk, newer
// schemas read-only, foreign files carried over, interrupted saves finished at open.
#include "services/store/Bundle.h"

#include "base/os/File.h"
#include "services/store/AtomicWriter.h"

#include <catch_amalgamated.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

using namespace services::store;
namespace fs = std::filesystem;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "services" / ("bundle-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

std::string readText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

std::unique_ptr<model::Project> sampleProject()
{
    auto p = model::newProject();
    p->settings.tempo = 97.5;
    p->scenes[2].name = "Verse";
    p->scenes[2].bpm = 140.0;
    auto& t = p->scenes[2].tracks[4];
    t.type = model::TrackType::As1;
    t.midi.notes = {48, 7, 0, -12};
    t.midi.bankLsb = 3;
    t.motion.push_back({"track.volume", 0, {{0.0, 10.0, {}}, {7.5, 120.0, {}}}, {}});
    auto& pat = p->scenes[2].patterns[1];
    pat.length = 32;
    pat.cells[4][0] = {model::Trig::Full, 90, 0, 0};
    pat.cells[4][31] = {model::Trig::Half, 127, -3, 2};
    pat.setLock({31, 4, model::LockSlot::MidiNote, 72.0, model::LockChange::Hold});
    pat.setLock({0, 4, model::LockSlot::Cc2P4, 64.0, {}});
    p->scenes[15].tracks[15].insertFx[1].type = model::EffectType::Reverb;
    p->scenes[15].tracks[15].insertFx[1].params = {0.1, 0.2, 0.3, 0.4, 0.5, 0.6};
    p->midiLearn.push_back({10, 74, "fx1.p1", 3, {}});
    p->samples.push_back({"sha256:00ff", "$Lib/Kicks/k1.wav", "k1", {}});
    return p;
}

void corrupt(const fs::path& file)
{
    std::fstream f(file, std::ios::in | std::ios::out | std::ios::binary);
    f.seekp(0);
    f.put('\xff');
}
} // namespace

TEST_CASE("bundle: a project saves into 18 files and opens as saved", "[services][bundle]")
{
    const auto dir = scratch("roundtrip");
    const auto bundle = dir / "Song.sixteen";
    const auto p = sampleProject();
    REQUIRE(saveBundle(*p, bundle).ok());
    CHECK(fs::is_regular_file(bundle / "manifest.cbor"));
    CHECK(fs::is_regular_file(bundle / "project.cbor"));
    CHECK(fs::is_regular_file(bundle / "scene-01.cbor"));
    CHECK(fs::is_regular_file(bundle / "scene-16.cbor"));
    CHECK(std::distance(fs::directory_iterator(bundle), fs::directory_iterator()) == 18);
    CHECK(fs::file_size(bundle / "scene-16.cbor") < 160); // an untouched scene holds only its palette colours

    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(opened.value().report.warnings.empty());
    CHECK_FALSE(opened.value().readOnly);
    CHECK(*opened.value().project == *p);
    // Saving what was opened gives the same bytes (deterministic).
    const auto before = readText(bundle / "scene-03.cbor");
    REQUIRE(saveBundle(*opened.value().project, bundle).ok());
    CHECK(readText(bundle / "scene-03.cbor") == before);
}

TEST_CASE("bundle: the delays' MODE (the slot's type1) saves and opens in every slot and in a slot's memory",
          "[services][bundle]")
{
    const auto dir = scratch("delay-mode");
    const auto bundle = dir / "Delay.sixteen";
    auto p = model::newProject();
    auto& sc = p->scenes[2];
    auto& ins = sc.tracks[4].insertFx;
    ins[0].type = ins[1].type = model::EffectType::InsertDelay;
    ins[1].type1 = 1; // TAPE on FX2, DIGITAL on FX1
    p->sendFx.type = p->masterFx.type = model::EffectType::SendDelay;
    p->sendFx.type1 = p->masterFx.type1 = 1;
    // a delay set to TAPE, then replaced by REVERB in the same slot: its settings wait in the slot's memory (FX-007)
    auto& other = sc.tracks[5].insertFx[0];
    other.type = model::EffectType::Reverb;
    model::EffectSettings kept;
    kept.type = model::EffectType::InsertDelay;
    kept.type1 = 1;
    other.memory.push_back(kept);
    REQUIRE(saveBundle(*p, bundle).ok());
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    const auto& back = opened.value().project->scenes[2];
    CHECK(back.tracks[4].insertFx[0].type1 == 0);
    CHECK(back.tracks[4].insertFx[1].type1 == 1);
    CHECK(opened.value().project->sendFx.type1 == 1);
    CHECK(opened.value().project->masterFx.type1 == 1);
    REQUIRE(back.tracks[5].insertFx[0].memory.size() == 1);
    CHECK(back.tracks[5].insertFx[0].memory[0].type == model::EffectType::InsertDelay);
    CHECK(back.tracks[5].insertFx[0].memory[0].type1 == 1);
    CHECK(*opened.value().project == *p);
}

TEST_CASE("bundle: a save rewrites only the dirty chunks", "[services][bundle]")
{
    const auto dir = scratch("dirty");
    const auto bundle = dir / "Song.sixteen";
    auto p = sampleProject();
    REQUIRE(saveBundle(*p, bundle).ok());
    const auto scene1 = fs::last_write_time(bundle / "scene-01.cbor");
    const auto project = fs::last_write_time(bundle / "project.cbor");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    p->scenes[3].tracks[0].volume = 64;
    Dirty dirty = Dirty::none();
    dirty.scenes.set(3);
    REQUIRE(saveBundle(*p, bundle, {dirty, "2"}).ok());
    CHECK(fs::last_write_time(bundle / "scene-01.cbor") == scene1);  // carried over (a hard link)
    CHECK(fs::last_write_time(bundle / "project.cbor") == project);
    CHECK(fs::last_write_time(bundle / "scene-04.cbor") != scene1);
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(opened.value().report.warnings.empty());
    CHECK(*opened.value().project == *p);
}

TEST_CASE("bundle: a damaged scene costs that scene, not the project", "[services][bundle]")
{
    const auto dir = scratch("damage");
    const auto bundle = dir / "Song.sixteen";
    const auto p = sampleProject();
    REQUIRE(saveBundle(*p, bundle).ok());
    corrupt(bundle / "scene-03.cbor");
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    const auto& o = opened.value();
    REQUIRE(o.report.warnings.size() >= 1);
    CHECK(o.report.warnings[0].find("scene-03.cbor does not match its checksum") != std::string::npos);
    CHECK(o.project->scenes[15].tracks[15].insertFx[1].type == model::EffectType::Reverb); // the rest is there
    CHECK(o.project->settings.tempo == 97.5);
    CHECK(o.project->scenes[2].tracks[4].type == model::TrackType::Sample); // scene 3 fell back to defaults

    fs::remove(bundle / "scene-07.cbor");
    auto missing = openBundle(bundle);
    REQUIRE(missing.ok());
    bool reported = false;
    for (const auto& w : missing.value().report.warnings)
        reported = reported || w.find("scene-07.cbor cannot be read") != std::string::npos;
    CHECK(reported);
}

TEST_CASE("bundle: a chunk from a newer build opens read-only", "[services][bundle]")
{
    const auto dir = scratch("newer");
    const auto bundle = dir / "Song.sixteen";
    REQUIRE(saveBundle(*sampleProject(), bundle).ok());
    // Rewrite the manifest with scene 5 at schema 9.
    auto bytes = base::os::readFile((bundle / "manifest.cbor").string());
    REQUIRE(bytes.ok());
    auto v = cbor::decode(bytes.value()).value();
    for (auto& [k, val] : v.map())
        if (k.asInt() == 4)
            for (auto& c : val.array())
                if (c.find(1)->asText() == "scene-05.cbor")
                    c.set(2, 9);
    v.set(3, "2.9");
    const auto out = cbor::encode(v);
    REQUIRE(base::os::writeFileSynced((bundle / "manifest.cbor").string(), out).ok());
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(opened.value().readOnly);
    CHECK(opened.value().readOnlyReason.find("2.9") != std::string::npos);
    CHECK(opened.value().readOnlyReason.find("scene-05.cbor schema 9") != std::string::npos);
}

TEST_CASE("bundle: a project.cbor of schema 1 opens with its SWING 50–75 read as the shown 0–50", "[services][bundle]")
{
    const auto dir = scratch("swing1");
    const auto bundle = dir / "Song.sixteen";
    // Edge cases: explicit 50 -> 0 and 49 -> 0 (schema 1 values below the old 50..75 window clamp to 0).
    for (const auto& [stored, opens] : {std::pair {60, 20}, std::pair {75, 50}, std::pair {0, 0}, std::pair {50, 0},
                                        std::pair {49, 0}})
    {
        auto p = sampleProject();
        p->settings.swing = stored; // as 0.2.1 wrote it (0 = never written: 0.2.1's default 50)
        REQUIRE(saveBundle(*p, bundle).ok());
        auto bytes = base::os::readFile((bundle / "manifest.cbor").string());
        REQUIRE(bytes.ok());
        auto v = cbor::decode(bytes.value()).value();
        for (auto& [k, val] : v.map())
            if (k.asInt() == 4)
                for (auto& c : val.array())
                    if (c.find(1)->asText() == "project.cbor")
                        c.set(2, 1);
        REQUIRE(base::os::writeFileSynced((bundle / "manifest.cbor").string(), cbor::encode(v)).ok());
        auto opened = openBundle(bundle);
        REQUIRE(opened.ok());
        CHECK(opened.value().project->settings.swing == opens);
        CHECK_FALSE(opened.value().readOnly);
    }
}

TEST_CASE("bundle: other files and a newer build's chunks survive saves", "[services][bundle]")
{
    const auto dir = scratch("carry");
    const auto bundle = dir / "Song.sixteen";
    auto p = sampleProject();
    REQUIRE(saveBundle(*p, bundle).ok());
    fs::create_directories(bundle / "samples");
    std::ofstream(bundle / "samples" / "k1.wav") << "RIFF";
    fs::create_directories(bundle / "source");
    std::ofstream(bundle / "source" / "original.prj") << "vltrgzip";
    p->settings.swing = 60;
    REQUIRE(saveBundle(*p, bundle).ok());
    CHECK(readText(bundle / "samples" / "k1.wav") == "RIFF");
    CHECK(readText(bundle / "source" / "original.prj") == "vltrgzip");
    CHECK(openBundle(bundle).value().project->settings.swing == 60);
}

TEST_CASE("bundle: what is not a project is refused, an interrupted save is finished", "[services][bundle]")
{
    const auto dir = scratch("refuse");
    CHECK_FALSE(openBundle(dir / "Nothing.sixteen").ok());
    fs::create_directories(dir / "Empty.sixteen");
    const auto r = openBundle(dir / "Empty.sixteen");
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().message == "This is not a project (no manifest)");

    const auto bundle = dir / "Song.sixteen";
    REQUIRE(saveBundle(*sampleProject(), bundle).ok());
    fs::rename(bundle, AtomicWriter::sealedOf(bundle)); // killed between move-old and install
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK_FALSE(opened.value().recovery.empty());
    CHECK(opened.value().project->settings.tempo == 97.5);
}

TEST_CASE("bundle: crc32c is the Castagnoli CRC", "[services][bundle]")
{
    const std::string check = "123456789";
    CHECK(crc32c({reinterpret_cast<const std::byte*>(check.data()), check.size()}) == 0xE3069283u);
}

#include "services/store/JsonDump.h"

TEST_CASE("bundle: the JSON dump names fields and shows only what differs", "[services][bundle]")
{
    const auto p = sampleProject();
    const auto json = dumpJson(*p);
    CHECK(json.find("\"tempo\": 97.5") != std::string::npos);
    CHECK(json.find("\"name\": \"Verse\"") != std::string::npos);
    CHECK(json.find("\"notes\": [48, 7, 0, -12]") != std::string::npos);
    CHECK(json.find("\"masterVolume\"") == std::string::npos); // a default
    CHECK(dumpJson(model::Project {}) == "{}\n");
    CHECK(dumpJson(*model::newProject()).find("\"colour\": 15") != std::string::npos); // track 16's palette colour
    CHECK(dumpJson(*model::newProject(), {.full = true}).find("\"masterVolume\": 100") != std::string::npos);
    model::Track t;
    t.unknown.fields.push_back({77, {std::byte {0x18}, std::byte {0x2a}}});
    CHECK(dumpJson(t) == "{\n  \"#77\": \"cbor:182a\"\n}\n");
}

TEST_CASE("bundle: a value set back to the member default reopens as set, not as newProject()'s", "[services][bundle]")
{
    const auto bundle = scratch("defaults") / "Song.sixteen";
    auto p = model::newProject();
    p->scenes[1].tracks[8].colour = 0; // newProject() gives track 9 palette colour 8
    p->scenes[2].colour = -1;          // and scene 3 colour 2
    REQUIRE(saveBundle(*p, bundle).ok());
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(opened.value().project->scenes[1].tracks[8].colour == 0);
    CHECK(opened.value().project->scenes[2].colour == -1);
    CHECK(opened.value().project->scenes[1].tracks[7].colour == 7);
    CHECK(*opened.value().project == *p);
}

TEST_CASE("bundle: SaveOptions::folders rebuilds named folders, prunes unreferenced files, and keeps samples",
          "[services][bundle][d1.1]")
{
    const auto dir = scratch("folders");
    const auto bundle = dir / "Song.sixteen";
    const auto session = dir / "session";
    fs::create_directories(session);
    std::ofstream(session / "a.clapstate") << "state-a";
    std::ofstream(session / "b.clapstate") << "state-b";

    auto p = sampleProject();
    SaveOptions opt;
    opt.folders.push_back({"plugins", {{"a.clapstate", session / "a.clapstate"}}});
    REQUIRE(saveBundle(*p, bundle, opt).ok());
    CHECK(readText(bundle / "plugins" / "a.clapstate") == "state-a");
    CHECK_FALSE(fs::exists(bundle / "plugins" / "b.clapstate"));

    // Add a sample (preserved) and a stray plugin state (pruned on next save).
    fs::create_directories(bundle / "samples");
    std::ofstream(bundle / "samples" / "kick.wav") << "RIFF";
    std::ofstream(bundle / "plugins" / "stray.clapstate") << "orphan";

    // Rebuild plugins/ using a file already inside the bundle + a new file from session.
    SaveOptions opt2;
    opt2.folders.push_back(
        {"plugins", {{"a.clapstate", bundle / "plugins" / "a.clapstate"}, {"b.clapstate", session / "b.clapstate"}}});
    REQUIRE(saveBundle(*p, bundle, opt2).ok());
    CHECK(readText(bundle / "plugins" / "a.clapstate") == "state-a");
    CHECK(readText(bundle / "plugins" / "b.clapstate") == "state-b");
    CHECK_FALSE(fs::exists(bundle / "plugins" / "stray.clapstate"));
    CHECK(readText(bundle / "samples" / "kick.wav") == "RIFF");

    // Empty folder file list prunes all previous plugin states cleanly.
    SaveOptions opt3;
    opt3.folders.push_back({"plugins", {}});
    REQUIRE(saveBundle(*p, bundle, opt3).ok());
    CHECK_FALSE(fs::exists(bundle / "plugins" / "a.clapstate"));
    CHECK_FALSE(fs::exists(bundle / "plugins" / "b.clapstate"));
    CHECK(readText(bundle / "samples" / "kick.wav") == "RIFF");
}
