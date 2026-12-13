// PR-E1E2 SoD QA (P0-2F): Packages::pack (SAVE AS PACKAGE) and StockPackage::unpackSamples leave zero
// stale staging files and preserve existing targets atomically. Every case drives the compiled production
// APIs and asserts on-disk effects; no source file is read as text.
#include "base/os/File.h"
#include "base/os/Process.h"
#include "domain/Packages.h"
#include "model/Project.h"
#include "services/interop/sp16/StockPackage.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace sp = services::interop::sp16;

namespace
{
fs::path scratch(const char* name)
{
    const auto d = fs::temp_directory_path() / ("freesp16-pr-e1e2-" + std::to_string(base::os::processId())) / name;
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

// Staging leftovers of the old (fixed ".new") and new (unique ".tmp-") schemes, non-recursive.
int stagingCount(const fs::path& folder)
{
    int n = 0;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
    {
        const std::string leaf = it->path().filename().string();
        if (leaf.find(".new") != std::string::npos || leaf.find(".tmp-") != std::string::npos ||
            leaf.find(".tmp") != std::string::npos)
            ++n;
    }
    return n;
}

int tmpCountRecursive(const fs::path& folder)
{
    int n = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
    {
        const std::string leaf = it->path().filename().string();
        if (leaf.find(".tmp-") != std::string::npos || leaf.find(".tmp") != std::string::npos)
            ++n;
    }
    return n;
}
} // namespace

TEST_CASE("pr-e1e2 packages: pack leaves no .new/.tmp files and failed saves keep the old target",
          "[pr-e1e2][packages]")
{
    const auto lib = scratch("lib");
    const auto out = scratch("out");
    REQUIRE(base::os::writeFileSynced((lib / "kick.wav").string(), payload(3000, 1)));
    auto p = model::newProject();
    p->samples.push_back({"sha256:a", "$Lib/kick.wav", "kick.wav", {}});
    p->scenes[0].tracks[0].playback.sample = "sha256:a";
    const auto fileOf = [&](const model::SampleRef& ref) -> std::optional<fs::path> {
        return lib / ref.path.substr(5); // "$Lib/"
    };

    auto first = domain::packages::savePackage(*p, "Atomic", out, fileOf);
    REQUIRE(first.ok());
    CHECK(stagingCount(out) == 0);
    auto before = base::os::readFile(first.value().file.string());
    REQUIRE(before.ok());

    // Overwriting the same target is atomic too: no staging leftovers, target still a valid package.
    auto second = domain::packages::savePackage(*p, "Atomic", out, fileOf);
    REQUIRE(second.ok());
    CHECK(second.value().file == first.value().file);
    CHECK(stagingCount(out) == 0);
    auto after = base::os::readFile(second.value().file.string());
    REQUIRE(after.ok());
    CHECK(after.value() == before.value());
    REQUIRE(sp::readPackage(after.value()).ok());

    // A failed save (no such scene) creates nothing and preserves the good target byte for byte.
    CHECK_FALSE(domain::packages::exportScene(*p, 99, "Atomic", out, fileOf));
    CHECK(stagingCount(out) == 0);
    auto kept = base::os::readFile(first.value().file.string());
    REQUIRE(kept.ok());
    CHECK(kept.value() == before.value());
}

TEST_CASE("pr-e1e2 packages: unpackSamples replaces targets atomically with no .tmp leftovers",
          "[pr-e1e2][packages]")
{
    const auto lib = scratch("uplib");
    const auto out = scratch("upout");
    REQUIRE(base::os::writeFileSynced((lib / "loop.wav").string(), payload(5000, 7)));
    auto p = model::newProject();
    p->samples.push_back({"sha256:l", "$Lib/loop.wav", "loop.wav", {}});
    p->scenes[0].tracks[0].playback.sample = "sha256:l";
    const auto fileOf = [&](const model::SampleRef& ref) -> std::optional<fs::path> {
        return lib / ref.path.substr(5);
    };

    auto saved = domain::packages::savePackage(*p, "Loops", out, fileOf);
    REQUIRE(saved.ok());
    auto bytes = base::os::readFile(saved.value().file.string());
    REQUIRE(bytes.ok());
    auto pkg = sp::readPackage(bytes.value());
    REQUIRE(pkg.ok());
    REQUIRE_FALSE(pkg.value().files.empty());

    // A pre-existing target with stale bytes is replaced whole (never left half-written).
    const auto folder = scratch("unpacked");
    const std::string firstName = pkg.value().files.front().name;
    REQUIRE(base::os::writeFileSynced((folder / firstName).string(), payload(13, 99)));
    auto tree = sp::unpackSamples(pkg.value(), folder);
    REQUIRE(tree.ok());
    for (const auto& f : pkg.value().files)
    {
        INFO("sample " << f.name);
        auto disk = base::os::readFile((folder / f.name).string());
        REQUIRE(disk.ok());
        CHECK(disk.value() == f.data);
    }
    CHECK(tmpCountRecursive(folder) == 0);

    // Unpacking again over the same folder is idempotent and still leaves no temps.
    REQUIRE(sp::unpackSamples(pkg.value(), folder).ok());
    CHECK(tmpCountRecursive(folder) == 0);
    auto again = base::os::readFile((folder / firstName).string());
    REQUIRE(again.ok());
    CHECK(again.value() == pkg.value().files.front().data);
}
