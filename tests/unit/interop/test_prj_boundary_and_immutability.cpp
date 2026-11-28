// Forensic Boundary Fuzzing & Disk-Immutability Suite for .prj (Sp16ProjectCodec) and .wav.dat sidecars.
// Verifies clean error returns on corrupt .prj containers, malformed .wav.dat, path traversal sample URLs,
// and missing/unreadable/directory paths, asserting zero disk mutation and zero .tmp residuals.
#include "core/model/ModelOps.h"
#include "services/interop/sp16/Sp16Import.h"
#include "services/interop/sp16/Sp16ProjectCodec.h"
#include "tests/unit/interop/Fixtures.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <map>
#include <string>
#include <vector>

using namespace services::interop::sp16;

namespace
{
std::map<std::string, std::string> snapshotTree(const juce::File& root)
{
    std::map<std::string, std::string> out;
    auto files = root.findChildFiles(juce::File::findFiles, true, "*");
    for (const auto& f : files)
    {
        juce::MemoryBlock mb;
        if (f.loadFileAsData(mb))
            out[f.getRelativePathFrom(root).toStdString()] =
                std::string(static_cast<const char*>(mb.getData()), mb.getSize());
    }
    return out;
}

bool writeRaw(const juce::File& f, const std::vector<std::byte>& bytes)
{
    f.getParentDirectory().createDirectory();
    f.deleteFile();
    return f.appendData(bytes.data(), bytes.size());
}
} // namespace

TEST_CASE("interop: Sp16ProjectCodec rejects corrupt .prj, malformed .wav.dat, traversal & unreadable paths "
          "without disk mutation",
          "[interop][fuzz]")
{
    const auto tmpRoot =
        juce::File(APP_ARTIFACT_DIR)
            .getChildFile("interop-immut-test-" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tmpRoot.deleteRecursively();
    tmpRoot.createDirectory();

    // Seed an existing sentinel file on disk to prove nothing in the directory tree is mutated or polluted.
    const auto sentinel = tmpRoot.getChildFile("existing_sentinel.bin");
    REQUIRE(sentinel.replaceWithText("IMMUTABLE-SENTINEL-PAYLOAD-SHA256-GUARD"));

    Sp16ProjectCodec codec;

    // 1. Corrupt .prj files: empty, bad magic, truncated vltrgzip header, bad zlib payload, huge inflated claim
    const std::vector<std::pair<const char*, std::vector<std::byte>>> badPrjs = {
        {"empty.prj", {}},
        {"bad_magic.prj", {std::byte{'N'}, std::byte{'O'}, std::byte{'P'}, std::byte{'E'}, std::byte{0}}},
        {"trunc_hdr.prj",
         {std::byte{'v'}, std::byte{'l'}, std::byte{'t'}, std::byte{'r'}, std::byte{'g'}, std::byte{'z'},
          std::byte{'i'}, std::byte{'p'}}},
        {"bad_zlib.prj",
         {std::byte{'v'}, std::byte{'l'}, std::byte{'t'}, std::byte{'r'}, std::byte{'g'}, std::byte{'z'},
          std::byte{'i'}, std::byte{'p'}, std::byte{0x10}, std::byte{0x00}, std::byte{0x00}, std::byte{0x00},
          std::byte{0xDE}, std::byte{0xAD}, std::byte{0xBE}, std::byte{0xEF}}},
        {"huge_len.prj",
         {std::byte{'v'}, std::byte{'l'}, std::byte{'t'}, std::byte{'r'}, std::byte{'g'}, std::byte{'z'},
          std::byte{'i'}, std::byte{'p'}, std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF}, std::byte{0x7F},
          std::byte{0x78}, std::byte{0x9C}, std::byte{0x03}, std::byte{0x00}}},
    };

    for (const auto& [name, bytes] : badPrjs)
    {
        const auto f = tmpRoot.getChildFile("Projects").getChildFile(name);
        REQUIRE(writeRaw(f, bytes));
    }

    // 2. Malformed .wav.dat sidecars
    const std::vector<std::pair<const char*, std::vector<std::byte>>> badWavDats = {
        {"empty.wav.dat", {}},
        {"garbage.wav.dat", {std::byte{0xFF}, std::byte{0x00}, std::byte{0xFE}, std::byte{0xED}, std::byte{0x01}}},
        {"wrong_root.wav.dat", encodeTree(Node{.type = "NotSampleAdjunctData", .props = {}, .children = {}})},
        {"oversized.wav.dat", std::vector<std::byte>(70u * 1024u, std::byte{0x41})},
    };
    for (const auto& [name, bytes] : badWavDats)
    {
        const auto f = tmpRoot.getChildFile("Samples").getChildFile(name);
        REQUIRE(writeRaw(f, bytes));
    }

    // 3. Path traversal inside sample URL of a synthetic .prj container
    {
        Node track;
        track.type = "TrackData0";
        track.props = {
            {"AudioSourceUrl", Var::ofString("$Int0/../../etc/passwd")},
            {"Name", Var::ofString("TraversalTrack")},
        };
        Node scene;
        scene.type = "SceneData0";
        scene.children = {track};
        Node root;
        root.type = "ProjectData";
        root.children = {scene};
        const auto encoded = writeContainer(root);
        REQUIRE(writeRaw(tmpRoot.getChildFile("Projects/traversal.prj"), encoded));
    }

    const auto beforeSnap = snapshotTree(tmpRoot);

    // Execute failed .prj reads
    for (const auto& [name, bytes] : badPrjs)
    {
        (void)bytes;
        const auto f = tmpRoot.getChildFile("Projects").getChildFile(name);
        services::store::ImportReport report;
        const auto r = codec.read(f, report);
        CHECK_FALSE(r.ok());
    }

    // Execute failed .wav.dat reads
    for (const auto& [name, bytes] : badWavDats)
    {
        (void)bytes;
        const auto f = tmpRoot.getChildFile("Samples").getChildFile(name);
        const auto r = readWavDat(f);
        CHECK_FALSE(r.ok());
    }

    // Execute missing / directory / traversal-path reads
    {
        services::store::ImportReport report;
        CHECK_FALSE(codec.read(tmpRoot.getChildFile("Projects/does_not_exist.prj"), report).ok());
        CHECK_FALSE(codec.read(tmpRoot.getChildFile("Projects"), report).ok()); // directory, not a file
        CHECK_FALSE(codec.read(tmpRoot.getChildFile("../../../etc/passwd"), report).ok());
        CHECK_FALSE(readWavDat(tmpRoot.getChildFile("Samples/missing.wav.dat")).ok());
        CHECK_FALSE(readWavDat(tmpRoot.getChildFile("Samples")).ok());
    }

    // Import traversal.prj with copyTo into an empty copy folder -> must NOT copy /etc/passwd outside diskRoot!
    {
        const auto copyDest = tmpRoot.getChildFile("copy-out");
        ImportOptions opts;
        opts.diskRoot = tmpRoot;
        opts.copyTo = copyDest;
        services::store::ImportReport report;
        const auto r = importProjectFile(tmpRoot.getChildFile("Projects/traversal.prj"), opts, report);
        if (r.ok())
        {
            for (const auto& entry : r.value()->sampleRefs.entries)
                CHECK(entry.missing);
        }
        CHECK_FALSE(copyDest.getChildFile("passwd").existsAsFile());
        copyDest.deleteRecursively();
    }

    // Sp16ProjectCodec::write is read-only and must fail without touching sentinel
    {
        auto p = core::model::newDefaultProject();
        CHECK_FALSE(codec.write(*p, sentinel).ok());
    }

    // Disk immutability verification: entire tmpRoot tree is byte-identical, zero new/tmp files
    const auto afterSnap = snapshotTree(tmpRoot);
    CHECK(afterSnap == beforeSnap);
    for (const auto& [rel, _] : afterSnap)
        CHECK(rel.find(".tmp") == std::string::npos);

    tmpRoot.deleteRecursively();
}
