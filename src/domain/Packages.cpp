#include "domain/Packages.h"

#include "base/os/File.h"
#include "base/Limits.h"
#include "domain/FxEdits.h"
#include "domain/ModelSlots.h"
#include "domain/Projects.h"
#include "domain/SceneOps.h"
#include "edit/Commands.h"
#include "edit/SetValue.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/store/AtomicWriter.h"

#include <algorithm>
#include <map>
#include <span>
#include <system_error>

namespace domain::packages
{
namespace
{
namespace fs = std::filesystem;
namespace sp = services::interop::sp16;

constexpr std::size_t kMaxSampleBytes = std::size_t {1} << 30;   // lint-ok: 1 GiB (a WAV's practical limit here)
constexpr std::size_t kMaxSidecarBytes = sp::kMaxWavDatBytes;
} // namespace

namespace
{
base::Result<Saved> pack(const model::Project& project, int scene, std::string_view name, const fs::path& folder,
                         std::string_view extension, const SampleFile& fileOf)
{
    using R = base::Result<Saved>;
    if (const auto why = projects::validateName(name))
        return R::failure(std::string(*why));
    // Each pool sample gets a URL of its own (two samples may share a file name: the package renames the second);
    // the file name part is what the package stores it as.
    std::map<std::string, fs::path> files; // URL → file
    std::map<std::string, std::string> urlOf; // pool id → URL (the exporter asks once per track)
    int index = 0;
    sp::ExportOptions eo;
    eo.sampleUrl = [&](const model::SampleRef& ref) -> std::optional<std::string> {
        if (const auto it = urlOf.find(ref.id); it != urlOf.end())
            return it->second;
        const auto file = fileOf ? fileOf(ref) : std::nullopt;
        std::string leaf = file ? file->filename().string() : (ref.name.empty() ? std::string("sample.wav") : ref.name);
        const std::string url = "$Int0/%Smp/" + std::to_string(index++) + "/" + leaf;
        if (file)
            files.emplace(url, *file);
        urlOf.emplace(ref.id, url);
        return url;
    };
    auto ex = sp::exportTree(project, nullptr, eo);
    if (! ex)
        return ex.error();
    Saved out;
    out.lost = ex.value().report.count(sp::Severity::Lost);
    std::optional<base::Error> readError;
    auto packed = sp::packTree(
        ex.value().tree, name,
        [&](const std::string& url) -> std::optional<sp::PackSample> {
            const auto it = files.find(url);
            std::error_code ec;
            if (it == files.end() || ! fs::is_regular_file(it->second, ec))
            {
                ++out.missing;
                return std::nullopt;
            }
            auto data = base::os::readFile(it->second.string(), kMaxSampleBytes);
            if (! data)
            {
                readError = base::Error {"Could not read " + it->second.filename().string(), data.error().detail};
                return std::nullopt;
            }
            sp::PackSample s {std::move(data.value()), std::nullopt};
            const fs::path dat = it->second.string() + ".dat";
            if (fs::is_regular_file(dat, ec))
                if (auto d = base::os::readFile(dat.string(), kMaxSidecarBytes))
                    s.sidecar = std::move(d.value());
            ++out.samples;
            return s;
        },
        scene);
    if (readError)
        return *readError;
    if (! packed)
        return packed.error();
    auto bytes = sp::writePackage(packed.value());
    if (! bytes)
        return bytes.error();
    std::error_code ec;
    fs::create_directories(folder, ec);
    out.file = folder / (std::string(name) + std::string(extension));
    // Crash-safe (FAT32): unique tmp + fsync + rename + dir sync via AtomicWriter, never a fixed ".new".
    if (auto w = services::store::AtomicWriter::writeFileAtomically(
            out.file, std::span<const std::byte>(bytes.value().data(), bytes.value().size()));
        ! w)
        return R::failure("Could not write the package", w.error().detail);
    return out;
}
} // namespace

base::Result<Saved> savePackage(const model::Project& project, std::string_view name, const fs::path& folder,
                                const SampleFile& fileOf)
{
    return pack(project, -1, name, folder, sp::kPackageExtension, fileOf);
}

base::Result<Saved> exportScene(const model::Project& project, int scene, std::string_view name, const fs::path& folder,
                                const SampleFile& fileOf)
{
    if (scene < 0 || scene >= base::kScenes)
        return base::Result<Saved>::failure("There is no such scene");
    return pack(project, scene, name, folder, sp::kScenePackExtension, fileOf);
}

bool importScene(edit::CommandBus& bus, int scene, const model::Project& imported)
{
    if (scene < 0 || scene >= base::kScenes)
        return false;
    const auto& p = bus.project();
    const auto& incoming = imported.scenes[0];
    auto group = std::make_unique<edit::CommandGroup>("IMPORT SCENE");
    auto pool = p.samples;
    for (const auto& t : incoming.tracks)
        if (! t.playback.sample.empty() && p.sample(t.playback.sample) == nullptr)
            if (const auto* ref = imported.sample(t.playback.sample);
                ref != nullptr && std::none_of(pool.begin(), pool.end(), [&](const auto& r) { return r.id == ref->id; }))
                pool.push_back(*ref);
    if (pool.size() != p.samples.size())
        group->add(edit::makeSetValue("IMPORT SCENE", samplePoolValue(), std::move(pool), edit::Coalesce::No));
    model::Scene next = incoming;
    next.bus.launchMode = p.scenes[static_cast<std::size_t>(scene)].bus.launchMode;
    int budget = base::kMaxActiveTrackChains - domain::activeTrackFxChainCount(p);
    for (const auto& track : p.scenes[static_cast<std::size_t>(scene)].tracks)
    {
        if (domain::trackHasActiveFxChain(track))
        {
            ++budget;
        }
    }
    for (auto& track : next.tracks)
    {
        if (! domain::trackHasActiveFxChain(track))
        {
            continue;
        }
        if (budget > 0)
        {
            --budget;
        }
        else
        {
            track.insertFx = {};
            track.extraInsertFx = {};
        }
    }
    for (int t = 0; t < base::kTracks; ++t)
    {
        domain::scenes::sanitizeTrackSidechains(next, t);
    }
    model::Project tmp = p;
    tmp.scenes[static_cast<std::size_t>(scene)] = next;
    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& track = next.tracks[static_cast<std::size_t>(t)];
        auto& tmpTrack = tmp.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(t)];
        for (int u = 0; u < base::kTrackChainMax; ++u)
        {
            auto& sidechain = track.chainSlot(u).sidechain;
            if (! sidechain.isActive())
            {
                continue;
            }
            const domain::ChainAddress address {domain::ChainTarget::Track, static_cast<std::uint8_t>(t),
                                                static_cast<std::uint8_t>(u)};
            if (domain::wouldCreateSidechainCycle(tmp, scene, address, sidechain))
            {
                sidechain = {};
                tmpTrack.chainSlot(u).sidechain = {};
            }
        }
    }
    if (next == p.scenes[static_cast<std::size_t>(scene)] && group->empty())
        return false;
    group->add(edit::makeExchange("IMPORT SCENE", edit::sceneSlot(base::SceneIndex {scene}),
                                  std::make_unique<model::Scene>(next)));
    bus.execute(std::move(group));
    return true;
}
} // namespace domain::packages
