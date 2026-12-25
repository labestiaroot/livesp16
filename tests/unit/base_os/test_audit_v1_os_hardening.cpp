// Wave 2B Regression Suite 2 (base_os): P1-14 & P2-01 OS file hardening —
// makePrivateTempDir (0700), copyRegularFileAtomically (symlink/non-regular rejection + atomic step order),
// readFile (exact maxBytes cap without overshoot, O_NOFOLLOW symlink & non-regular rejection), and
// copyFileExclusiveCapped / writeFileAtomicallyExclusive safety invariants.
#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <sys/stat.h>

namespace
{
namespace fs = std::filesystem;

struct ScopedTempRoot
{
    fs::path path;
    ScopedTempRoot()
    {
        static std::atomic<unsigned> seq{0};
        const unsigned n = seq.fetch_add(1u);
        path = fs::path(base::os::tempDirectory()) /
               ("audit-v1-os-" + std::to_string(base::os::processId()) + "-" + std::to_string(n));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~ScopedTempRoot()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    ScopedTempRoot(const ScopedTempRoot&) = delete;
    ScopedTempRoot& operator=(const ScopedTempRoot&) = delete;
};

std::span<const std::byte> bytesOf(std::string_view s) noexcept
{
    return {reinterpret_cast<const std::byte*>(s.data()), s.size()};
}

std::string asString(std::span<const std::byte> b)
{
    return std::string(reinterpret_cast<const char*>(b.data()), b.size());
}

std::size_t countTmpSiblings(const fs::path& dir)
{
    std::size_t count = 0;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; ! ec && it != end; it.increment(ec))
    {
        if (it->path().filename().string().find(".tmp-") != std::string::npos)
            ++count;
    }
    return count;
}
} // namespace

TEST_CASE("audit-v1 P1-14: makePrivateTempDir creates unique 0700 directories and rejects missing parent",
          "[base_os][audit-v1][p1-14]")
{
    ScopedTempRoot root;

    auto d1 = base::os::makePrivateTempDir(root.path.string(), "probe-");
    auto d2 = base::os::makePrivateTempDir(root.path.string(), "probe-");
    REQUIRE(d1.ok());
    REQUIRE(d2.ok());
    CHECK(d1.value() != d2.value());
    CHECK(fs::path(d1.value()).parent_path() == root.path);
    CHECK(fs::path(d1.value()).filename().string().starts_with("probe-"));

    struct stat st
    {
    };
    REQUIRE(::lstat(d1.value().c_str(), &st) == 0);
    CHECK(S_ISDIR(st.st_mode));
    CHECK((st.st_mode & 0777) == 0700);

    REQUIRE(::lstat(d2.value().c_str(), &st) == 0);
    CHECK(S_ISDIR(st.st_mode));
    CHECK((st.st_mode & 0777) == 0700);

    auto missingParent = base::os::makePrivateTempDir((root.path / "no-such-parent").string(), "probe-");
    CHECK_FALSE(missingParent.ok());
}

TEST_CASE(
    "audit-v1 P1-14/P2-01: copyRegularFileAtomically copies atomically and rejects symlinks and non-regular files",
    "[base_os][audit-v1][p1-14][p2-01]")
{
    ScopedTempRoot root;
    const fs::path src = root.path / "source.bin";
    const fs::path dst = root.path / "dest.bin";
    const std::string payload(8192, 'Z');
    REQUIRE(base::os::writeFileSynced(src.string(), bytesOf(payload)).ok());

    SECTION("atomic copy emits durable steps in order and leaves zero .tmp-* siblings")
    {
        std::vector<std::string> steps;
        auto r = base::os::copyRegularFileAtomically(src.string(), dst.string(),
                                                     [&steps](std::string_view step, const std::string&)
                                                     { steps.emplace_back(step); });
        REQUIRE(r.ok());
        CHECK(steps == std::vector<std::string>{"write", "fsync", "rename", "fsync-dir"});
        CHECK(countTmpSiblings(root.path) == 0u);

        auto got = base::os::readFile(dst.string());
        REQUIRE(got.ok());
        CHECK(asString(got.value()) == payload);

        // Overwrite existing destination cleanly.
        const std::string updated = "new-atomic-content";
        REQUIRE(base::os::writeFileSynced(src.string(), bytesOf(updated)).ok());
        REQUIRE(base::os::copyRegularFileAtomically(src.string(), dst.string()).ok());
        CHECK(countTmpSiblings(root.path) == 0u);
        auto got2 = base::os::readFile(dst.string());
        REQUIRE(got2.ok());
        CHECK(asString(got2.value()) == updated);
    }

    SECTION("rejects symlink source without creating destination")
    {
        const fs::path link = root.path / "src_link.bin";
        std::error_code ec;
        fs::create_symlink(src, link, ec);
        REQUIRE_FALSE(ec);

        auto r = base::os::copyRegularFileAtomically(link.string(), dst.string());
        CHECK_FALSE(r.ok());
        CHECK_FALSE(fs::exists(dst, ec));
        CHECK(countTmpSiblings(root.path) == 0u);
    }

    SECTION("rejects directory and FIFO non-regular sources without blocking")
    {
        const fs::path subDir = root.path / "a_dir";
        fs::create_directories(subDir);
        CHECK_FALSE(base::os::copyRegularFileAtomically(subDir.string(), dst.string()).ok());
        std::error_code ec;
        CHECK_FALSE(fs::exists(dst, ec));

        const fs::path fifo = root.path / "a_fifo";
        if (::mkfifo(fifo.c_str(), 0600) == 0)
        {
            CHECK_FALSE(base::os::copyRegularFileAtomically(fifo.string(), dst.string()).ok());
            CHECK_FALSE(fs::exists(dst, ec));
        }
    }
}

TEST_CASE("audit-v1 P1-14/P2-01: readFile enforces exact maxBytes without overshoot and rejects symlinks/non-regulars",
          "[base_os][audit-v1][p1-14][p2-01]")
{
    ScopedTempRoot root;
    const fs::path exactFile = root.path / "exact.bin";
    const std::string data(1024, 'A');
    REQUIRE(base::os::writeFileSynced(exactFile.string(), bytesOf(data)).ok());

    // Exact boundary succeeds.
    auto okExact = base::os::readFile(exactFile.string(), 1024u);
    REQUIRE(okExact.ok());
    CHECK(okExact.value().size() == 1024u);
    CHECK(asString(okExact.value()) == data);

    // One byte over fails cleanly with "The file is too large".
    auto tooBig = base::os::readFile(exactFile.string(), 1023u);
    REQUIRE_FALSE(tooBig.ok());
    CHECK(tooBig.error().message == "The file is too large");

    // Multi-chunk file (200 KiB > 64 KiB read buffer) fails cleanly on small cap.
    const fs::path largeFile = root.path / "large.bin";
    const std::string largeData(200u * 1024u, 'B');
    REQUIRE(base::os::writeFileSynced(largeFile.string(), bytesOf(largeData)).ok());
    auto largeTooBig = base::os::readFile(largeFile.string(), 100u * 1024u);
    REQUIRE_FALSE(largeTooBig.ok());
    CHECK(largeTooBig.error().message == "The file is too large");

    // maxBytes == 0 succeeds for empty file, rejects 1-byte file.
    const fs::path emptyFile = root.path / "empty.bin";
    REQUIRE(base::os::writeFileSynced(emptyFile.string(), {}).ok());
    auto emptyRes = base::os::readFile(emptyFile.string(), 0u);
    REQUIRE(emptyRes.ok());
    CHECK(emptyRes.value().empty());
    CHECK_FALSE(base::os::readFile(exactFile.string(), 0u).ok());

    // Symlink rejected (O_NOFOLLOW).
    const fs::path sym = root.path / "sym.bin";
    std::error_code ec;
    fs::create_symlink(exactFile, sym, ec);
    REQUIRE_FALSE(ec);
    CHECK_FALSE(base::os::readFile(sym.string(), 4096u).ok());

    // Directory and FIFO rejected without blocking.
    const fs::path dir = root.path / "sub";
    fs::create_directories(dir);
    CHECK_FALSE(base::os::readFile(dir.string(), 4096u).ok());

    const fs::path fifo = root.path / "pipe";
    if (::mkfifo(fifo.c_str(), 0600) == 0)
        CHECK_FALSE(base::os::readFile(fifo.string(), 4096u).ok());
}

TEST_CASE("audit-v1 P1-14: copyFileExclusiveCapped and writeFileAtomicallyExclusive enforce O_EXCL and O_NOFOLLOW",
          "[base_os][audit-v1][p1-14]")
{
    ScopedTempRoot root;
    const fs::path src = root.path / "src.txt";
    const std::string text = "0123456789abcdef";
    REQUIRE(base::os::writeFileAtomicallyExclusive(src.string(), bytesOf(text)).ok());
    CHECK(countTmpSiblings(root.path) == 0u);

    const fs::path cappedDst = root.path / "capped.txt";
    REQUIRE(base::os::copyFileExclusiveCapped(src.string(), cappedDst.string(), 6u).ok());
    auto readBack = base::os::readFile(cappedDst.string());
    REQUIRE(readBack.ok());
    CHECK(asString(readBack.value()) == "012345");

    // Second exclusive copy to existing destination fails (O_EXCL).
    CHECK_FALSE(base::os::copyFileExclusiveCapped(src.string(), cappedDst.string(), 6u).ok());

    // Symlink source fails (O_NOFOLLOW).
    const fs::path sym = root.path / "src_sym.txt";
    std::error_code ec;
    fs::create_symlink(src, sym, ec);
    REQUIRE_FALSE(ec);
    const fs::path symDst = root.path / "from_sym.txt";
    CHECK_FALSE(base::os::copyFileExclusiveCapped(sym.string(), symDst.string(), 16u).ok());
    CHECK_FALSE(fs::exists(symDst, ec));
}
