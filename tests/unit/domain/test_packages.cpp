// domain::packages::savePackage (SAVE AS PACKAGE, manual A p.74): a v2 project becomes a stock .tpkg holding its
// samples (with their .dat sidecars), and opening that package brings the tracks' samples back from
// Samples/[Imported]/<name>/.
#include "base/os/File.h"
#include "base/os/Process.h"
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
