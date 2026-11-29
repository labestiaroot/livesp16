// Golden imports (plan §11.4): each synthetic fixture → model → canonical JSON (store::dumpJson, defaults left out)
// and its MigrationReport as the user reads it (toText: grouped, "×N"), compared byte for byte with
// tests/interop/golden/<name>.project.json and <name>.report.txt. A change to the importer shows up here as a
// reviewable diff of the goldens. After a deliberate change:
//
//   UPDATE_GOLDEN=1 tests_services "golden*"     rewrites the files in the source tree (then review and commit them)
//
// Imported without a disk: every sample is missing ("sp16:<url>"), so nothing depends on where the tests run.
#include "base/os/File.h"
#include "services/interop/sp16/Importer.h"
#include "services/store/JsonDump.h"

#include "InteropFixtures.h"

#include <catch_amalgamated.hpp>

#include <cstdlib>

using namespace services::interop::sp16;
namespace fs = std::filesystem;

namespace
{
constexpr const char* kGolden[] = {"basic", "full", "sparse", "observed", "legacy", "lfo", "midi"};

fs::path goldenDir() { return interop_test::sourceDir() / "tests" / "interop" / "golden"; }

std::span<const std::byte> view(const std::string& s) { return std::as_bytes(std::span(s.data(), s.size())); }

// The first differing line of two texts, for the failure message.
std::string firstDifference(const std::string& want, const std::string& got)
{
    std::size_t line = 1, k = 0;
    for (; k < want.size() && k < got.size() && want[k] == got[k]; ++k)
        line += want[k] == '\n' ? 1 : 0;
    const auto lineOf = [&](const std::string& s)
    {
        const auto from = s.rfind('\n', k == 0 ? 0 : k - 1);
        const auto begin = from == std::string::npos ? 0 : from + 1;
        return s.substr(begin, s.find('\n', begin) - begin);
    };
    return "line " + std::to_string(line) + "\n  golden: " + lineOf(want) + "\n  now:    " + lineOf(got);
}

void compare(const fs::path& file, const std::string& now)
{
    INFO(file.filename().string());
    if (std::getenv("UPDATE_GOLDEN") != nullptr)
    {
        fs::create_directories(file.parent_path());
        REQUIRE(base::os::writeFileSynced(file.string(), view(now)));
        WARN("rewrote " << file.filename().string());
        return;
    }
    auto bytes = base::os::readFile(file.string());
    INFO("missing: run UPDATE_GOLDEN=1 tests_services \"golden*\" and commit tests/interop/golden/");
    REQUIRE(bytes);
    const std::string want(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
    INFO(firstDifference(want, now));
    CHECK(want == now);
}
} // namespace

TEST_CASE("golden: every fixture's import (model and report)", "[services][interop]")
{
    for (const char* name : kGolden)
    {
        INFO(name);
        INTEROP_FIXTURE(g, name);
        auto im = importPrj(interop_test::bytesOf(g.prj));
        REQUIRE(im);
        compare(goldenDir() / (std::string(name) + ".project.json"),
                services::store::dumpJson(*im.value().project) + "\n");
        compare(goldenDir() / (std::string(name) + ".report.txt"), im.value().report.toText());
    }
}
