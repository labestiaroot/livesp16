#include "presets/PresetFiles.h"

#include <catch_amalgamated.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "presets" / ("pr-c2-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void writeText(const fs::path& p, const std::string& text)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    REQUIRE(out.good());
    out << text;
    REQUIRE(out.good());
}

std::string readText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    REQUIRE(in.good());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
} // namespace

TEST_CASE("PresetFiles: stale rename recovery picks newest tmp by mtime (DD-P1-10)", "[presets][pr_c2]")
{
    const auto root = scratch("rename-recovery");
    presets::PresetFiles pf(root.string(), "effect", presets::PresetFiles::Folder::Plain);
    const std::string family = "myfx";
    const auto dir = fs::path(pf.folderOf(family));
    fs::create_directories(dir);

    const auto target = fs::path(pf.pathOf(family, "Tone"));
    const std::string wanted = target.filename().string();
    const auto older = dir / (wanted + ".rename-100-1");
    const auto newer = dir / (wanted + ".rename-200-2");

    writeText(older, "OLD");
    writeText(newer, "NEW");

    const auto now = fs::file_time_type::clock::now();
    fs::last_write_time(older, now - std::chrono::minutes(2));
    fs::last_write_time(newer, now - std::chrono::minutes(1));

    const auto r = pf.rename(family, "MissingSource", "Tone");
    REQUIRE(r.ok());
    CHECK(r.value() == true);
    CHECK(fs::exists(target));
    CHECK(readText(target) == "NEW");
    CHECK_FALSE(fs::exists(older));
    CHECK_FALSE(fs::exists(newer));
}
