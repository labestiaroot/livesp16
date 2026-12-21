// PR-COV-1 QA (Partition 4 — presets): PresetFiles::rename orphan/tag/case/collision edge cases and JSON Reader
// unicode/surrogate/NUL/depth guards. Every test creates its own unique temp dir with RAII cleanup.
#include "base/Sha256.h"
#include "base/os/Process.h"
#include "presets/PresetFiles.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace
{
class UniqueTempDir
{
public:
    explicit UniqueTempDir(std::string_view tag)
    {
        static std::atomic<std::uint64_t> seq{0};
        const std::uint64_t id = seq.fetch_add(1, std::memory_order_relaxed);
        const std::string leaf =
            std::string(tag) + "-" + std::to_string(base::os::processId()) + "-" + std::to_string(id);
        path_ = fs::path(APP_ARTIFACT_DIR) / "cov1-presets" / leaf;
        std::error_code ec;
        fs::remove_all(path_, ec);
        REQUIRE(fs::create_directories(path_, ec));
        REQUIRE(! ec);
    }

    ~UniqueTempDir()
    {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }

    UniqueTempDir(const UniqueTempDir&) = delete;
    UniqueTempDir& operator=(const UniqueTempDir&) = delete;
    UniqueTempDir(UniqueTempDir&&) = delete;
    UniqueTempDir& operator=(UniqueTempDir&&) = delete;

    const fs::path& path() const noexcept { return path_; }

private:
    fs::path path_;
};

void writeText(const fs::path& p, std::string_view text)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    REQUIRE(out.good());
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    REQUIRE(out.good());
}

std::string readText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    REQUIRE(in.good());
    std::ostringstream oss;
    oss << in.rdbuf();
    return oss.str();
}

std::string fileSha256(const fs::path& p)
{
    const std::string bytes = readText(p);
    const auto* ptr = reinterpret_cast<const std::byte*>(bytes.data());
    return base::Sha256::contentId({ptr, bytes.size()});
}

std::string renameSourceTag(std::string_view from)
{
    std::string folded;
    folded.reserve(from.size());
    for (const char c : from)
        folded.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c);
    const auto* ptr = reinterpret_cast<const std::byte*>(folded.data());
    return base::Sha256::hex(base::Sha256::of({ptr, folded.size()})).substr(0, 16);
}

int tempFileCount(const fs::path& dir)
{
    int count = 0;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; ! ec && it != end; it.increment(ec))
    {
        const std::string leaf = it->path().filename().string();
        if (leaf.find(".tmp") != std::string::npos || leaf.find(".rename") != std::string::npos)
            ++count;
    }
    return count;
}

std::string nestedObjects(int depth)
{
    std::string out;
    for (int i = 0; i < depth; ++i)
        out += "{\"a\":";
    out += "1";
    for (int i = 0; i < depth; ++i)
        out += "}";
    return out;
}

std::string nestedArrays(int depth)
{
    std::string out(static_cast<std::size_t>(depth), '[');
    out += "1";
    out.append(static_cast<std::size_t>(depth), ']');
    return out;
}
} // namespace

TEST_CASE("cov1.presets.rename: orphan .rename-* never overwrites existing target when from is absent",
          "[cov1][presets]")
{
    UniqueTempDir tmp("orphan-target-exists");
    const presets::PresetFiles lib(tmp.path().string(), "effect", presets::PresetFiles::Folder::Plain);
    const fs::path dir(lib.folderOf("delay"));

    REQUIRE(lib.save("delay", "Target", "state-target", false).value());
    const fs::path targetPath(lib.pathOf("delay", "Target"));
    const std::string targetHash = fileSha256(targetPath);

    writeText(dir / "p-Target.preset.rename-100-abc", lib.encode("delay", "orphan-untagged"));
    writeText(dir / ("p-Target.preset.rename-101-def.from-" + renameSourceTag("Missing")),
              lib.encode("delay", "orphan-matching-tag"));

    const auto r = lib.rename("delay", "Missing", "Target");
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().message == "The preset is missing");
    CHECK(fileSha256(targetPath) == targetHash);
    CHECK(lib.read("delay", "Target").value() == "state-target");
    CHECK(tempFileCount(dir) == 0);
}

TEST_CASE("cov1.presets.rename: orphan .rename-* with mismatched .from tag is not promoted when from is absent",
          "[cov1][presets]")
{
    UniqueTempDir tmp("orphan-wrong-tag");
    const presets::PresetFiles lib(tmp.path().string(), "effect", presets::PresetFiles::Folder::Plain);
    const fs::path dir(lib.folderOf("delay"));
    std::error_code ec;
    REQUIRE(fs::create_directories(dir, ec));
    REQUIRE(! ec);

    const fs::path orphan = dir / ("p-Target.preset.rename-200-1.from-" + renameSourceTag("OtherSource"));
    writeText(orphan, lib.encode("delay", "other-source-state"));
    const std::string orphanHash = fileSha256(orphan);

    const auto r = lib.rename("delay", "Alpha", "Target");
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().message == "The preset is missing");
    CHECK_FALSE(fs::exists(dir / "p-Target.preset"));
    REQUIRE(fs::exists(orphan));
    CHECK(fileSha256(orphan) == orphanHash);
}

TEST_CASE("cov1.presets.rename: matching .from tag recovers when absent and drops stale tmp when source exists",
          "[cov1][presets]")
{
    UniqueTempDir tmp("orphan-match-tag");
    const presets::PresetFiles lib(tmp.path().string(), "effect", presets::PresetFiles::Folder::Plain);
    const fs::path dir(lib.folderOf("delay"));
    std::error_code ec;
    REQUIRE(fs::create_directories(dir, ec));
    REQUIRE(! ec);

    // Matching tag (case-insensitive source name) promotes when both source and target are absent.
    const fs::path matching = dir / ("p-Target.preset.rename-300-1.from-" + renameSourceTag("alpha"));
    writeText(matching, lib.encode("delay", "recovered-state"));
    const auto recovered = lib.rename("delay", "ALPHA", "Target");
    REQUIRE(recovered.ok());
    CHECK(recovered.value());
    CHECK(lib.read("delay", "Target").value() == "recovered-state");
    CHECK(tempFileCount(dir) == 0);

    // When source is still present, a matching stale tmp is discarded and the live source is renamed.
    REQUIRE(lib.save("delay", "Live", "live-state", false).value());
    writeText(dir / ("p-Final.preset.rename-301-1.from-" + renameSourceTag("live")),
              lib.encode("delay", "stale-state"));
    const auto moved = lib.rename("delay", "Live", "Final");
    REQUIRE(moved.ok());
    CHECK(moved.value());
    CHECK(lib.read("delay", "Final").value() == "live-state");
    CHECK(tempFileCount(dir) == 0);
}

TEST_CASE("cov1.presets.rename: case-only rename, identical name no-op, case-insensitive collision and invalid names",
          "[cov1][presets]")
{
    UniqueTempDir tmp("case-collision");
    const presets::PresetFiles lib(tmp.path().string(), "effect", presets::PresetFiles::Folder::Plain);
    const fs::path dir(lib.folderOf("delay"));

    REQUIRE(lib.save("delay", "Alpha", "state-alpha", false).value());
    REQUIRE(lib.save("delay", "Bravo", "state-bravo", false).value());
    const std::string alphaHash = fileSha256(dir / "p-Alpha.preset");
    const std::string bravoHash = fileSha256(dir / "p-Bravo.preset");

    // Case-insensitive collision leaves both files untouched and returns false.
    const auto colLower = lib.rename("delay", "Alpha", "bravo");
    REQUIRE(colLower.ok());
    CHECK_FALSE(colLower.value());
    const auto colUpper = lib.rename("delay", "Alpha", "BRAVO");
    REQUIRE(colUpper.ok());
    CHECK_FALSE(colUpper.value());
    CHECK(fileSha256(dir / "p-Alpha.preset") == alphaHash);
    CHECK(fileSha256(dir / "p-Bravo.preset") == bravoHash);
    CHECK(tempFileCount(dir) == 0);

    // Invalid from / to names and empty root are rejected without touching existing files.
    CHECK_FALSE(lib.rename("delay", "bad/name", "Gamma").ok());
    CHECK_FALSE(lib.rename("delay", "", "Gamma").ok());
    CHECK_FALSE(lib.rename("delay", "Alpha", "bad/name").ok());
    const presets::PresetFiles unrooted("", "effect", presets::PresetFiles::Folder::Plain);
    CHECK_FALSE(unrooted.rename("delay", "Alpha", "Gamma").ok());
    CHECK(fileSha256(dir / "p-Alpha.preset") == alphaHash);
    CHECK(tempFileCount(dir) == 0);

    // Exact same name is a no-op returning true.
    const auto same = lib.rename("delay", "Alpha", "Alpha");
    REQUIRE(same.ok());
    CHECK(same.value());
    CHECK(fileSha256(dir / "p-Alpha.preset") == alphaHash);
    CHECK(tempFileCount(dir) == 0);

    // Case-only rename updates filename casing while keeping payload intact.
    const auto down = lib.rename("delay", "Alpha", "alpha");
    REQUIRE(down.ok());
    CHECK(down.value());
    CHECK(lib.names("delay") == std::vector<std::string>{"alpha", "Bravo"});
    CHECK(lib.read("delay", "ALPHA").value() == "state-alpha");
    CHECK(tempFileCount(dir) == 0);

    const auto up = lib.rename("delay", "alpha", "ALPHA");
    REQUIRE(up.ok());
    CHECK(up.value());
    CHECK(lib.names("delay") == std::vector<std::string>{"ALPHA", "Bravo"});
    CHECK(tempFileCount(dir) == 0);
}

TEST_CASE("cov1.presets.reader: valid \\uXXXX and surrogate pairs decode to UTF-8; invalid forms fail",
          "[cov1][presets]")
{
    const presets::PresetFiles lib("", "effect", presets::PresetFiles::Folder::Plain);

    // Valid escapes: ASCII, 2-byte BMP, 3-byte BMP, 4-byte surrogate pairs (including bounds), and control escapes.
    CHECK(lib.decode(R"({"version":1,"effect":"delay","state":"\u0041\u00e9\u00E9\u2603"})", "delay").value() ==
          "A\xC3\xA9\xC3\xA9\xE2\x98\x83");
    CHECK(lib.decode(R"({"version":1,"effect":"delay","state":"\uD83D\uDE00"})", "delay").value() ==
          "\xF0\x9F\x98\x80");
    CHECK(lib.decode(R"({"version":1,"effect":"delay","state":"\uD800\uDC00\uDBFF\uDFFF"})", "delay").value() ==
          "\xF0\x90\x80\x80\xF4\x8F\xBF\xBF");
    CHECK(lib.decode(R"({"version":1,"effect":"delay","\u0073tate":"\a\b\f\n\r\t\"\\\/\'"})", "delay").value() ==
          "\a\b\f\n\r\t\"\\/'");
    CHECK(lib.decode(R"({"version":1,"effect":"delay","state":"first","state":"second"})", "delay").value() ==
          "second");
    CHECK(lib.decode(R"({"version":1,"effect":"delay","extra":[true,false,null,-1.5e+2,{},[]],"state":"ok"})", "delay")
              .value() == "ok");

    // Invalid escapes, lone/unpaired/bad surrogate pairs, \u0000 and raw NUL bytes.
    const std::vector<std::string_view> badInputs{
        R"({"version":1,"effect":"delay","state":"\uDC00"})",
        R"({"version":1,"effect":"delay","state":"\uDFFF"})",
        R"({"version":1,"effect":"delay","state":"\uD800"})",
        R"({"version":1,"effect":"delay","state":"\uDBFF"})",
        R"({"version":1,"effect":"delay","state":"\uD800x"})",
        R"({"version":1,"effect":"delay","state":"\uD800\n"})",
        R"({"version":1,"effect":"delay","state":"\uD800\u0041"})",
        R"({"version":1,"effect":"delay","state":"\uD800\uD800"})",
        R"({"version":1,"effect":"delay","state":"\uD800\uDBFF"})",
        R"({"version":1,"effect":"delay","state":"\uD800\uE000"})",
        R"({"version":1,"effect":"delay","state":"\uD800\u12"})",
        R"({"version":1,"effect":"delay","state":"\u0000"})",
        R"({"version":1,"effect":"delay\u0000","state":"ok"})",
        R"({"version":1,"effect":"delay","st\u0000ate":"ok"})",
        R"({"version":1,"effect":"delay","state":"\u"})",
        R"({"version":1,"effect":"delay","state":"\u12"})",
        R"({"version":1,"effect":"delay","state":"\u123"})",
        R"({"version":1,"effect":"delay","state":"\u123g"})",
        R"({"version":1,"effect":"delay","state":"\u123/"})",
        R"({"version":1,"effect":"delay","state":"\)",
        R"({"version":1,"effect":"delay","state":"unterminated)",
        R"({"version":1,"effect":"delay","state":"ok"} trailing)",
        R"({"version":-1,"effect":"delay","state":"ok"})",
        R"({"version":1.0,"effect":"delay","state":"ok"})",
        R"({"version":1e0,"effect":"delay","state":"ok"})",
        R"({"version":0,"effect":"delay","state":"ok"})",
        R"({"version":"1","effect":"delay","state":"ok"})",
        R"({"version":true,"effect":"delay","state":"ok"})",
        R"({"version":-,"effect":"delay","state":"ok"})",
        R"({"version":1,"effect":"delay","extra":tru,"state":"ok"})",
    };
    for (const std::string_view input : badInputs)
        CHECK_FALSE(lib.decode(input, "delay").ok());

    std::string rawNul = R"({"version":1,"effect":"delay","state":"a)";
    rawNul.push_back('\0');
    rawNul += R"(b"})";
    CHECK_FALSE(lib.decode(rawNul, "delay").ok());
}

TEST_CASE("cov1.presets.reader: nesting depth 32 is accepted and depth > 32 is refused", "[cov1][presets]")
{
    const presets::PresetFiles lib("", "effect", presets::PresetFiles::Folder::Plain);

    const std::string obj32 = R"({"version":1,"effect":"delay","extra":)" + nestedObjects(32) + R"(,"state":"ok"})";
    const std::string obj33 = R"({"version":1,"effect":"delay","extra":)" + nestedObjects(33) + R"(,"state":"ok"})";
    const auto rObj32 = lib.decode(obj32, "delay");
    REQUIRE(rObj32.ok());
    CHECK(rObj32.value() == "ok");
    CHECK_FALSE(lib.decode(obj33, "delay").ok());

    const std::string arr32 = R"({"version":1,"effect":"delay","extra":)" + nestedArrays(32) + R"(,"state":"ok"})";
    const std::string arr33 = R"({"version":1,"effect":"delay","extra":)" + nestedArrays(33) + R"(,"state":"ok"})";
    const auto rArr32 = lib.decode(arr32, "delay");
    REQUIRE(rArr32.ok());
    CHECK(rArr32.value() == "ok");
    CHECK_FALSE(lib.decode(arr33, "delay").ok());
}
