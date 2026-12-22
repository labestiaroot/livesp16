// End-to-end interop and schema migration: a stock .prj through import -> export -> import (swing, AFS, scenes,
// tracks, patterns, sample metadata), AFS ownership normalization at the .prj boundary, and a schema-1 bundle
// opened through Bundle/ModelCodec (legacy SWING scale plus sanitization of out-of-range fields).
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/Importer.h"
#include "services/store/Bundle.h"
#include "services/store/Cbor.h"

#include "InteropFixtures.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <utility>

using namespace services::interop::sp16;
using namespace services::store;
namespace fs = std::filesystem;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "integration" / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    return dir;
}

std::string readText(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

void writeText(const fs::path& file, const std::string& text)
{
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    REQUIRE(out.good());
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    REQUIRE(out.good());
}

struct PatternSummary
{
    std::size_t hits = 0;
    std::size_t locks = 0;
    friend bool operator==(const PatternSummary&, const PatternSummary&) = default;
};

PatternSummary summarize(const model::Pattern& pattern)
{
    PatternSummary out;
    for (const auto& track : pattern.cells)
        for (const auto& cell : track)
            if (! cell.empty())
                ++out.hits;
    out.locks = pattern.locks.size();
    return out;
}

// Rewrites one chunk entry of the manifest (schema / size / crc stay otherwise as saved).
void setChunkSchema(const fs::path& bundle, const std::string& chunk, int schema)
{
    const auto manifest = bundle / "manifest.cbor";
    const std::string text = readText(manifest);
    const std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(text.data()), text.size());
    auto decoded = cbor::decode(bytes);
    REQUIRE(decoded.ok());
    cbor::Value v = std::move(decoded.value());
    bool found = false;
    for (auto& [key, value] : v.map())
        if (key.asInt() == 4)
            for (auto& entry : value.array())
                if (const auto* name = entry.find(1); name != nullptr && name->asText() == chunk)
                {
                    entry.set(2, schema);
                    found = true;
                }
    REQUIRE(found);
    const auto encoded = cbor::encode(v);
    writeText(manifest, std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size()));
}
} // namespace

TEST_CASE("interop: full .prj round trip keeps swing, AFS, scenes, tracks, patterns and sample metadata",
          "[integration][interop]")
{
    INTEROP_FIXTURE(g, "full");
    const auto original = interop_test::bytesOf(g.prj);

    auto first = importPrj(original);
    REQUIRE(first);
    const auto& a = *first.value().project;

    auto exported = exportPrj(a, original);
    REQUIRE(exported);
    auto second = importPrj(exported.value());
    REQUIRE(second);
    const auto& b = *second.value().project;

    // Swing is one unit at every boundary (the shown 0..75): the fixture writes 16.
    CHECK(a.settings.swing == 16);
    CHECK(b.settings.swing == a.settings.swing);

    // AFS: the importer normalized sendMode against its owner; the file round trip keeps the owner and mode.
    CHECK(a.settings.afs.targetKind == b.settings.afs.targetKind);
    CHECK(a.settings.afs.routeMode == b.settings.afs.routeMode);
    CHECK(a.settings.afs.sendTrack == b.settings.afs.sendTrack);
    CHECK(a.settings.afs.sendMode == b.settings.afs.sendMode);
    CHECK(a.settings.afs.sendMode >= 0);
    CHECK(a.settings.afs.sendMode <= 1);

    // Scenes, tracks and patterns.
    for (int s = 0; s < base::kScenes; ++s)
    {
        INFO("scene " << s);
        CHECK(b.scenes[static_cast<std::size_t>(s)].name == a.scenes[static_cast<std::size_t>(s)].name);
        for (int t = 0; t < base::kTracks; ++t)
            CHECK(b.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)].type ==
                  a.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)].type);
        for (int q = 0; q < base::kPatterns; ++q)
        {
            const auto& pa = a.scenes[static_cast<std::size_t>(s)].patterns[static_cast<std::size_t>(q)];
            const auto& pb = b.scenes[static_cast<std::size_t>(s)].patterns[static_cast<std::size_t>(q)];
            CHECK(pb.length == pa.length);
            CHECK(summarize(pb) == summarize(pa));
        }
    }

    // Sample metadata of the pool (imported without a disk: the missing ones keep their "sp16:<url>" ids).
    INFO("samples");
    REQUIRE(b.samples.size() == a.samples.size());
    for (std::size_t k = 0; k < a.samples.size(); ++k)
    {
        CHECK(b.samples[k].id == a.samples[k].id);
        CHECK(b.samples[k].name == a.samples[k].name);
        CHECK(b.samples[k].path == a.samples[k].path);
    }

    // Arrangement rows survive too.
    REQUIRE(b.arrangement.sections.size() == a.arrangement.sections.size());
    for (std::size_t k = 0; k < a.arrangement.sections.size(); ++k)
    {
        CHECK(b.arrangement.sections[k].scene == a.arrangement.sections[k].scene);
        CHECK(b.arrangement.sections[k].pattern == a.arrangement.sections[k].pattern);
        CHECK(b.arrangement.sections[k].repeats == a.arrangement.sections[k].repeats);
    }
}

TEST_CASE("interop: AFS sendMode is normalized at the .prj boundary for Track owners and kept for Master",
          "[integration][interop][bl06]")
{
    INTEROP_FIXTURE(g, "basic");
    const auto original = interop_test::bytesOf(g.prj);
    auto imported = importPrj(original);
    REQUIRE(imported);
    auto editedPtr = std::make_unique<model::Project>(*imported.value().project);
    auto& edited = *editedPtr;

    // Track owner, Post route, PreFx mode: the importer resolves it to PostFx.
    edited.settings.afs.enabled = true;
    edited.settings.afs.targetKind = model::AfsTargetKind::Track;
    edited.settings.afs.targetRack = 1;
    edited.settings.afs.sendTrack = 4;
    edited.settings.afs.routeMode = model::AfsRouteMode::Post;
    edited.settings.afs.sendMode = 0;
    auto post = exportPrj(edited, original);
    REQUIRE(post);
    auto postAgain = importPrj(post.value());
    REQUIRE(postAgain);
    CHECK(postAgain.value().project->settings.afs.targetKind == model::AfsTargetKind::Track);
    CHECK(postAgain.value().project->settings.afs.routeMode == model::AfsRouteMode::Post);
    CHECK(postAgain.value().project->settings.afs.sendTrack == 4);
    CHECK(postAgain.value().project->settings.afs.sendMode == 1);

    // Track owner, Pre route, PostFx mode: resolved to PreFx.
    edited.settings.afs.routeMode = model::AfsRouteMode::Pre;
    edited.settings.afs.sendMode = 1;
    auto pre = exportPrj(edited, original);
    REQUIRE(pre);
    auto preAgain = importPrj(pre.value());
    REQUIRE(preAgain);
    CHECK(preAgain.value().project->settings.afs.routeMode == model::AfsRouteMode::Pre);
    CHECK(preAgain.value().project->settings.afs.sendMode == 0);

    // Master owner: the sendMode is not rewritten.
    edited.settings.afs.targetKind = model::AfsTargetKind::Master;
    edited.settings.afs.routeMode = model::AfsRouteMode::Master;
    edited.settings.afs.sendTrack = -1;
    edited.settings.afs.sendMode = 1;
    auto master = exportPrj(edited, original);
    REQUIRE(master);
    auto masterAgain = importPrj(master.value());
    REQUIRE(masterAgain);
    CHECK(masterAgain.value().project->settings.afs.targetKind == model::AfsTargetKind::Master);
    CHECK(masterAgain.value().project->settings.afs.sendMode == 1);
}

TEST_CASE("bundle: a schema-1 project migrates SWING and sanitizes out-of-range fields",
          "[integration][store][migration]")
{
    const auto dir = scratch("legacy-schema");
    const auto bundle = dir / "Legacy.sixteen";

    auto p = model::newProject();
    p->settings.swing = 60; // the legacy 50..75 scale
    p->settings.tempo = 5.0;
    p->settings.currentScene = 99;
    p->settings.afs.enabled = true;
    p->settings.afs.targetKind = model::AfsTargetKind::Rack;
    p->settings.afs.routeMode = model::AfsRouteMode::Pre;
    p->settings.afs.sendMode = 9;
    p->settings.afs.targetRack = 99;
    p->settings.afs.sendTrack = 99;
    p->scenes[2].name = "LEGACY";
    REQUIRE(saveBundle(*p, bundle).ok());

    setChunkSchema(bundle, "project.cbor", 1);

    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK_FALSE(opened.value().readOnly);
    const auto& q = *opened.value().project;
    CHECK(q.settings.swing == 20); // 2 * (60 - 50)
    CHECK(q.settings.tempo == 120.0);
    CHECK(q.settings.currentScene == base::kScenes - 1);
    CHECK(q.settings.afs.sendMode == 0); // clamped 9 -> 1, then Pre normalizes to 0
    CHECK(q.settings.afs.targetKind == model::AfsTargetKind::Rack);
    CHECK(q.settings.afs.targetRack == base::kRacks - 1);
    CHECK(q.settings.afs.sendTrack == -1); // active Rack AFS owner clears lower-layer sendTrack (PR-B3B)
    CHECK(q.scenes[2].name == "LEGACY");

    // The same project at the current schema keeps the stored swing (the migration is schema-gated).
    const auto currentBundle = dir / "Current.sixteen";
    REQUIRE(saveBundle(*p, currentBundle).ok());
    auto current = openBundle(currentBundle);
    REQUIRE(current.ok());
    CHECK(current.value().project->settings.swing == 60);
    CHECK(current.value().project->settings.tempo == 120.0); // still sanitized
    CHECK(current.value().project->settings.afs.sendMode == 0);
}
