// AtomicWriter (plan §11.1; v1 FMT-002, PRJ-010/011/014), ported from v1 tests/unit/store/test_atomic_writer: fault
// injection at every commit step (crash, torn FAT rename, failure) never loses both the old and the new bundle;
// failures leave the old bundle and no staging behind; start-up recovery. Plus the fork-and-kill test of the plan
// (RELIABILITY_KILLS=<n>, default 40; the deep run is 1000).
#include "services/store/AtomicWriter.h"

#include <catch_amalgamated.hpp>

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <thread>

using namespace services::store;
namespace fs = std::filesystem;
using Step = AtomicWriter::Step;
using Fault = AtomicWriter::Fault;
using Mode = AtomicWriter::Mode;

namespace
{
constexpr int kFiles = 17; // a manifest + 16 scene chunks, as a bundle has

fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "services" / name;
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

std::string readText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

void writeText(const fs::path& p, const std::string& text)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

std::string chunk(int version, int file, std::size_t size)
{
    std::string s = "v" + std::to_string(version) + " f" + std::to_string(file) + "\n";
    s.resize(size, static_cast<char>('a' + (version + file) % 26));
    return s;
}

// Stages version `v` of a bundle into `w`.
void stage(AtomicWriter& w, int v, std::size_t size = 64)
{
    for (int f = 0; f < kFiles; ++f)
        REQUIRE(w.writeFile("chunk-" + std::to_string(f) + ".cbor", chunk(v, f, size)).ok());
}

// The version a complete bundle holds; −1 when it is missing or any file is from another version or cut.
int versionOf(const fs::path& bundle, std::size_t size = 64)
{
    if (! fs::is_directory(bundle))
        return -1;
    const auto first = readText(bundle / "chunk-0.cbor");
    if (first.size() < 2 || first[0] != 'v')
        return -1;
    const int v = std::atoi(first.c_str() + 1);
    for (int f = 0; f < kFiles; ++f)
        if (readText(bundle / ("chunk-" + std::to_string(f) + ".cbor")) != chunk(v, f, size))
            return -1;
    return v;
}

base::Result<void> saveWithFault(int version, const fs::path& bundle, Mode mode, Step at, Fault f)
{
    AtomicWriter w(bundle, mode);
    stage(w, version);
    REQUIRE(w.writeFile("samples/carried.wav", "RIFF").ok());
    w.setFaultHook([=](Step s) { return s == at ? f : Fault::None; });
    return w.commit();
}

int leftovers(const fs::path& folder, const std::string& bundleName, bool countOrphans)
{
    int n = 0;
    for (const auto& e : fs::directory_iterator(folder))
    {
        const auto name = e.path().filename().string();
        if (name == bundleName || (! countOrphans && name.find(".orphan-") != std::string::npos))
            continue;
        ++n;
    }
    return n;
}
} // namespace

TEST_CASE("store: a fault at any commit step never loses both bundles", "[services][store]")
{
    int cases = 0;
    for (const auto mode : {Mode::Posix, Mode::Fat})
        for (const bool firstSave : {false, true})
            for (const auto step : {Step::Seal, Step::MoveOld, Step::Install, Step::Clean})
                for (const auto fault : {Fault::Crash, Fault::Torn, Fault::Fail})
                {
                    if (fault == Fault::Torn && mode != Mode::Fat)
                        continue; // a POSIX rename is atomic
                    if (firstSave && (step == Step::MoveOld || step == Step::Clean))
                        continue; // steps that only exist when there is an old bundle
                    if (step == Step::Clean && fault == Fault::Torn)
                        continue; // not a rename
                    const auto dir = scratch("fault");
                    const auto bundle = dir / "Song.sixteen";
                    if (! firstSave)
                        REQUIRE(saveWithFault(1, bundle, mode, Step::Seal, Fault::None).ok());
                    const auto r = saveWithFault(2, bundle, mode, step, fault);
                    INFO("mode " << (mode == Mode::Fat ? "fat" : "posix") << ", first save " << firstSave << ", step "
                                 << static_cast<int>(step) << ", fault " << static_cast<int>(fault));
                    // A failed clean-up is not a failed save: the new bundle is in place, B.bak is left for recovery.
                    CHECK(r.ok() == (step == Step::Clean && fault == Fault::Fail));

                    if (fault == Fault::Fail && step != Step::Clean)
                    {
                        // An orderly failure undoes itself at once: old intact, no staging left, the path named.
                        CHECK(r.error().message.find(dir.string()) != std::string::npos);
                        CHECK(leftovers(dir, "Song.sixteen", true) == 0);
                        CHECK(versionOf(bundle) == (firstSave ? -1 : 1));
                        ++cases;
                        continue;
                    }

                    // The process "died" here: start-up recovery.
                    AtomicWriter::recoverLeftovers(dir);
                    const int v = versionOf(bundle);
                    if (firstSave && step == Step::Seal)
                        CHECK(v == -1); // nothing was saved yet, and nothing is invented
                    else
                    {
                        CHECK((v == 2 || (! firstSave && v == 1)));
                        if (step != Step::Seal)
                            CHECK(v == 2); // a sealed bundle always wins: from MoveOld on the new save is in place
                        CHECK(fs::is_regular_file(bundle / "samples/carried.wav"));
                    }
                    CHECK(leftovers(dir, "Song.sixteen", false) == 0);
                    if (fault == Fault::Torn)
                        CHECK(leftovers(dir, "Song.sixteen", true) > 0); // orphans are never deleted
                    ++cases;
                }
    CHECK(cases == 29);
}

TEST_CASE("store: a failed folder sync fails the save and never loses both bundles", "[services][store][d1.5]")
{
    for (const auto mode : {Mode::Posix, Mode::Fat})
        for (const auto step : {Step::Seal, Step::MoveOld, Step::Install})
        {
            INFO("mode " << (mode == Mode::Fat ? "fat" : "posix") << ", step " << static_cast<int>(step));
            const auto dir = scratch("syncfail");
            const auto bundle = dir / "Song.sixteen";
            REQUIRE(saveWithFault(1, bundle, mode, Step::Seal, Fault::None).ok());
            const auto r = saveWithFault(2, bundle, mode, step, Fault::SyncFail);
            REQUIRE_FALSE(r.ok());
            CHECK(r.error().message.find("sync") != std::string::npos);
            if (step == Step::Install)
            {
                // The new bundle is in place but not confirmed: B.bak (and journal in Fat mode) stay for recovery.
                CHECK(versionOf(bundle) == 2);
                CHECK(fs::is_directory(AtomicWriter::backupOf(bundle)));
                if (mode == Mode::Fat)
                    CHECK(fs::is_regular_file(AtomicWriter::journalOf(bundle)));
                AtomicWriter::recoverLeftovers(dir);
                CHECK(versionOf(bundle) == 2);
            }
            else
            {
                CHECK(versionOf(bundle) == 1); // undone at once
                CHECK(leftovers(dir, "Song.sixteen", true) == 0);
            }
            CHECK(saveWithFault(3, bundle, mode, Step::Seal, Fault::None).ok());
            CHECK(versionOf(bundle) == 3);
            CHECK(leftovers(dir, "Song.sixteen", true) == 0);
        }
}

TEST_CASE("store: linkIn links or copies files into staging and rejects traversal or absolute paths",
          "[services][store][d1.1]")
{
    const auto dir = scratch("linkin");
    const auto source = dir / "session" / "abc.clapstate";
    writeText(source, "clap-state-bytes");
    const auto bundle = dir / "Linked.sixteen";

    AtomicWriter w(bundle);
    stage(w, 1);
    CHECK_FALSE(w.linkIn("../escape.clapstate", source).ok());
    CHECK_FALSE(w.linkIn("plugins/../../escape.clapstate", source).ok());
    CHECK_FALSE(w.linkIn("/tmp/absolute.clapstate", source).ok());
    CHECK_FALSE(w.linkIn("plugins/missing.clapstate", dir / "session" / "no-such.clapstate").ok());
    REQUIRE(w.linkIn("plugins/abc.clapstate", source).ok());
    REQUIRE(w.commit().ok());

    CHECK(readText(bundle / "plugins" / "abc.clapstate") == "clap-state-bytes");
    CHECK_FALSE(fs::exists(dir / "escape.clapstate"));
}

TEST_CASE("store: torn renames are reported as needing a disk check", "[services][store]")
{
    const auto dir = scratch("torn");
    const auto bundle = dir / "Song.sixteen";
    REQUIRE(saveWithFault(1, bundle, Mode::Fat, Step::Seal, Fault::None).ok());
    CHECK_FALSE(saveWithFault(2, bundle, Mode::Fat, Step::MoveOld, Fault::Torn).ok());
    CHECK(fs::is_regular_file(AtomicWriter::journalOf(bundle)));
    const auto recovery = AtomicWriter::recover(bundle);
    CHECK(recovery.needsDiskCheck);
    CHECK_FALSE(fs::exists(AtomicWriter::journalOf(bundle)));
    CHECK(versionOf(bundle) == 2);
    REQUIRE(saveWithFault(3, bundle, Mode::Fat, Step::Seal, Fault::None).ok()); // the next save works normally
    CHECK(versionOf(bundle) == 3);
}

TEST_CASE("store: a hostile journal never moves anything outside the bundle's names", "[services][store]")
{
    const auto dir = scratch("journal");
    const auto bundle = dir / "Song.sixteen";
    REQUIRE(saveWithFault(1, bundle, Mode::Fat, Step::Seal, Fault::None).ok());
    writeText(dir / "precious" / "data.txt", "mine");
    writeText(AtomicWriter::journalOf(bundle), "seal ../precious");
    fs::create_directory(AtomicWriter::sealedOf(bundle));
    AtomicWriter::recover(bundle);
    CHECK(readText(dir / "precious" / "data.txt") == "mine");
}

TEST_CASE("store: saves carry the bundle's other files over", "[services][store]")
{
    const auto dir = scratch("carry");
    const auto bundle = dir / "Keep.sixteen";
    REQUIRE(saveWithFault(1, bundle, Mode::Posix, Step::Seal, Fault::None).ok());
    writeText(bundle / "samples" / "kick.wav", "kick");
    writeText(bundle / "plugins" / "abc.state", "state");
    fs::create_directory_symlink(dir, bundle / "link-out");

    AtomicWriter w(bundle);
    stage(w, 2);
    REQUIRE(w.writeFile("plugins/abc.state", "newer").ok());
    REQUIRE(w.carryOver(bundle, [](const fs::path& rel) { return rel.string().starts_with("chunk-"); }).ok());
    REQUIRE(w.commit().ok());
    CHECK(versionOf(bundle) == 2);
    CHECK(readText(bundle / "samples" / "kick.wav") == "kick");
    CHECK(readText(bundle / "plugins" / "abc.state") == "newer"); // the caller's version wins
    CHECK_FALSE(fs::exists(fs::symlink_status(bundle / "link-out")));  // links are never carried
    CHECK(leftovers(dir, "Keep.sixteen", true) == 0);
}

TEST_CASE("store: a writer that is not committed leaves nothing behind", "[services][store]")
{
    const auto dir = scratch("abandon");
    {
        AtomicWriter w(dir / "Gone.sixteen");
        REQUIRE(w.writeFile("project.cbor", "{}").ok());
        CHECK(fs::is_directory(w.stagingFolder()));
        CHECK_FALSE(w.writeFile("../escape.txt", "x").ok());
    }
    CHECK(leftovers(dir, "-", true) == 0);
    AtomicWriter missingParent(dir / "no/such/folder/X.sixteen");
    const auto r = missingParent.commit();
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().message.find("does not exist") != std::string::npos);
    // A file where the bundle should be is never replaced.
    writeText(dir / "File.sixteen", "not a folder");
    AtomicWriter onFile(dir / "File.sixteen");
    CHECK_FALSE(onFile.commit().ok());
    CHECK(readText(dir / "File.sixteen") == "not a folder");
    // A writer commits once.
    AtomicWriter twice(dir / "Twice.sixteen");
    stage(twice, 1);
    REQUIRE(twice.commit().ok());
    CHECK_FALSE(twice.commit().ok());
}

TEST_CASE("store: single files are replaced atomically and leftovers are recovered at start-up", "[services][store]")
{
    const auto dir = scratch("single");
    const auto target = dir / "kick.wav.json";
    REQUIRE(AtomicWriter::writeFileAtomically(target, "{\"format\":1}").ok());
    REQUIRE(AtomicWriter::writeFileAtomically(target, "{\"format\":2}").ok());
    CHECK(readText(target) == "{\"format\":2}");
    CHECK(leftovers(dir, "kick.wav.json", true) == 0);

    // Leftovers of a killed single-file write and of a killed bundle save; unrelated names stay.
    writeText(dir / "kick.wav.json.tmp-123-0badf00d", "partial");
    writeText(dir / "user.bak", "the user's own file");
    writeText(dir / "notes.tmp-12-xyz", "not ours");
    fs::create_directory(dir / "Song.sixteen.tmp-77-deadbeef");
    AtomicWriter::recoverLeftovers(dir);
    CHECK_FALSE(fs::exists(dir / "kick.wav.json.tmp-123-0badf00d"));
    CHECK_FALSE(fs::exists(dir / "Song.sixteen.tmp-77-deadbeef"));
    CHECK(fs::is_regular_file(dir / "user.bak"));
    CHECK(fs::is_regular_file(dir / "notes.tmp-12-xyz"));
    CHECK(readText(target) == "{\"format\":2}");
}

TEST_CASE("store: recovery finishes a save killed between move-old and install", "[services][store]")
{
    const auto dir = scratch("open");
    const auto bundle = dir / "Song.sixteen";
    REQUIRE(saveWithFault(5, bundle, Mode::Posix, Step::Seal, Fault::None).ok());
    CHECK_FALSE(saveWithFault(6, bundle, Mode::Posix, Step::Install, Fault::Crash).ok());
    CHECK_FALSE(fs::exists(bundle));
    const auto rec = AtomicWriter::recover(bundle);
    CHECK_FALSE(rec.actions.empty());
    CHECK(versionOf(bundle) == 6);
    CHECK(leftovers(dir, "Song.sixteen", true) == 0);
}

TEST_CASE("store: the file system type picks the FAT variant", "[services][store]")
{
    const auto dir = scratch("mode");
    CHECK(AtomicWriter::detectMode(dir) == Mode::Posix); // the build folder is never FAT
    AtomicWriter w(dir / "X.sixteen");
    CHECK(w.mode() == Mode::Posix);
}

TEST_CASE("store: SIGKILL at any moment of a save loop keeps a complete bundle, old or new", "[services][store]")
{
    const char* env = std::getenv("RELIABILITY_KILLS");
    const int kills = env != nullptr ? std::max(1, std::atoi(env)) : 40;
    constexpr std::size_t kSize = 16 * 1024; // 17 × 16 KB a save: long enough to be killed inside
    const auto dir = scratch("kill");
    const auto bundle = dir / "Song.sixteen";
    const auto started = std::chrono::steady_clock::now();
    {
        AtomicWriter w(bundle);
        stage(w, 0, kSize);
        REQUIRE(w.commit().ok());
    }
    // Kill anywhere in the first three saves of each child (one save takes some ms: 17 synced files).
    const auto saveUs = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() -
                                                                              started).count() + 200;
    std::mt19937 random(12345);
    int last = 0, killedInside = 0;
    for (int k = 0; k < kills; ++k)
    {
        const pid_t child = ::fork();
        REQUIRE(child >= 0);
        if (child == 0)
        {
            for (int v = last + 1;; ++v)
            {
                AtomicWriter w(bundle);
                for (int f = 0; f < kFiles; ++f)
                    if (! w.writeFile("chunk-" + std::to_string(f) + ".cbor", chunk(v, f, kSize)).ok())
                        ::_exit(2);
                if (! w.commit().ok())
                    ::_exit(3);
            }
        }
        std::this_thread::sleep_for(std::chrono::microseconds(200 + random() % static_cast<unsigned>(3 * saveUs)));
        ::kill(child, SIGKILL);
        int status = 0;
        ::waitpid(child, &status, 0);
        REQUIRE(WIFSIGNALED(status)); // killed, not failed

        killedInside += fs::exists(AtomicWriter::sealedOf(bundle)) || fs::exists(AtomicWriter::backupOf(bundle)) ||
                        ! fs::exists(bundle);
        AtomicWriter::recoverLeftovers(dir);
        const int v = versionOf(bundle, kSize);
        INFO("kill " << k << ", last version " << last);
        REQUIRE(v >= last); // complete, and never older than a save that finished
        last = v;
        REQUIRE(leftovers(dir, "Song.sixteen", true) == 0);
    }
    INFO("kills inside the rename steps: " << killedInside << ", one save " << saveUs << " us");
    CHECK(last > 0);
}
