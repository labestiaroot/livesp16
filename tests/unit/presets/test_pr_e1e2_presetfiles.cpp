// PR-E1E2 SoD QA (P1-2D): PresetFiles atomic write and rename recovery. Every case drives the compiled
// presets API and asserts on-disk effects; no source file is read as text.
#include "presets/PresetFiles.h"

#include <catch_amalgamated.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
fs::path scratch(const char* name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "preset-files" / ("pr-e1e2-" + std::string(name));
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

int tempCount(const fs::path& dir)
{
    int n = 0;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; ! ec && it != end; it.increment(ec))
    {
        const std::string leaf = it->path().filename().string();
        if (leaf.find(".tmp") != std::string::npos || leaf.find(".rename") != std::string::npos)
            ++n;
    }
    return n;
}

void writeText(const fs::path& p, const std::string& text)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
    out.flush();
    REQUIRE(out.good());
}
} // namespace

TEST_CASE("pr-e1e2 presets: atomic writes never leave .tmp files and survive replacement", "[pr-e1e2][presets]")
{
    const auto root = scratch("atomic");
    const presets::PresetFiles lib(root.string(), "effect", presets::PresetFiles::Folder::Plain);
    const std::string dir = lib.folderOf("delay");

    REQUIRE(lib.save("delay", "Echo", "fx-v1;effect=delay;time=375", false).value());
    REQUIRE(lib.save("delay", "Echo", "fx-v1;effect=delay;time=500", true).value()); // atomic replace
    CHECK(lib.read("delay", "echo").value() == "fx-v1;effect=delay;time=500");
    CHECK(tempCount(dir) == 0);

    // The direct primitive is atomic too: two overwrites, one final content, zero tmps.
    const std::string path = dir + "/direct.bin";
    const std::vector<std::byte> first{std::byte{'a'}, std::byte{'b'}};
    const std::vector<std::byte> second{std::byte{'c'}};
    REQUIRE(presets::writeAtomically(path, {first.data(), first.size()}));
    REQUIRE(presets::writeAtomically(path, {second.data(), second.size()}));
    CHECK(fs::file_size(path) == static_cast<std::uintmax_t>(1));
    CHECK(tempCount(dir) == 0);
}

TEST_CASE("pr-e1e2 presets: rename recovers a stale .rename tmp when the source is gone", "[pr-e1e2][presets]")
{
    const auto root = scratch("rename-gone");
    const presets::PresetFiles lib(root.string(), "effect", presets::PresetFiles::Folder::Plain);
    const std::string dir = lib.folderOf("delay");
    REQUIRE(lib.save("delay", "Alpha", "state-alpha", false).value());

    // Simulate a crash between the two renames: the source already moved to the unique tmp name.
    const std::string source = dir + "/p-Alpha.preset";
    const std::string stale = dir + "/p-Bravo.preset.rename-1-deadbeef";
    std::error_code ec;
    fs::rename(source, stale, ec);
    REQUIRE(! ec);
    REQUIRE_FALSE(fs::exists(source));

    // The next rename to the same target completes the interrupted one instead of failing.
    auto r = lib.rename("delay", "Alpha", "Bravo");
    REQUIRE(r.ok());
    CHECK(r.value());
    CHECK(lib.names("delay") == std::vector<std::string>{"Bravo"});
    CHECK(lib.read("delay", "bravo").value() == "state-alpha");
    CHECK(tempCount(dir) == 0);
}

TEST_CASE("pr-e1e2 presets: rename drops a stale .rename tmp when the source is still there",
          "[pr-e1e2][presets]")
{
    const auto root = scratch("rename-present");
    const presets::PresetFiles lib(root.string(), "effect", presets::PresetFiles::Folder::Plain);
    const std::string dir = lib.folderOf("delay");
    REQUIRE(lib.save("delay", "Alpha", "state-alpha", false).value());

    // A leftover tmp from an older interrupted rename to the same target: dropped, rename proceeds.
    writeText(dir + "/p-Charlie.preset.rename-9-deadbeef", "stale-bytes");
    auto r = lib.rename("delay", "Alpha", "Charlie");
    REQUIRE(r.ok());
    CHECK(r.value());
    CHECK(lib.names("delay") == std::vector<std::string>{"Charlie"});
    CHECK(lib.read("delay", "charlie").value() == "state-alpha");
    CHECK(tempCount(dir) == 0);

    // A plain successful rename leaves no .rename temps either, including a case-only rename.
    REQUIRE(lib.rename("delay", "Charlie", "CHARLIE").value());
    CHECK(lib.names("delay") == std::vector<std::string>{"CHARLIE"});
    CHECK(tempCount(dir) == 0);
}
