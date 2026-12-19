#include "services/store/Bundle.h"

#include "base/os/Cpu.h"
#include "base/os/File.h"
#include "base/os/Thread.h"
#include "services/store/AtomicWriter.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <limits>
#include <map>
#include <system_error>

namespace services::store
{
namespace fs = std::filesystem;
using base::Result;

namespace
{
constexpr std::string_view kManifest = "manifest.cbor";
constexpr std::string_view kProjectChunk = "project.cbor";
constexpr int kScenesTag = 3; // Project::scenes in fields.def
constexpr std::int64_t kLegacyTrackRackBusTag = 28;
constexpr std::array<std::int64_t, 7> kLegacySceneTags {6, 7, 8, 9, 10, 13, 14};

const std::vector<std::byte>* findUnknown(const model::Unknown& u, std::int64_t tag) noexcept
{
    for (const auto& [t, bytes] : u.fields)
        if (t == tag)
            return &bytes;
    return nullptr;
}

void eraseUnknown(model::Unknown& u, std::int64_t tag, int& unknownFieldsCount)
{
    const auto erased = std::erase_if(u.fields, [tag](const auto& f) { return f.first == tag; });
    if (erased > 0)
        unknownFieldsCount = std::max(0, unknownFieldsCount - static_cast<int>(erased));
}

bool sameLegacyAfs(const model::AfsSettings& a, const model::AfsSettings& b) noexcept
{
    return a.enabled == b.enabled && a.routeMode == b.routeMode &&
           a.sendMode == b.sendMode && a.sendTrack == b.sendTrack;
}

template <typename T>
bool decodeUnknownField(const std::vector<std::byte>& bytes, T& target, DecodeReport& report, const std::string& path)
{
    auto v = cbor::decode(bytes);
    if (! v)
    {
        report.warn(path, "invalid legacy field CBOR: " + v.error().detail);
        return false;
    }
    codec::Path codecPath {path};
    codec::decodeValue(v.value(), target, codecPath, report);
    return true;
}

void migrateLegacyBundle(model::Project& project, const std::array<bool, base::kScenes>& legacyScenes,
                         DecodeReport& report)
{
    const bool anyLegacyScene = std::any_of(legacyScenes.begin(), legacyScenes.end(), [](bool v) { return v; });
    bool hasRemovedTags = false;
    for (const auto& scene : project.scenes)
    {
        for (const auto tag : kLegacySceneTags)
            if (findUnknown(scene.unknown, tag) != nullptr)
                hasRemovedTags = true;
        for (const auto& track : scene.tracks)
            if (findUnknown(track.unknown, kLegacyTrackRackBusTag) != nullptr)
                hasRemovedTags = true;
    }
    if (! anyLegacyScene && ! hasRemovedTags)
        return;

    const int cur = std::clamp(project.settings.currentScene, 0, base::kScenes - 1);

    // 1. Validate & strip legacy Track::rackBus (tag 28)
    for (int s = 0; s < base::kScenes; ++s)
    {
        auto& scene = project.scenes[static_cast<std::size_t>(s)];
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& track = scene.tracks[static_cast<std::size_t>(t)];
            if (const auto* bytes = findUnknown(track.unknown, kLegacyTrackRackBusTag))
            {
                auto v = cbor::decode(*bytes);
                if (! v || ! v.value().isInt() || v.value().asInt() < -1 || v.value().asInt() >= base::kRackBuses)
                {
                    report.warn("scenes[" + std::to_string(s) + "].tracks[" + std::to_string(t) + "].rackBus",
                                "legacy rackBus out of range (ignored)");
                }
                eraseUnknown(track.unknown, kLegacyTrackRackBusTag, report.unknownFields);
            }
        }
    }

    // 2. Collapse diagonal legacy Scene::rackBuses (tag 10) -> scenes[s].bus
    for (int s = 0; s < base::kScenes; ++s)
    {
        auto& scene = project.scenes[static_cast<std::size_t>(s)];
        const auto* bytes = findUnknown(scene.unknown, 10);
        if (bytes == nullptr)
            continue;
        auto decoded = cbor::decode(*bytes);
        const std::string rackBusesPath = "scenes[" + std::to_string(s) + "].rackBuses";
        if (! decoded || ! decoded.value().isMap())
        {
            report.warn(rackBusesPath, "invalid legacy rackBuses (expected map)");
        }
        else
        {
            for (const auto& [k, val] : decoded.value().asMap())
            {
                if (! k.isInt())
                {
                    report.warn(rackBusesPath, "non-integer key in legacy rackBuses (ignored)");
                    continue;
                }
                const std::int64_t busIdx = k.asInt();
                if (busIdx < 0 || busIdx >= base::kRackBuses)
                {
                    report.warn(rackBusesPath,
                                "legacy rackBus index out of range: " + std::to_string(busIdx) + " (ignored)");
                    continue;
                }
                if (busIdx == static_cast<std::int64_t>(s))
                {
                    fromCbor(val, scene.bus, report, "scenes[" + std::to_string(s) + "].bus");
                }
                else
                {
                    model::RackBus nonDiag {};
                    fromCbor(val, nonDiag, report, rackBusesPath + "[" + std::to_string(busIdx) + "]");
                    if (! (nonDiag == model::RackBus {}))
                        report.warn(rackBusesPath + "[" + std::to_string(busIdx) + "]",
                                    "non-diagonal legacy rackBus settings dropped during v5 migration");
                }
            }
        }
        eraseUnknown(scene.unknown, 10, report.unknownFields);
    }

    // 3. Promote project-global resources from scenes[cur] (tags 6, 13, 7, 14, 8, 9)
    {
        const auto& curScene = project.scenes[static_cast<std::size_t>(cur)];
        const std::string curPath = "scenes[" + std::to_string(cur) + "]";
        if (const auto* bytes = findUnknown(curScene.unknown, 6))
            decodeUnknownField(*bytes, project.sendFx, report, curPath + ".sendFx");
        if (const auto* bytes = findUnknown(curScene.unknown, 13))
            decodeUnknownField(*bytes, project.extraSendFx, report, curPath + ".extraSendFx");
        if (const auto* bytes = findUnknown(curScene.unknown, 7))
            decodeUnknownField(*bytes, project.masterFx, report, curPath + ".masterFx");
        if (const auto* bytes = findUnknown(curScene.unknown, 14))
            decodeUnknownField(*bytes, project.extraMasterFx, report, curPath + ".extraMasterFx");
        if (const auto* bytes = findUnknown(curScene.unknown, 8))
            decodeUnknownField(*bytes, project.routing, report, curPath + ".routing");
        if (const auto* bytes = findUnknown(curScene.unknown, 9))
        {
            if (decodeUnknownField(*bytes, project.settings.afs, report, curPath + ".afs"))
            {
                project.settings.afs.targetKind =
                    project.settings.afs.sendTrack >= 0 ? model::AfsTargetKind::Track : model::AfsTargetKind::Master;
                project.settings.afs.targetRack = cur;
            }
        }
    }

    // 4. Warn if other scenes s != cur held differing legacy globals, then strip all legacy tags
    for (int s = 0; s < base::kScenes; ++s)
    {
        auto& scene = project.scenes[static_cast<std::size_t>(s)];
        const std::string scenePath = "scenes[" + std::to_string(s) + "]";
        if (s != cur)
        {
            if (const auto* bytes = findUnknown(scene.unknown, 6))
            {
                model::EffectSlot tmp {};
                if (decodeUnknownField(*bytes, tmp, report, scenePath + ".sendFx") && ! (tmp == project.sendFx))
                    report.warn(scenePath + ".sendFx",
                                "legacy sendFx differs from active scene " + std::to_string(cur) + " (kept active)");
            }
            if (const auto* bytes = findUnknown(scene.unknown, 13))
            {
                std::array<model::EffectSlot, base::kExtraSendSlots> tmp {};
                if (decodeUnknownField(*bytes, tmp, report, scenePath + ".extraSendFx") &&
                    ! (tmp == project.extraSendFx))
                    report.warn(scenePath + ".extraSendFx",
                                "legacy extraSendFx differs from active scene " + std::to_string(cur) +
                                    " (kept active)");
            }
            if (const auto* bytes = findUnknown(scene.unknown, 7))
            {
                model::EffectSlot tmp {};
                if (decodeUnknownField(*bytes, tmp, report, scenePath + ".masterFx") && ! (tmp == project.masterFx))
                    report.warn(scenePath + ".masterFx",
                                "legacy masterFx differs from active scene " + std::to_string(cur) + " (kept active)");
            }
            if (const auto* bytes = findUnknown(scene.unknown, 14))
            {
                std::array<model::EffectSlot, base::kExtraMasterSlots> tmp {};
                if (decodeUnknownField(*bytes, tmp, report, scenePath + ".extraMasterFx") &&
                    ! (tmp == project.extraMasterFx))
                    report.warn(scenePath + ".extraMasterFx",
                                "legacy extraMasterFx differs from active scene " + std::to_string(cur) +
                                    " (kept active)");
            }
            if (const auto* bytes = findUnknown(scene.unknown, 8))
            {
                model::SceneRouting tmp {};
                if (decodeUnknownField(*bytes, tmp, report, scenePath + ".routing") && ! (tmp == project.routing))
                    report.warn(scenePath + ".routing",
                                "legacy routing differs from active scene " + std::to_string(cur) + " (kept active)");
            }
            if (const auto* bytes = findUnknown(scene.unknown, 9))
            {
                model::AfsSettings tmp {};
                if (decodeUnknownField(*bytes, tmp, report, scenePath + ".afs") &&
                    ! sameLegacyAfs(tmp, project.settings.afs))
                    report.warn(scenePath + ".afs",
                                "legacy afs differs from active scene " + std::to_string(cur) + " (kept active)");
            }
        }
        for (const auto tag : kLegacySceneTags)
            eraseUnknown(scene.unknown, tag, report.unknownFields);
    }

    // 5. Legacy multi-scene bundles default all 16 Racks to Exclusive with only cur unmuted
    if (anyLegacyScene)
    {
        for (int r = 0; r < base::kRacks; ++r)
        {
            auto& bus = project.scenes[static_cast<std::size_t>(r)].bus;
            bus.launchMode = model::LaunchMode::Exclusive;
            bus.mute = (r != cur);
        }
    }
}

struct ChunkEntry
{
    std::string file;
    int schema = 0;
    std::uint64_t size = 0;
    std::uint32_t crc = 0;
    cbor::Value raw; // the entry as read (keeps a newer build's extra keys)
};

struct Manifest
{
    int schema = 0;
    std::string app;
    std::vector<ChunkEntry> chunks;
    const ChunkEntry* find(std::string_view file) const
    {
        for (const auto& c : chunks)
            if (c.file == file)
                return &c;
        return nullptr;
    }
};

cbor::Value entryValue(const ChunkEntry& e)
{
    cbor::Value v = e.raw.isMap() ? e.raw : cbor::Value(cbor::Map {});
    v.set(1, e.file);
    v.set(2, e.schema);
    v.set(3, static_cast<unsigned long long>(e.size));
    v.set(4, static_cast<unsigned long long>(e.crc));
    return v;
}

base::Result<Manifest> readManifest(const fs::path& bundle)
{
    auto bytes = base::os::readFile((bundle / kManifest).string(), 1 << 20);
    if (! bytes)
        return base::Result<Manifest>::failure("This is not a project (no manifest)", bytes.error().detail);
    auto v = cbor::decode(bytes.value());
    if (! v || ! v.value().isMap())
        return base::Result<Manifest>::failure("The project's manifest is damaged",
                                               v ? "manifest root is not a map" : v.error().detail);
    const auto& root = v.value();
    const auto* format = root.find(1);
    if (format == nullptr || ! format->isText() || format->asText() != kBundleFormat)
        return base::Result<Manifest>::failure("This is not a freesp16 project", (bundle / kManifest).string());
    Manifest m;
    if (const auto* schema = root.find(2))
    {
        if (! schema->isInt() || schema->asInt() < 0 || schema->asInt() > std::numeric_limits<int>::max())
            return base::Result<Manifest>::failure("The project's manifest is damaged", "invalid bundle schema");
        m.schema = static_cast<int>(schema->asInt());
    }
    if (const auto* app = root.find(3))
    {
        if (! app->isText())
            return base::Result<Manifest>::failure("The project's manifest is damaged", "invalid app version");
        m.app = app->asText();
    }
    if (const auto* chunks = root.find(4))
    {
        if (! chunks->isArray())
            return base::Result<Manifest>::failure("The project's manifest is damaged", "chunks is not an array");
        for (const auto& c : chunks->asArray())
        {
            if (! c.isMap())
                return base::Result<Manifest>::failure("The project's manifest is damaged", "chunk entry is not a map");
            const auto* fileVal = c.find(1);
            if (fileVal != nullptr && ! fileVal->isText())
                return base::Result<Manifest>::failure("The project's manifest is damaged", "chunk file is not text");
            const auto* chunkSchema = c.find(2);
            if (chunkSchema != nullptr &&
                (! chunkSchema->isInt() || chunkSchema->asInt() < 0 ||
                 chunkSchema->asInt() > std::numeric_limits<int>::max()))
                return base::Result<Manifest>::failure("The project's manifest is damaged", "invalid chunk schema");
            const auto* chunkSize = c.find(3);
            if (chunkSize != nullptr && (! chunkSize->isInt() || chunkSize->asInt() < 0))
                return base::Result<Manifest>::failure("The project's manifest is damaged", "invalid chunk size");
            const auto* chunkCrc = c.find(4);
            if (chunkCrc != nullptr &&
                (! chunkCrc->isInt() || chunkCrc->asInt() < 0 || chunkCrc->asInt() > 0xFFFFFFFFLL))
                return base::Result<Manifest>::failure("The project's manifest is damaged", "invalid chunk crc");

            ChunkEntry e;
            e.file = fileVal != nullptr ? fileVal->asText() : std::string();
            e.schema = chunkSchema != nullptr ? static_cast<int>(chunkSchema->asInt()) : 0;
            e.size = chunkSize != nullptr ? static_cast<std::uint64_t>(chunkSize->asInt()) : 0;
            e.crc = chunkCrc != nullptr ? static_cast<std::uint32_t>(chunkCrc->asInt()) : 0;
            e.raw = c;
            // A chunk name from the volume never leaves the bundle.
            if (e.file.empty() || e.file.find_first_of("/\\") != std::string::npos || e.file[0] == '.')
                continue;
            m.chunks.push_back(std::move(e));
        }
    }
    return m;
}

std::span<const std::byte> view(const cbor::Bytes& b) { return {b.data(), b.size()}; }

struct Chunk
{
    std::string file;
    int schema;
    cbor::Bytes bytes;
};
} // namespace

std::uint32_t crc32c(std::span<const std::byte> bytes) noexcept
{
    static const auto table = []
    {
        std::array<std::uint32_t, 256> t {};
        for (std::uint32_t i = 0; i < 256; ++i)
        {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1u) != 0 ? 0x82F63B78u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const auto b : bytes)
        crc = table[(crc ^ static_cast<std::uint32_t>(b)) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

std::string sceneChunkName(int scene)
{
    char name[24];
    std::snprintf(name, sizeof name, "scene-%02d.cbor", scene + 1);
    return name;
}

std::string rackChunkName(int rack)
{
    char name[24];
    std::snprintf(name, sizeof name, "rack-%02d.cbor", rack + 1);
    return name;
}

Result<void> saveBundle(const model::Project& project, const fs::path& bundle, const SaveOptions& options)
{
    // What the bundle holds now: chunks that are not dirty are carried over (when they are really there).
    Manifest old;
    bool haveOld = false;
    std::error_code dirEc;
    if (fs::is_directory(bundle, dirEc))
        if (auto m = readManifest(bundle); m.ok() && m.value().schema <= kBundleSchema)
        {
            old = std::move(m.value());
            haveOld = true;
        }
    const auto carried = [&](std::string_view file)
    {
        const auto* e = haveOld ? old.find(file) : nullptr;
        if (e == nullptr)
            return false;
        std::error_code ec;
        const auto path = bundle / file;
        if (fs::file_size(path, ec) != e->size || ec)
            return false;
        auto bytes = base::os::readFile(path.string(), 64u << 20);
        return bytes.ok() && bytes.value().size() == e->size && crc32c(bytes.value()) == e->crc;
    };

    std::vector<Chunk> chunks;
    if (options.dirty.project || ! carried(kProjectChunk))
    {
        auto v = toCbor(project);
        auto& map = v.map();
        std::erase_if(map, [](const auto& e) { return e.first.isInt() && e.first.asInt() == kScenesTag; });
        chunks.push_back({std::string(kProjectChunk), kProjectSchema, cbor::encode(v)});
    }
    for (int s = 0; s < base::kScenes; ++s)
        if (options.dirty.scenes.test(static_cast<std::size_t>(s)) || ! carried(sceneChunkName(s)))
            chunks.push_back({sceneChunkName(s), kSceneSchema,
                              cbor::encode(toCbor(project.scenes[static_cast<std::size_t>(s)]))});

    // A first save into a folder that does not exist yet (Projects/ on a new stick): create it, durably.
    if (const auto parent = bundle.parent_path(); ! parent.empty())
    {
        std::error_code parentEc;
        const bool parentExists = fs::is_directory(parent, parentEc);
        if (parentEc && parentEc != std::errc::no_such_file_or_directory)
            return Result<void>::failure("Could not access " + parent.string(), parentEc.message());
        if (! parentExists)
        {
            auto existing = parent;
            std::error_code walkEc;
            while (! existing.empty() && existing != existing.parent_path())
            {
                walkEc.clear();
                if (fs::is_directory(existing, walkEc))
                    break;
                if (walkEc && walkEc != std::errc::no_such_file_or_directory)
                    break;
                existing = existing.parent_path();
            }
            std::error_code ec;
            fs::create_directories(parent, ec);
            if (ec)
                return Result<void>::failure("Could not create " + parent.string(), ec.message());
            // Each new directory's entry, from the deepest up to the one that existed.
            for (auto p = parent; p != existing && ! p.empty(); p = p.parent_path())
                if (auto syncErr = base::os::syncDirectory(p.parent_path().string()); ! syncErr)
                    return syncErr;
        }
    }

    AtomicWriter writer(bundle);
    std::vector<ChunkEntry> entries;
    for (const auto& c : chunks)
    {
        if (auto r = writer.writeFile(c.file, view(c.bytes)); ! r)
            return r;
        entries.push_back({c.file, c.schema, c.bytes.size(), crc32c(view(c.bytes)), {}});
    }
    for (const auto& [file, bytes] : options.extraFiles)
        if (auto r = writer.writeFile(file, view(bytes)); ! r)
            return r;
    if (haveOld)
        for (const auto& e : old.chunks)
        {
            const bool rewritten =
                std::any_of(chunks.begin(), chunks.end(), [&](const Chunk& c) { return c.file == e.file; });
            std::error_code existEc;
            if (! rewritten && fs::exists(bundle / e.file, existEc) && ! existEc)
                entries.push_back(e); // unchanged, or a newer build's chunk: kept as it is
        }
    for (const auto& folder : options.folders)
        for (const auto& [file, source] : folder.files)
            if (auto r = writer.linkIn(fs::path(folder.name) / file, source); ! r)
                return r;
    // Everything else in the bundle (samples/, source/, the unchanged chunks) is carried over.
    if (auto r = writer.carryOver(bundle,
                                  [&](const fs::path& rel)
                                  {
                                      const auto name = rel.generic_string();
                                      if (name == kManifest)
                                          return true;
                                      for (const auto& folder : options.folders) // rebuilt above
                                          if (! rel.empty() && *rel.begin() == folder.name)
                                              return true;
                                      for (const auto& extra : options.extraFiles)
                                          if (extra.first == name)
                                              return true;
                                      return std::any_of(chunks.begin(), chunks.end(),
                                                         [&](const Chunk& c) { return c.file == name; });
                                  });
        ! r)
        return r;

    cbor::Value manifest(cbor::Map {});
    manifest.set(1, kBundleFormat);
    manifest.set(2, kBundleSchema);
    manifest.set(3, options.appVersion);
    cbor::Array list;
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.file < b.file; });
    for (const auto& e : entries)
        list.push_back(entryValue(e));
    manifest.set(4, std::move(list));
    const auto manifestBytes = cbor::encode(manifest);
    if (auto r = writer.writeFile(std::string(kManifest), view(manifestBytes)); ! r)
        return r;
    return writer.commit();
}

Result<OpenedProject> openBundle(const fs::path& bundle, const OpenOptions& options)
{
    OpenedProject out;
    out.recovery = AtomicWriter::recover(bundle).actions; // an interrupted save of this bundle is finished first
    auto manifest = readManifest(bundle);
    if (! manifest)
        return base::Result<OpenedProject>::failure(manifest.error().message, manifest.error().detail);
    const auto& m = manifest.value();
    const auto newer = [&](const std::string& what)
    {
        if (! out.readOnly)
            out.readOnly = true, out.readOnlyReason = "This project was saved by a newer freesp16 (" +
                                                      (m.app.empty() ? std::string("unknown version") : m.app) +
                                                      "): it opens read-only (" + what + ")";
    };
    if (m.schema > kBundleSchema)
        newer("bundle schema " + std::to_string(m.schema));

    // Every member at its own default, not newProject(): the chunks are sparse against those defaults (a track set
    // back to palette colour 0 is stored as "nothing", and must not reopen with newProject()'s colour).
    out.project = std::make_unique<model::Project>();

    // One chunk into its target, with its own report (chunks decode in parallel).
    struct Part
    {
        DecodeReport report;
        std::string newer; // the chunk's schema is newer than this build
    };
    const auto load = [&](std::string_view file, int knownSchema, const std::string& path, auto& target, Part& part)
    {
        const auto* e = m.find(file);
        if (e == nullptr)
        {
            part.report.warn(path, std::string(file) + " is missing (defaults kept)");
            return;
        }
        if (e->schema > knownSchema)
            part.newer = std::string(file) + " schema " + std::to_string(e->schema);
        auto bytes = base::os::readFile((bundle / file).string(), 64u << 20);
        if (! bytes)
        {
            part.report.warn(path, std::string(file) + " cannot be read (defaults kept): " + bytes.error().detail);
            return;
        }
        if (bytes.value().size() != e->size || crc32c(bytes.value()) != e->crc)
        {
            part.report.warn(path, std::string(file) + " does not match its checksum (damaged)");
            return;
        }
        auto v = cbor::decode(bytes.value());
        if (! v)
        {
            part.report.warn(path, std::string(file) + " is damaged (defaults kept): " + v.error().detail);
            return;
        }
        if (! v.value().isMap())
        {
            part.report.warn(path, std::string(file) + " is damaged (defaults kept): root is not a map");
            return;
        }
        fromCbor(v.value(), target, part.report, path);
    };

    // project.cbor first (it is small), then the scenes/racks, each into its own Scene, on up to `threads` threads.
    std::array<Part, 1 + base::kScenes> parts {};
    std::array<bool, base::kScenes> legacyScenes {};
    load(kProjectChunk, kProjectSchema, "", *out.project, parts[0]);
    // Schema 1 kept SWING as 50–75 (50 = straight, the default, so never stored): now the shown 0–75.
    if (const auto* e = m.find(kProjectChunk); e != nullptr && e->schema < 2 && out.project->settings.swing > 0)
        out.project->settings.swing = std::max(0, 2 * (out.project->settings.swing - 50));
    std::atomic<int> next {0};
    const auto work = [&]
    {
        for (int s; (s = next.fetch_add(1)) < base::kScenes;)
        {
            const auto rackFile = rackChunkName(s);
            const auto sceneFile = sceneChunkName(s);
            const std::string& chosen = m.find(rackFile) != nullptr ? rackFile : sceneFile;
            if (const auto* e = m.find(chosen); e != nullptr && e->schema < 2)
                legacyScenes[static_cast<std::size_t>(s)] = true;
            load(chosen, kSceneSchema, "scenes[" + std::to_string(s) + "]",
                 out.project->scenes[static_cast<std::size_t>(s)], parts[static_cast<std::size_t>(s) + 1]);
        }
    };
    const int threads = std::clamp(options.threads > 0 ? options.threads : base::os::coreCount(), 1, 4);
    std::vector<base::os::Thread> helpers;
    for (int i = 1; i < threads; ++i)
        if (auto t = base::os::Thread::start({.name = "open"}, work))
            helpers.push_back(std::move(t.value()));
    work();
    for (auto& h : helpers)
        h.join();

    for (auto& part : parts)
    {
        if (! part.newer.empty())
            newer(part.newer);
        for (auto& w : part.report.warnings)
            if (out.report.warnings.size() < 200)
                out.report.warnings.push_back(std::move(w));
        out.report.unknownFields += part.report.unknownFields;
    }
    migrateLegacyBundle(*out.project, legacyScenes, out.report);
    sanitizeProject(*out.project, out.report);
    return out;
}
} // namespace services::store
