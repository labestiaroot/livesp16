// Your own stock files, local only and never in CI: every .prj / .rsm under $INTEROP_PRIVATE_DIR (default
// tests/interop/private/, git-ignored) must
//   - re-encode to its exact bytes (the container and the tree);
//   - import without an error, every programmed record naming its own track and step;
//   - export unedited to its own tree, and import from that export as it imported (plan §11.4);
//   - be left untouched (content and modification time).
// Every .wav.dat there must parse. The reports are printed, for sending back (with INTEROP_PRIVATE_JSON set, the
// imported model too, as JSON). Hidden ([.private]): run with
//   INTEROP_PRIVATE_DIR=/path/to/disk tests_services "[.private]" -s
#include "base/Sha256.h"
#include "services/interop/sp16/Exporter.h"
#include "services/store/JsonDump.h"
#include "services/interop/sp16/StockDisk.h"

#include "InteropCompare.h"
#include "InteropFixtures.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>

using namespace services::interop::sp16;

namespace
{
bool endsWith(std::string name, std::string_view suffix)
{
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
    return name.ends_with(suffix);
}
} // namespace

TEST_CASE("prj private: your own project files", "[.private]")
{
    const char* env = std::getenv("INTEROP_PRIVATE_DIR");
    const fs::path dir = env != nullptr ? fs::path(env) : interop_test::sourceDir() / "tests" / "interop" / "private";
    std::vector<fs::path> files;
    std::error_code ec;
    if (fs::is_directory(dir, ec))
        for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec);
             it != fs::recursive_directory_iterator(); it.increment(ec))
            if (it->is_regular_file(ec))
                files.push_back(it->path());
    std::sort(files.begin(), files.end());

    int checked = 0;
    for (const auto& f : files)
    {
        const auto name = f.filename().string();
        INFO(f.string());
        if (endsWith(name, ".wav.dat"))
        {
            const auto w = parseWavDat(interop_test::bytesOf(f));
            CHECK(w);
            if (w)
                std::printf("WAVDAT %s bar=%g bpm=%g sampleNum=%lld\n", name.c_str(), w.value().bar, w.value().bpm,
                            static_cast<long long>(w.value().sampleNum));
            ++checked;
            continue;
        }
        if (! endsWith(name, ".prj") && ! endsWith(name, ".rsm"))
            continue;
        const auto bytes = interop_test::bytesOf(f);
        const auto before = base::Sha256::of(bytes);
        const auto mtime = fs::last_write_time(f);

        auto tree = readContainer(bytes);
        REQUIRE(tree);
        CHECK(writeContainer(tree.value()) == bytes);

        StockDisk disk({inferDiskRoot(fs::absolute(f)), {}, true, 20000, 8});
        ImportOptions io;
        io.samples = disk.resolver();
        auto im = importTree(tree.value(), io);
        CHECK(im);
        std::printf("== %s\n", f.string().c_str());
        if (! im)
        {
            std::printf("IMPORT FAILED %s\n", im.error().message.c_str());
            ++checked;
            continue;
        }
        const auto& report = im.value().report;
        std::printf("%s", report.toText().c_str());
        if (std::getenv("INTEROP_PRIVATE_JSON") != nullptr)
            std::printf("%s\n", services::store::dumpJson(*im.value().project).c_str());
        for (const auto& i : report.items())
            CHECK(i.stockValue.find("naming another step") == std::string::npos);

        ExportOptions eo;
        eo.reimport = io;
        auto e = exportTree(*im.value().project, &tree.value(), eo);
        REQUIRE(e);
        const auto diff = interop_test::firstDiff(tree.value(), e.value().tree);
        INFO("unedited export: " << diff);
        CHECK(diff.empty());
        auto again = importTree(e.value().tree, io);
        REQUIRE(again);
        interop_test::sameProject(*im.value().project, *again.value().project);

        CHECK(base::Sha256::of(interop_test::bytesOf(f)) == before);
        CHECK(fs::last_write_time(f) == mtime);
        ++checked;
    }
    if (checked == 0)
        SKIP("no private files in " << dir.string());
}
