// app/SampleVolumes: the platform's volumes as BROWSE's INTERNAL / USB sample locations (as the stock firmware).
#include "app/SampleVolumes.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <string>

#include <unistd.h>

namespace fs = std::filesystem;

namespace
{
struct TempDir
{
    fs::path path;
    TempDir() : path(fs::temp_directory_path() / ("sp16-volumes-" + std::to_string(::getpid())))
    {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir() { fs::remove_all(path); }
};

hal::Volume volume(std::string id, std::string label, const fs::path& mount, bool removable)
{
    hal::Volume v;
    v.id = std::move(id);
    v.label = std::move(label);
    v.mountPoint = mount.string();
    v.removable = removable;
    return v;
}
} // namespace

TEST_CASE("sample volumes: the internal disk's and sticks' stock Samples folders", "[app][library]")
{
    TempDir t;
    const auto emmc = t.path / "emmc", stick = t.path / "sda1", old = t.path / "sdb1", bare = t.path / "sdc1";
    fs::create_directories(emmc / "PIONEER DJ SAMPLER" / "Samples");
    fs::create_directories(stick / "PIONEER DJ SAMPLER" / "Samples");
    fs::create_directories(old / "TORAIZ" / "Samples");
    fs::create_directories(bare / "loops");
    const auto data = t.path / "data";
    fs::create_directories(data);

    std::vector<hal::Volume> vols {volume("data", "DATA", data, false), volume("internal", "INTERNAL", emmc, false),
                                   volume("media:sda1", "sda1", stick, true)};
    auto l = app::sampleLocations(vols, data);
    REQUIRE(l.size() == 2); // the data volume is $Lib
    CHECK(l[0].alias == "$Ext:INTERNAL");
    CHECK(l[0].root == emmc / "PIONEER DJ SAMPLER" / "Samples");
    CHECK(l[0].name == "Samples");
    CHECK(l[0].readOnly);
    CHECK(l[1].alias == "$Ext:sda1");
    CHECK(l[1].root == stick / "PIONEER DJ SAMPLER" / "Samples");
    CHECK(l[1].name == "Samples");
    CHECK(l[1].readOnly);

    // Two sticks with sampler folders are told apart; one without is shown whole, by its label.
    vols.push_back(volume("media:sdb1", "sdb1", old, true));
    vols.push_back(volume("media:sdc1", "MYSTICK", bare, true));
    l = app::sampleLocations(vols, data);
    REQUIRE(l.size() == 4);
    CHECK(l[1].name == "Samples (sda1)");
    CHECK(l[2].root == old / "TORAIZ" / "Samples");
    CHECK(l[2].name == "Samples (sdb1)");
    CHECK(l[3].alias == "$Ext:MYSTICK");
    CHECK(l[3].root == bare);
    CHECK(l[3].name == "MYSTICK");
}

TEST_CASE("sample volumes: no stock folder, the data folder on a stick, one label twice", "[app][library]")
{
    TempDir t;
    const auto emmc = t.path / "emmc", a = t.path / "a", b = t.path / "b";
    fs::create_directories(emmc);
    fs::create_directories(a / "freesp16-data");
    fs::create_directories(b);
    std::vector<hal::Volume> vols {volume("internal", "INTERNAL", emmc, false), volume("media:a", "USB", a, true),
                                   volume("media:b", "USB", b, true), volume("other", "X", t.path, false)};
    // The internal disk without the stock folder: the disk itself. Stick a holds the data folder: it is $Lib.
    auto l = app::sampleLocations(vols, a / "freesp16-data");
    REQUIRE(l.size() == 2);
    CHECK(l[0].root == emmc);
    CHECK(l[1].alias == "$Ext:USB");
    CHECK(l[1].root == b);
    // Both sticks: the second "USB" gets an alias of its own.
    l = app::sampleLocations(vols, t.path / "elsewhere");
    REQUIRE(l.size() == 3);
    CHECK(l[1].alias == "$Ext:USB");
    CHECK(l[2].alias != "$Ext:USB");
    CHECK(l[2].alias.starts_with("$Ext:"));
}
