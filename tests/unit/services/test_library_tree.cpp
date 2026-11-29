// Library tree, listing and search (LIB-001…003, LIB-010, LIB-014; ported from v1 tests/unit/library/test_library.cpp):
// the layout, listing hides '.' names and non-audio files, natural sort, headers and stock sidecars, search across
// locations, alias paths both ways, removable volumes, read-only roots.
#include "LibraryTestAudio.h"

#include "services/interop/sp16/ValueTreeCodec.h"
#include "services/library/SampleLibrary.h"

#include <catch_amalgamated.hpp>

#include <cstring>

using namespace services::library;
namespace fs = std::filesystem;

namespace
{
std::vector<std::string> names(const std::vector<Entry>& entries)
{
    std::vector<std::string> out;
    for (const auto& e : entries)
        out.push_back(e.name);
    return out;
}

void touch(const fs::path& f, const char* text = "x")
{
    REQUIRE(libtest::writeFile(f, std::vector<unsigned char>(text, text + std::strlen(text))));
}

void writeSample(const fs::path& file, std::int64_t frames, int channels = 1, double rate = 44100)
{
    libtest::Spec s;
    s.channels = channels;
    s.rate = rate;
    if (file.extension() == ".aif")
        s.container = libtest::Container::Aiff;
    REQUIRE(libtest::writeFile(file, libtest::encode(s, std::vector<std::vector<float>>(
                                                             static_cast<std::size_t>(channels),
                                                             libtest::sine(frames, 100, rate)))));
}

void writeDat(const fs::path& sample, double bars, double bpm)
{
    using namespace services::interop::sp16;
    Node n;
    n.type = "SampleAdjunctData";
    n.props = {{"bar", Var::ofDouble(bars)}, {"bpm", Var::ofDouble(bpm)}, {"sampleNum", Var::ofInt(0)}};
    const auto b = encodeTree(n);
    std::vector<unsigned char> raw(b.size());
    std::memcpy(raw.data(), b.data(), b.size());
    REQUIRE(libtest::writeFile(fs::path(sample.string() + ".dat"), raw));
}

struct Fixture
{
    Fixture() { REQUIRE(library.setRoot(tmp.dir() / "Lib").ok()); }
    ~Fixture() { workers.drain(); }
    fs::path samples() const { return tmp.dir() / "Lib" / "Samples"; }
    libtest::TempDir tmp {"tree"};
    Workers workers {1};
    SampleLibrary library {workers};
};
} // namespace

TEST_CASE("lib.library: setRoot creates the LIB-001 layout and the $Lib location", "[library][tree]")
{
    Fixture f;
    for (const char* sub : SampleLibrary::kLayout)
        CHECK(fs::is_directory(f.library.root() / sub));
    REQUIRE(f.library.locations().size() == 1);
    CHECK(f.library.locations()[0].alias == "$Lib");
    const auto root = f.library.listNow("", SortOrder::AToZ);
    REQUIRE(root.size() == 1);
    CHECK(root[0].folder);
    CHECK(root[0].name == "Library");
    CHECK(root[0].aliasPath == "$Lib");
    CHECK(names(f.library.listNow("$Lib", SortOrder::AToZ)) ==
          std::vector<std::string> {"Samples", "RenderedAudio", "Recordings"});
}

TEST_CASE("lib.library: listing hides '.' names and non-audio files, sorts, reads headers and sidecars",
          "[library][tree]")
{
    Fixture f;
    const fs::path s = f.samples();
    writeSample(s / "b kick.wav", 4410, 2, 48000);
    writeSample(s / "A snare.aif", 100);
    writeSample(s / "c10.wav", 10);
    writeSample(s / "c9.wav", 10);
    writeSample(s / ".hidden.wav", 10);
    touch(s / "._b kick.wav");
    touch(s / ".DS_Store");
    touch(s / "notes.txt");
    touch(s / "broken.wav", "not really audio");
    fs::create_directories(s / "Loops");
    fs::create_directories(s / ".git");
    writeDat(s / "c9.wav", 2.0, 128.0);

    auto list = f.library.listNow("$Lib/Samples", SortOrder::AToZ);
    REQUIRE(names(list) ==
            std::vector<std::string> {"Loops", "A snare.aif", "b kick.wav", "broken.wav", "c9.wav", "c10.wav"});
    CHECK(list[0].folder);
    CHECK(list[0].aliasPath == "$Lib/Samples/Loops");
    CHECK(list[1].frames == 100);
    CHECK(list[2].frames == 4410);
    CHECK(list[2].channels == 2);
    CHECK(list[2].rate == 48000);
    CHECK(list[2].aliasPath == "$Lib/Samples/b kick.wav");
    CHECK(list[2].file == s / "b kick.wav");
    CHECK_FALSE(list[3].readable);
    CHECK(list[4].bpm == 128.0);
    CHECK(list[4].bars == 2.0);
    CHECK(list[2].bpm == 0.0);

    CHECK(names(f.library.listNow("$Lib/Samples", SortOrder::ZToA)) ==
          std::vector<std::string> {"Loops", "c10.wav", "c9.wav", "broken.wav", "b kick.wav", "A snare.aif"});
    CHECK(f.library.listNow("$Lib/Samples/../..", SortOrder::AToZ).empty()); // never outside a root
    CHECK(f.library.listNow("$Nope", SortOrder::AToZ).empty());
    CHECK(f.library.listNow("Lib/Samples", SortOrder::AToZ).empty());

    std::vector<Entry> async;
    f.library.list("$Lib/Samples", SortOrder::AToZ, [&](std::vector<Entry> e) { async = std::move(e); });
    f.workers.drain();
    CHECK(names(async) == names(list));
}

TEST_CASE("lib.library: text search across every location, hidden names skipped; alias paths both ways",
          "[library][tree]")
{
    Fixture f;
    writeSample(f.samples() / "Drums" / "Kick 01.wav", 10);
    writeSample(f.samples() / "Drums" / ".kick hidden.wav", 10);
    writeSample(f.library.root() / "Recordings" / "take kick.wav", 10);
    writeSample(f.library.root() / "Projects" / "kick in a project.wav", 10); // not browsable
    writeSample(f.samples() / "snare.wav", 10);
    const fs::path ext = f.tmp.dir() / "Stick";
    writeSample(ext / "deep" / "er" / "KICK.aiff", 10);
    f.library.addLocation({"$Ext:Stick", ext, {}, true, false});

    const auto hits = f.library.searchNow("kick");
    REQUIRE(names(hits) == std::vector<std::string> {"Kick 01.wav", "KICK.aiff", "take kick.wav"});
    CHECK(hits[1].aliasPath == "$Ext:Stick/deep/er/KICK.aiff");
    CHECK(hits[1].removable);
    CHECK(f.library.searchNow("  ").empty());
    CHECK(f.library.searchNow("kick", 1).size() == 1);
    std::vector<Entry> async;
    f.library.search("snare", [&](std::vector<Entry> e) { async = std::move(e); });
    f.workers.drain();
    CHECK(names(async) == std::vector<std::string> {"snare.wav"});

    CHECK(names(f.library.listNow("", SortOrder::AToZ)) == std::vector<std::string> {"Library", "Stick"});
    const auto file = f.library.resolve("$Ext:Stick/deep/er/KICK.aiff");
    REQUIRE(file);
    CHECK(fs::is_regular_file(*file));
    CHECK(f.library.aliasPathOf(*file) == "$Ext:Stick/deep/er/KICK.aiff");
    CHECK_FALSE(f.library.resolve("$Lib/Samples/../../x"));
    CHECK_FALSE(f.library.resolve("relative/x.wav"));
    CHECK_FALSE(f.library.aliasPathOf("/somewhere/else.wav"));
    const auto roots = f.library.roots();
    CHECK(roots.library == f.library.root());
    CHECK(roots.externals.at("Stick") == ext);
    CHECK(resolveSamplePath("$Ext:Stick/deep/er/KICK.aiff", roots) == file); // the pool resolves the same strings
}

TEST_CASE("lib.library: removable volumes come and go; read-only roots", "[library][tree]")
{
    Fixture f;
    const fs::path a = f.tmp.dir() / "usb0", b = f.tmp.dir() / "usb1";
    fs::create_directories(a), fs::create_directories(b);
    CHECK(f.library.setRemovable({{"$Ext:usb0", a, {}, true, true}, {"$Ext:usb1", b, "MY STICK", true, false}}));
    CHECK_FALSE(f.library.setRemovable({{"$Ext:usb0", a, {}, true, true}, {"$Ext:usb1", b, "MY STICK", true, false}}));
    CHECK(names(f.library.listNow("", SortOrder::AToZ)) == std::vector<std::string> {"Library", "usb0", "MY STICK"});
    CHECK(f.library.isReadOnly(a / "x.wav"));
    CHECK(f.library.isReadOnly(a));
    CHECK_FALSE(f.library.isReadOnly(b / "x.wav"));
    CHECK_FALSE(f.library.isReadOnly(f.tmp.dir() / "usb00" / "x.wav"));
    CHECK(f.library.setRemovable({{"$Ext:usb1", b, {}, true, false}})); // usb0 unplugged
    CHECK(f.library.findLocation("$Ext:usb0") == nullptr);
    REQUIRE(f.library.findLocation("$Lib") != nullptr); // fixed locations stay
    f.library.removeLocation("$Ext:usb1");
    CHECK(f.library.locations().size() == 1);
}

TEST_CASE("lib.library: natural order without case", "[library][tree]")
{
    CHECK(compareNatural("kick 2", "kick 10") < 0);
    CHECK(compareNatural("kick 10", "Kick 11") < 0);
    CHECK(compareNatural("a", "B") < 0);
    CHECK(compareNatural("a01", "a1") != 0); // equal by value, still a total order
    CHECK(compareNatural("x", "x") == 0);
    CHECK(compareNatural("x", "x1") < 0);
}
