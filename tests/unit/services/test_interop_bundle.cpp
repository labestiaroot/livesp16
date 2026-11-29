// A stock project imported into a native bundle: source/original.prj, the report and the import state beside the
// chunks; the re-import of an unedited project imported by an older importer, and the cases that keep the project.
#include "base/Sha256.h"
#include "base/os/File.h"
#include "services/interop/sp16/PrjBundle.h"

#include "InteropFixtures.h"

#include <catch_amalgamated.hpp>

using namespace services::interop::sp16;
namespace store = services::store;

namespace
{
std::string textOf(const fs::path& f)
{
    auto b = base::os::readFile(f.string());
    REQUIRE(b);
    return {reinterpret_cast<const char*>(b.value().data()), b.value().size()};
}

// What an older importer left: the same bundle with origin.importer 2 and its state.
void ageImport(const fs::path& bundle)
{
    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    auto& p = *opened.value().project;
    p.origin.importer = kImporterVersion - 1;
    p.scenes[3].name = "OLD IMPORT"; // what the older importer got wrong
    store::SaveOptions so;
    const auto state = projectState(p);
    const auto b = std::as_bytes(std::span(state.data(), state.size()));
    so.extraFiles.emplace_back(std::string(kImportStateFile), std::vector<std::byte>(b.begin(), b.end()));
    REQUIRE(store::saveBundle(p, bundle, so));
}

PrjBundleOptions optionsFor(const interop_test::Generated& g)
{
    PrjBundleOptions o;
    o.disk.diskRoot = g.diskRoot;
    return o;
}
} // namespace

TEST_CASE("prj bundle: the import writes the original, the report and the state; it opens as imported",
          "[services][interop]")
{
    INTEROP_FIXTURE(g, "full");
    const auto bundle = interop_test::runDir() / "full-import.sixteen";
    auto im = importPrjFile(g.prj, bundle, optionsFor(g));
    REQUIRE(im);
    const auto& p = *im.value().project;
    const auto bytes = interop_test::bytesOf(g.prj);
    CHECK(p.origin.format == "sp16-prj");
    CHECK(p.origin.file == g.prj.filename().string());
    CHECK(p.origin.contentId == base::Sha256::contentId(bytes));
    CHECK(p.origin.importer == kImporterVersion);
    CHECK(interop_test::bytesOf(bundle / kOriginalPrjFile) == bytes);
    const auto json = textOf(bundle / kImportReportFile);
    CHECK(json.starts_with("{\n  \"direction\": \"import\""));
    CHECK(json == im.value().report.toJson());
    CHECK(im.value().report.counts.samples > 0);
    CHECK(textOf(bundle / kImportStateFile) == projectState(p));

    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    CHECK(*opened.value().project == p);
    auto r = refreshImport(opened.value(), bundle, optionsFor(g));
    REQUIRE(r);
    CHECK(r.value().what == Refresh::Current);

    CHECK_FALSE(importPrjFile(interop_test::runDir() / "nowhere.prj", bundle));
}

TEST_CASE("prj bundle: an unedited project of an older importer is imported again; its samples stay",
          "[services][interop]")
{
    INTEROP_FIXTURE(g, "full");
    const auto bundle = interop_test::runDir() / "full-refresh.sixteen";
    auto first = importPrjFile(g.prj, bundle, optionsFor(g));
    REQUIRE(first);
    ageImport(bundle);

    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    CHECK(opened.value().project->scenes[3].name == "OLD IMPORT");
    // The disk is gone: the pool entries of the first import are what the samples resolve to.
    auto r = refreshImport(opened.value(), bundle, {});
    REQUIRE(r);
    CHECK(r.value().what == Refresh::Reimported);
    const auto& p = *opened.value().project;
    CHECK(p == *first.value().project);
    CHECK(r.value().report.counts.samplesMissing == first.value().report.counts.samplesMissing);
    CHECK(textOf(bundle / kImportStateFile) == projectState(p));
    CHECK(textOf(bundle / kImportReportFile) == r.value().report.toJson());

    auto again = store::openBundle(bundle);
    REQUIRE(again);
    CHECK(*again.value().project == p);
    CHECK(refreshImport(again.value(), bundle, {}).value().what == Refresh::Current);
}

TEST_CASE("prj bundle: edited, read-only, made here or without its original: not re-imported",
          "[services][interop]")
{
    INTEROP_FIXTURE(g, "midi");
    const auto bundle = interop_test::runDir() / "midi-keep.sixteen";
    REQUIRE(importPrjFile(g.prj, bundle, optionsFor(g)));
    ageImport(bundle);

    {
        auto opened = store::openBundle(bundle);
        REQUIRE(opened);
        opened.value().readOnly = true;
        CHECK(refreshImport(opened.value(), bundle).value().what == Refresh::ReadOnly);
    }
    {
        auto opened = store::openBundle(bundle);
        REQUIRE(opened);
        opened.value().project->settings.tempo += 1.0; // an edit, saved
        REQUIRE(store::saveBundle(*opened.value().project, bundle));
        auto edited = store::openBundle(bundle);
        REQUIRE(edited);
        const auto before = *edited.value().project;
        CHECK(refreshImport(edited.value(), bundle).value().what == Refresh::Edited);
        CHECK(*edited.value().project == before);
    }
    {
        ageImport(bundle);
        std::filesystem::remove(bundle / kOriginalPrjFile);
        auto opened = store::openBundle(bundle);
        REQUIRE(opened);
        CHECK(refreshImport(opened.value(), bundle).value().what == Refresh::NoOriginal);
        CHECK(opened.value().project->scenes[3].name == "OLD IMPORT");
    }
    {
        const auto made = interop_test::runDir() / "made-here.sixteen";
        REQUIRE(store::saveBundle(*model::newProject(), made));
        auto opened = store::openBundle(made);
        REQUIRE(opened);
        CHECK(refreshImport(opened.value(), made).value().what == Refresh::NotImported);
    }
}
