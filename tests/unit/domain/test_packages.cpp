// domain::packages::savePackage (SAVE AS PACKAGE, manual A p.74): a v2 project becomes a stock .tpkg holding its
// samples (with their .dat sidecars), and opening that package brings the tracks' samples back from
// Samples/[Imported]/<name>/.
#include "base/os/File.h"
#include "base/os/Process.h"
#include "domain/FxEdits.h"
#include "domain/Packages.h"
#include "model/Project.h"
#include "services/interop/sp16/StockPackage.h"

#include <catch_amalgamated.hpp>

#include <filesystem>

namespace fs = std::filesystem;
namespace sp = services::interop::sp16;

namespace
{
fs::path scratch(const char* name)
{
    const auto d = fs::temp_directory_path() / ("freesp16-packages-" + std::to_string(base::os::processId())) / name;
    fs::remove_all(d);
    fs::create_directories(d);
    return d;
}

std::vector<std::byte> payload(std::size_t n, int seed)
{
    std::vector<std::byte> b(n);
    for (std::size_t k = 0; k < n; ++k)
        b[k] = static_cast<std::byte>((k * 31 + static_cast<std::size_t>(seed)) & 0xff);
    return b;
}
} // namespace

TEST_CASE("packages: SAVE AS PACKAGE writes a stock .tpkg the stock path opens again")
{
    const auto lib = scratch("lib");
    const auto out = scratch("out");
    REQUIRE(base::os::writeFileSynced((lib / "kick.wav").string(), payload(3000, 1)));
    REQUIRE(base::os::writeFileSynced((lib / "kick.wav.dat").string(), payload(40, 2)));
    fs::create_directories(lib / "b");
    REQUIRE(base::os::writeFileSynced((lib / "b" / "kick.wav").string(), payload(2000, 4))); // the same file name

    auto p = model::newProject();
    p->samples.push_back({"sha256:a", "$Lib/kick.wav", "kick.wav", {}});
    p->samples.push_back({"sha256:b", "$Lib/b/kick.wav", "kick.wav", {}});
    p->samples.push_back({"sha256:c", "$Lib/gone.wav", "gone.wav", {}});
    p->scenes[0].tracks[0].playback.sample = "sha256:a";
    p->scenes[0].tracks[1].playback.sample = "sha256:b";
    p->scenes[2].tracks[4].playback.sample = "sha256:a"; // used twice: packed once
    p->scenes[0].tracks[2].playback.sample = "sha256:c";
    const auto fileOf = [&](const model::SampleRef& ref) -> std::optional<fs::path> {
        return lib / ref.path.substr(5); // "$Lib/"
    };

    CHECK_FALSE(domain::packages::savePackage(*p, "bad/name", out, fileOf));
    auto saved = domain::packages::savePackage(*p, "My Set", out, fileOf);
    REQUIRE(saved);
    CHECK(saved.value().file == out / "My Set.tpkg");
    CHECK(saved.value().samples == 2);
    CHECK(saved.value().missing == 1);
    CHECK_FALSE(fs::exists(out / "My Set.tpkg.new"));

    auto bytes = base::os::readFile(saved.value().file.string());
    REQUIRE(bytes);
    auto pkg = sp::readPackage(bytes.value());
    REQUIRE(pkg);
    CHECK(pkg.value().projectEntry == "My Set.prj");
    REQUIRE(pkg.value().files.size() == 3);
    CHECK(pkg.value().files[0].name == "kick.wav");
    CHECK(pkg.value().files[1].name == "kick.wav.dat");
    CHECK(pkg.value().files[2].name == "kick (1).wav");

    // Opened again (as the stock unit would): the samples come back on their tracks.
    const auto disk = scratch("disk");
    const auto tpkg = disk / "My Set.tpkg";
    fs::copy_file(saved.value().file, tpkg);
    auto opened = sp::openPackageFile(tpkg, disk, disk / "bundle");
    REQUIRE(opened);
    const auto& q = *opened.value().project;
    const auto fileIn = [&](int s, int t) {
        const auto* ref = q.sample(q.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)].playback.sample);
        return ref != nullptr ? fs::path(ref->path).filename().string() : std::string();
    };
    CHECK(fileIn(0, 0) == "kick.wav");
    CHECK(fileIn(0, 1) == "kick (1).wav");
    CHECK(fileIn(2, 4) == "kick.wav");
    const auto imported = disk / "Samples" / "[Imported]" / "My Set";
    CHECK(base::os::readFile((imported / "kick (1).wav").string()).value() == payload(2000, 4));
    CHECK(fs::is_regular_file(imported / "kick.wav.dat"));
}

TEST_CASE("packages: EXPORT SCENE then IMPORT SCENE brings the scene and its samples into another scene")
{
    const auto lib = scratch("scene-lib");
    const auto out = scratch("scene-out");
    REQUIRE(base::os::writeFileSynced((lib / "loop.wav").string(), payload(5000, 7)));
    auto p = model::newProject();
    p->samples.push_back({"sha256:l", "$Lib/loop.wav", "loop.wav", {}});
    p->scenes[3].tracks[2].playback.sample = "sha256:l";
    p->scenes[3].patterns[0].cells[2][4] = {model::Trig::Full, 100, 0, 0};
    const auto fileOf = [&](const model::SampleRef& ref) -> std::optional<fs::path> { return lib / ref.path.substr(5); };

    auto saved = domain::packages::exportScene(*p, 3, "Groove A", out, fileOf);
    REQUIRE(saved);
    CHECK(saved.value().file == out / "Groove A.scn");
    CHECK(saved.value().samples == 1);
    CHECK_FALSE(domain::packages::exportScene(*p, 99, "x", out, fileOf));

    const auto disk = scratch("scene-disk");
    auto im = sp::importScenePackageFile(saved.value().file, disk);
    REQUIRE(im);
    edit::CommandBus bus(model::newProject());
    REQUIRE(domain::packages::importScene(bus, 7, *im.value().project));
    const auto& q = bus.project();
    CHECK(q.scenes[7].name == "Groove A");
    CHECK(q.scenes[7].patterns[0].cells[2][4].trig == model::Trig::Full);
    const auto* ref = q.sample(q.scenes[7].tracks[2].playback.sample);
    REQUIRE(ref != nullptr);
    CHECK(base::os::readFile(ref->path).value() == payload(5000, 7));
    REQUIRE(bus.canUndo());
    bus.undo();
    CHECK(bus.project().scenes[7].name != "Groove A");
    CHECK(bus.project().samples.empty());
}

TEST_CASE("packages: importScene preserves destination launchMode", "[domain][packages][launch]")
{
    auto dest = model::newProject();
    dest->scenes[3].bus.launchMode = model::LaunchMode::Layered;
    dest->scenes[3].bus.name = "DST";
    auto imported = model::newProject();
    imported->scenes[0].bus.launchMode = model::LaunchMode::Exclusive;
    imported->scenes[0].bus.name = "SRC";
    imported->scenes[0].name = "INCOMING";
    edit::CommandBus bus(std::move(dest));
    const auto original = std::make_unique<model::Project>(bus.project());

    REQUIRE(domain::packages::importScene(bus, 3, *imported));
    CHECK(bus.project().scenes[3].name == "INCOMING");
    CHECK(bus.project().scenes[3].bus.name == "SRC");
    CHECK(bus.project().scenes[3].bus.launchMode == model::LaunchMode::Layered);
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);
    REQUIRE(bus.redo());
    CHECK(bus.project().scenes[3].bus.launchMode == model::LaunchMode::Layered);

    auto destExclusive = model::newProject();
    destExclusive->scenes[4].bus.launchMode = model::LaunchMode::Exclusive;
    auto importedLayered = model::newProject();
    importedLayered->scenes[0].bus.launchMode = model::LaunchMode::Layered;
    importedLayered->scenes[0].name = "OTHER";
    edit::CommandBus bus2(std::move(destExclusive));
    REQUIRE(domain::packages::importScene(bus2, 4, *importedLayered));
    CHECK(bus2.project().scenes[4].name == "OTHER");
    CHECK(bus2.project().scenes[4].bus.launchMode == model::LaunchMode::Exclusive);
}

TEST_CASE("packages: importScene enforces 64-track FX chain budget deterministically",
    "[domain][packages][fx-budget]")
{
    auto dest = model::newProject();
    for (int r = 0; r < 3; ++r)
    {
        for (int t = 0; t < base::kTracks; ++t)
        {
            dest->scenes[static_cast<std::size_t>(r)].tracks[static_cast<std::size_t>(t)].insertFx[0].type =
                model::EffectType::Chorus;
        }
    }
    for (int t = 0; t < 12; ++t)
    {
        dest->scenes[3].tracks[static_cast<std::size_t>(t)].insertFx[0].type = model::EffectType::Chorus;
    }
    REQUIRE(domain::activeTrackFxChainCount(*dest) == 60);

    auto imported = model::newProject();
    for (int t = 0; t < 8; ++t)
    {
        imported->scenes[0].tracks[static_cast<std::size_t>(t)].insertFx[0].type = model::EffectType::Chorus;
    }
    imported->scenes[0].name = "FULL";
    edit::CommandBus bus(std::move(dest));
    const auto original = std::make_unique<model::Project>(bus.project());

    REQUIRE(domain::packages::importScene(bus, 7, *imported));
    CHECK(domain::activeTrackFxChainCount(bus.project()) <= base::kMaxActiveTrackChains);
    for (int t = 0; t < 4; ++t)
    {
        CHECK(bus.project().scenes[7].tracks[static_cast<std::size_t>(t)].insertFx[0].type ==
            model::EffectType::Chorus);
    }
    for (int t = 4; t < 8; ++t)
    {
        CHECK(bus.project().scenes[7].tracks[static_cast<std::size_t>(t)].insertFx[0].type ==
            model::EffectType::Off);
    }
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);
    REQUIRE(bus.redo());
    CHECK(domain::activeTrackFxChainCount(bus.project()) <= base::kMaxActiveTrackChains);
}

TEST_CASE("packages: importScene sanitizes cyclic and dangling track sidechains",
    "[domain][packages][sidechain]")
{
    auto dest = model::newProject();
    auto imported = model::newProject();
    auto& incoming = imported->scenes[0];
    incoming.name = "CYCLE";
    incoming.tracks[0].chainSlot(0).sidechain =
        {model::BusKind::Track, 1, model::SidechainTap::PostFader};
    incoming.tracks[1].chainSlot(0).sidechain =
        {model::BusKind::Track, 0, model::SidechainTap::PostFader};
    incoming.tracks[2].chainSlot(0).sidechain =
        {model::BusKind::Track, 2, model::SidechainTap::PostFader};
    incoming.tracks[3].chainSlot(0).sidechain =
        {model::BusKind::Rack, 99, model::SidechainTap::PostFader};
    incoming.tracks[4].chainSlot(0).sidechain =
        {model::BusKind::Track, 6, model::SidechainTap::PostFader};
    edit::CommandBus bus(std::move(dest));
    const auto original = std::make_unique<model::Project>(bus.project());

    REQUIRE(domain::packages::importScene(bus, 4, *imported));
    const auto& dst = bus.project().scenes[4];
    CHECK(dst.name == "CYCLE");
    CHECK(dst.tracks[0].chainSlot(0).sidechain == model::SidechainSource {});
    CHECK(dst.tracks[1].chainSlot(0).sidechain ==
        model::SidechainSource {model::BusKind::Track, 0, model::SidechainTap::PostFader});
    CHECK(dst.tracks[2].chainSlot(0).sidechain == model::SidechainSource {});
    CHECK(dst.tracks[3].chainSlot(0).sidechain == model::SidechainSource {});
    CHECK(dst.tracks[4].chainSlot(0).sidechain ==
        model::SidechainSource {model::BusKind::Track, 6, model::SidechainTap::PostFader});
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);
    REQUIRE(bus.redo());
    CHECK(bus.project().scenes[4].tracks[2].chainSlot(0).sidechain == model::SidechainSource {});
}
