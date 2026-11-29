// Stock packages (manual A p.74 SAVE AS PACKAGE; PROJECT › EXPORT SCENE / IMPORT SCENE): the zip container, the
// package layout (project tree stored first, uid.spid for a scene, samples deflate 1, sidecars deflate 5), the URL
// rewrite to the temporary area and back to Samples/[Imported]/<name>/, and the folder rule of a second import.
#include "InteropFixtures.h"

#include "model/Project.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/interop/sp16/StockZip.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <map>

using namespace services::interop::sp16;
namespace fs = std::filesystem;

namespace
{
std::vector<std::byte> bytes(std::string_view s)
{
    const auto b = std::as_bytes(std::span(s.data(), s.size()));
    return {b.begin(), b.end()};
}

std::vector<std::byte> noise(std::size_t n, unsigned seed)
{
    std::vector<std::byte> out(n);
    for (auto& b : out)
    {
        seed = seed * 1103515245u + 12345u;
        b = static_cast<std::byte>(seed >> 24);
    }
    return out;
}

// A fresh stock tree (the exporter's 1.6x schema) whose scene `s`, track `t` plays `url`.
Node tree(const std::map<std::pair<int, int>, std::string>& urls)
{
    model::Project p;
    auto ex = exportTree(p, nullptr);
    REQUIRE(ex);
    Node root = std::move(ex.value().tree);
    for (const auto& [at, url] : urls)
    {
        int sPos = 0;
        for (auto& sc : root.children)
        {
            const auto [sb, ss] = splitSuffix(sc.type);
            if (sb != "SceneData")
                continue;
            if ((ss ? *ss : sPos++) != at.first)
                continue;
            int tPos = 0;
            for (auto& tr : sc.children)
            {
                const auto [tb, ts] = splitSuffix(tr.type);
                if (tb != "TrackData" || (ts ? *ts : tPos++) != at.second)
                    continue;
                for (auto& c : tr.children)
                    if (c.type == "PlaybackData")
                    {
                        bool set = false;
                        for (auto& [name, v] : c.props)
                            if (name == "audioSourceUrl")
                            {
                                v = Var::ofString(url);
                                set = true;
                            }
                        if (! set)
                            c.props.emplace_back("audioSourceUrl", Var::ofString(url));
                    }
            }
        }
    }
    return root;
}

std::vector<std::string> urlsIn(const Node& n)
{
    std::vector<std::string> out;
    if (const auto* v = n.prop("audioSourceUrl"); v != nullptr && ! v->s.empty())
        out.push_back(v->s);
    for (const auto& c : n.children)
        for (auto& u : urlsIn(c))
            out.push_back(std::move(u));
    return out;
}

} // namespace

TEST_CASE("package zip: stored and deflated entries round trip, damage and unsafe names are refused")
{
    const std::vector<ZipEntry> in {{"a.prj", bytes("vltrgzip-ish"), 0},
                                    {"kick.wav", noise(70000, 1), 1},
                                    {"kick.wav.dat", bytes(std::string(300, 'x')), 5},
                                    {"empty.wav", {}, 1}};
    auto z = writeZip(in);
    REQUIRE(z);
    auto out = readZip(z.value(), 1 << 20);
    INFO((out.ok() ? std::string() : out.error().message + " / " + out.error().detail));
    REQUIRE(out);
    REQUIRE(out.value().size() == in.size());
    for (std::size_t k = 0; k < in.size(); ++k)
    {
        CHECK(out.value()[k].name == in[k].name);
        CHECK(out.value()[k].data == in[k].data);
        CHECK(out.value()[k].level == (in[k].level == 0 ? 0 : 8));
    }
    CHECK(z.value().size() < 70000 + 2000); // the noise does not compress; the 300 x's do

    auto damaged = z.value();
    damaged[200] ^= std::byte {0x55}; // inside kick.wav's deflate stream
    CHECK_FALSE(readZip(damaged, 1 << 20));
    CHECK_FALSE(readZip(std::span(z.value()).first(z.value().size() - 3), 1 << 20));
    CHECK_FALSE(readZip(z.value(), 1000)); // an entry above the limit

    for (const char* bad : {"../x.wav", "a/b.wav", "c:\\x", "..", ""})
    {
        CHECK_FALSE(isPlainEntryName(bad));
        CHECK_FALSE(writeZip(std::vector<ZipEntry> {{bad, {}, 0}}));
    }
    CHECK(crc32(bytes("123456789")) == 0xCBF43926u); // the CRC-32 check value
}

TEST_CASE("package: SAVE AS PACKAGE collects every sample once and points the tree at the temporary area")
{
    const Node project = tree({{{0, 0}, "$Int0/%Smp/Kicks/kick.wav"},
                               {{0, 1}, "$Int0/%Smp/Kicks/kick.wav"},  // the same sample again
                               {{1, 0}, "$Ext0/%Smp/Other/kick.wav"},  // another file with the same name
                               {{2, 3}, "$Int0/%Smp/gone.wav"}});       // missing
    std::map<std::string, PackSample> disk {
        {"$Int0/%Smp/Kicks/kick.wav", {noise(1000, 2), bytes("dat-1")}},
        {"$Ext0/%Smp/Other/kick.wav", {noise(1200, 3), std::nullopt}}};
    int located = 0;
    MigrationReport report;
    auto p = packTree(project, "My Song",
                      [&](const std::string& url) -> std::optional<PackSample> {
                          ++located;
                          auto it = disk.find(url);
                          return it == disk.end() ? std::nullopt : std::optional(it->second);
                      },
                      -1, &report);
    REQUIRE(p);
    CHECK(located == 3);
    CHECK(p.value().projectEntry == "My Song.prj");
    CHECK_FALSE(p.value().scenePack);
    REQUIRE(p.value().files.size() == 3);
    CHECK(p.value().files[0].name == "kick.wav");
    CHECK(p.value().files[0].level == kSampleLevel);
    CHECK(p.value().files[1].name == "kick.wav.dat");
    CHECK(p.value().files[1].level == kSidecarLevel);
    CHECK(p.value().files[2].name == "kick (1).wav");
    const auto urls = urlsIn(p.value().project);
    CHECK(urls == std::vector<std::string> {"$Int0/%Tmp/kick.wav", "$Int0/%Tmp/kick.wav", "$Int0/%Tmp/kick (1).wav"});
    REQUIRE(report.items().size() == 1);
    CHECK(report.items()[0].path == "Package › $Int0/%Smp/gone.wav");

    // The file: the tree first and stored, then the samples in order.
    auto file = writePackage(p.value());
    REQUIRE(file);
    auto zip = readZip(file.value(), 1 << 20);
    REQUIRE(zip);
    REQUIRE(zip.value().size() == 4);
    CHECK(zip.value()[0].name == "My Song.prj");
    CHECK(zip.value()[0].level == 0);
    CHECK(hasContainerMagic(zip.value()[0].data));
    CHECK(zip.value()[1].name == "kick.wav");
    CHECK(zip.value()[1].level == 8);
    auto back = readPackage(file.value());
    REQUIRE(back);
    CHECK(back.value().project == p.value().project);
    CHECK(back.value().files.size() == 3);
}

TEST_CASE("package: EXPORT SCENE keeps the scene alone and lists its tracks' sources in uid.spid")
{
    const Node project = tree({{{4, 2}, "$Int0/%Smp/snare.wav"}, {{0, 0}, "$Int0/%Smp/other.wav"}});
    auto p = packTree(project, "Scene 5",
                      [](const std::string& url) -> std::optional<PackSample> {
                          return PackSample {noise(url.size() * 10, 4), bytes("sidecar")};
                      },
                      4);
    REQUIRE(p);
    int scenes = 0;
    for (const auto& c : p.value().project.children)
        scenes += splitSuffix(c.type).first == "SceneData" ? 1 : 0;
    CHECK(scenes == 1);
    CHECK(urlsIn(p.value().project) == std::vector<std::string> {"$Int0/%Tmp/snare.wav"});
    REQUIRE(p.value().scenePack);
    const auto& id = *p.value().scenePack;
    CHECK(id.type == "ScenePackId");
    REQUIRE(id.children.size() == 16);
    CHECK(id.children[2].type == "SourceId2");
    CHECK(id.children[2].prop("url")->s == "$Int0/%Smp/snare.wav");
    CHECK(id.children[2].prop("size")->i == 200);
    CHECK(id.children[2].prop("adjunctSize")->i == 7);
    CHECK(id.children[0].prop("url")->s.empty());
    CHECK(id.children[0].prop("size")->i == 0);

    auto file = writePackage(p.value());
    REQUIRE(file);
    auto zip = readZip(file.value(), 1 << 20);
    REQUIRE(zip);
    CHECK(zip.value()[1].name == "uid.spid");
    CHECK(zip.value()[1].level == 0);
    CHECK_FALSE(packTree(project, "x", {}, 40)); // no such scene
}

TEST_CASE("package: opening a .tpkg puts its samples in Samples/[Imported]/<name>/ and imports the project")
{
    const fs::path disk = interop_test::runDir() / "pkg-open";
    fs::create_directories(disk / "Projects");
    const Node project = tree({{{0, 0}, "$Int0/%Smp/kick.wav"}, {{0, 1}, "$Int0/%Smp/hat.wav"}});
    auto p = packTree(project, "Song", [](const std::string& url) -> std::optional<PackSample> {
        return PackSample {noise(4000, static_cast<unsigned>(url.size())), std::nullopt};
    });
    REQUIRE(p);
    auto file = writePackage(p.value());
    REQUIRE(file);
    const auto tpkg = disk / "Projects" / "Song.tpkg";
    REQUIRE(base::os::writeFileSynced(tpkg.string(), file.value()));

    auto opened = openPackageFile(tpkg, disk, disk / "bundle");
    REQUIRE(opened);
    const auto folder = disk / "Samples" / "[Imported]" / "Song";
    CHECK(fs::is_regular_file(folder / "kick.wav"));
    CHECK(fs::is_regular_file(folder / "hat.wav"));
    const auto& prj = *opened.value().project;
    const auto* kick = prj.sample(prj.scenes[0].tracks[0].playback.sample);
    REQUIRE(kick != nullptr);
    CHECK(fs::equivalent(fs::path(kick->path), folder / "kick.wav"));
    CHECK(kick->id == "sp16:$Int0/%Smp/[Imported]/Song/kick.wav");
    CHECK(prj.origin.file == "Song.tpkg");

    // The same package again: the folder holds the same files, so it is reused.
    REQUIRE(openPackageFile(tpkg, disk, disk / "bundle2"));
    CHECK_FALSE(fs::exists(disk / "Samples" / "[Imported]" / "Song (1)"));
    // Another package of that name: a new folder.
    auto other = packTree(project, "Song", [](const std::string&) -> std::optional<PackSample> {
        return PackSample {noise(10, 9), std::nullopt};
    });
    REQUIRE(other);
    REQUIRE(base::os::writeFileSynced(tpkg.string(), writePackage(other.value()).value()));
    REQUIRE(openPackageFile(tpkg, disk, disk / "bundle3"));
    CHECK(fs::is_regular_file(disk / "Samples" / "[Imported]" / "Song (1)" / "kick.wav"));
}

TEST_CASE("package: IMPORT SCENE names the scene after its folder and reuses a folder with the same uid.spid")
{
    const fs::path disk = interop_test::runDir() / "pkg-scene";
    fs::create_directories(disk / "Scenes");
    const Node project = tree({{{3, 5}, "$Int0/%Smp/loop.wav"}});
    auto p = packTree(project, "Breaks", [](const std::string&) -> std::optional<PackSample> {
        return PackSample {noise(3000, 5), bytes("adjunct")};
    }, 3);
    REQUIRE(p);
    const auto scn = disk / "Scenes" / "Breaks.scn";
    REQUIRE(base::os::writeFileSynced(scn.string(), writePackage(p.value()).value()));

    auto im = importScenePackageFile(scn, disk);
    REQUIRE(im);
    CHECK(im.value().folder == "Breaks");
    const auto& prj = *im.value().project;
    CHECK(prj.scenes[0].name == "Breaks");
    const auto* loop = prj.sample(prj.scenes[0].tracks[5].playback.sample);
    REQUIRE(loop != nullptr);
    CHECK(fs::is_regular_file(fs::path(loop->path)));
    CHECK(fs::is_regular_file(disk / "Samples" / "[Imported]" / "Breaks" / "uid.spid"));
    CHECK(fs::is_regular_file(disk / "Samples" / "[Imported]" / "Breaks" / "loop.wav.dat"));

    REQUIRE(importScenePackageFile(scn, disk)); // the same pack: the folder is reused
    CHECK_FALSE(fs::exists(disk / "Samples" / "[Imported]" / "Breaks (1)"));
    auto other = packTree(project, "Breaks", [](const std::string&) -> std::optional<PackSample> {
        return PackSample {noise(10, 6), std::nullopt};
    }, 3);
    REQUIRE(other);
    REQUIRE(base::os::writeFileSynced(scn.string(), writePackage(other.value()).value()));
    auto second = importScenePackageFile(scn, disk);
    REQUIRE(second);
    CHECK(second.value().folder == "Breaks (1)");
    CHECK(second.value().project->scenes[0].name == "Breaks (1)");
}

TEST_CASE("package: a zip without a project is refused, a damaged tree too")
{
    auto z = writeZip(std::vector<ZipEntry> {{"kick.wav", noise(100, 1), 1}});
    REQUIRE(z);
    CHECK_FALSE(readPackage(z.value()));
    auto bad = writeZip(std::vector<ZipEntry> {{"x.prj", bytes("not a tree"), 0}});
    REQUIRE(bad);
    CHECK_FALSE(readPackage(bad.value()));
}

TEST_CASE("package zip: another zip tool reads our packages, and we read its zips (streamed ones too)")
{
    if (! interop_test::havePython())
        SKIP("python3 not available");
    const fs::path dir = interop_test::runDir() / "zip-tools";
    fs::create_directories(dir);
    const std::vector<ZipEntry> in {{"Song.prj", bytes("tree"), 0}, {"kick.wav", noise(5000, 7), 1},
                                    {"kick.wav.dat", bytes(std::string(500, 'd')), 5}};
    auto z = writeZip(in);
    REQUIRE(z);
    REQUIRE(base::os::writeFileSynced((dir / "ours.zip").string(), z.value()));
    // Python's zipfile checks every CRC and lists the names; then it writes a zip of its own and a streamed one
    // (to a pipe-like file without seek: sizes in data descriptors after the data).
    const char* script = R"PY(
import io, sys, zipfile
d = sys.argv[1]
with zipfile.ZipFile(d + "/ours.zip") as z:
    assert z.testzip() is None
    assert [i.filename for i in z.infolist()] == ["Song.prj", "kick.wav", "kick.wav.dat"]
    assert [i.compress_type for i in z.infolist()] == [0, 8, 8]
    assert z.read("kick.wav.dat") == b"d" * 500
with zipfile.ZipFile(d + "/theirs.zip", "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("a.prj", b"x" * 1000)
    z.writestr(zipfile.ZipInfo("b.wav"), b"y" * 3, compress_type=zipfile.ZIP_STORED)
class Pipe(io.RawIOBase):
    def __init__(self, f): self.f = f
    def writable(self): return True
    def write(self, b): return self.f.write(b)
with open(d + "/streamed.zip", "wb") as f:
    with zipfile.ZipFile(Pipe(f), "w", zipfile.ZIP_DEFLATED) as z:
        with z.open("c.wav", "w") as e:
            e.write(b"z" * 2000)
)PY";
    std::string out;
    const bool ok = interop_test::runTool(interop_test::python(), {"-c", script, dir.string()}, &out);
    INFO(out);
    REQUIRE(ok);
    auto theirs = readZip(base::os::readFile((dir / "theirs.zip").string()).value(), 1 << 20);
    REQUIRE(theirs);
    REQUIRE(theirs.value().size() == 2);
    CHECK(theirs.value()[0].data == bytes(std::string(1000, 'x')));
    CHECK(theirs.value()[1].data == bytes("yyy"));
    auto streamed = readZip(base::os::readFile((dir / "streamed.zip").string()).value(), 1 << 20);
    INFO((streamed.ok() ? std::string() : streamed.error().message + " / " + streamed.error().detail));
    REQUIRE(streamed);
    REQUIRE(streamed.value().size() == 1);
    CHECK(streamed.value()[0].data == bytes(std::string(2000, 'z')));
}
