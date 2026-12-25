// The native project bundle (plan §11.1):
//
//   <name>.sixteen/
//     manifest.cbor            {1: format kBundleFormat (legacy on-disk tag), 2: bundle schema, 3: app version,
//                               4: [{1: chunk file, 2: chunk schema, 3: size, 4: crc32c}]}
//     project.cbor             the Project without its scenes
//     scene-01.cbor … scene-16.cbor (or rack-01.cbor … rack-16.cbor)
//     plugins/ samples/ source/ and any file a newer build added: carried over by every save, never read here
//
// Saves go through AtomicWriter (one complete bundle at every instant). A save names the dirty chunks: the others are
// hard-linked from the bundle as it is (autosave rewrites only what changed). A chunk whose schema is newer than this
// build opens the project read-only, with the reason. A chunk that fails its checksum or does not decode keeps the
// defaults for what it holds (one scene, not the project) and is reported. Worker threads only.
#pragma once

#include "base/Result.h"
#include "model/Project.h"
#include "services/store/ModelCodec.h"

#include <bitset>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace services::store
{
inline constexpr std::string_view kBundleFormat = "freesp16-bundle";
inline constexpr int kBundleSchema = 1;  // the manifest's layout
inline constexpr int kProjectSchema = 3; // project.cbor (2: SWING 0–75; 3: project-global sendFx/masterFx/extra*/routing)
inline constexpr int kSceneSchema = 2;   // scene-NN.cbor / rack-NN.cbor (2: Unified Rack/Scene with Scene::bus at tag 15)

struct Dirty
{
    bool project = true;
    std::bitset<base::kScenes> scenes = std::bitset<base::kScenes>().set();
    static Dirty all() { return {}; }
    static Dirty none() { return {false, {}}; }
};

// A folder a save rebuilds (SaveOptions::folders): its files by name, each from `source` (any path; a file of the bundle
// itself too).
struct Folder
{
    std::string name;
    std::vector<std::pair<std::string, std::filesystem::path>> files; // (file name, source)
};

struct SaveOptions
{
    Dirty dirty = Dirty::all();
    std::string appVersion = "2";
    // Files written into the bundle beside the chunks (not in the manifest): the autosave copy's header.
    std::vector<std::pair<std::string, std::vector<std::byte>>> extraFiles {};
    // Folders of the bundle a save rebuilds (plugins/: the states the project names, app/PluginHost): each one holds
    // exactly its files afterwards, linked or copied from where they are; nothing else of it is carried over.
    std::vector<Folder> folders {};
};

struct OpenedProject
{
    std::unique_ptr<model::Project> project;
    DecodeReport report;
    bool readOnly = false;      // a chunk is newer than this build: saving would lose what it does not understand
    std::string readOnlyReason; // for the user
    std::vector<std::string> recovery; // what start-of-open recovery did (an interrupted save finished)
};

std::string sceneChunkName(int scene); // "scene-01.cbor" … "scene-16.cbor"
std::string rackChunkName(int rack);   // "rack-01.cbor" … "rack-16.cbor"

base::Result<void> saveBundle(const model::Project& project, const std::filesystem::path& bundle,
                              const SaveOptions& options = {});
struct OpenOptions
{
    int threads = 0; // scene chunks decode on up to this many threads (0: the cores, at most 4)
};
base::Result<OpenedProject> openBundle(const std::filesystem::path& bundle, const OpenOptions& options = {});

// The CRC-32C (Castagnoli) of a chunk, as the manifest stores it.
std::uint32_t crc32c(std::span<const std::byte> bytes) noexcept;
} // namespace services::store
