// The host's files for plug-in state (plan §10.2), written crash-safely (write + sync a temporary, atomic rename,
// sync the folder; base/os):
//   StateStore   project state blobs named by their content (sha256 hex + ".clapstate"): the project keeps only the
//                content id, identical states are stored once, and a blob is verified against its id on read.
//                One folder takes the writes; reads may fall through further folders (the app's session store over
//                the bundle's plugins/, app/PluginHost).
// (User presets: UserPresets.h.) Main thread (or a file worker); never real-time.
#pragma once

#include "plugin/clap/Instance.h"

#include "base/Result.h"

#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace plugin::clap
{
inline constexpr std::size_t kMaxState = 64u * 1024u * 1024u; // 64 MiB cap shared across state I/O

base::Result<void> writeFileAtomically(const std::string& path, std::span<const std::byte> bytes);

class StateStore
{
public:
    // `dir`: where put() writes (and get() reads first); `readAlso`: further stores get() reads from, in order (the
    // app's session store over the bundle's own plugins/: app/PluginHost).
    explicit StateStore(std::string dir, std::vector<std::string> readAlso = {})
        : dir_(std::move(dir)), readAlso_(std::move(readAlso))
    {
    }
    // Stores `state` (if not stored yet); its content id ("sha256:<hex>").
    base::Result<std::string> put(std::span<const std::byte> state) const;
    base::Result<std::vector<std::byte>> get(const std::string& contentId) const;
    std::string pathOf(const std::string& contentId) const; // in `dir`; empty for a malformed id
    // The first store that has the state's file (empty: none has it, or a malformed id).
    std::string locate(const std::string& contentId) const;
    static std::string fileNameOf(const std::string& contentId); // "<hex>.clapstate"; empty for a malformed id
    std::vector<std::string> ids() const;                         // the content ids of every state in `dir`
    // Saves the instance's state / restores it from a content id.
    base::Result<std::string> save(Instance& instance) const;
    base::Result<void> restore(Instance& instance, const std::string& contentId) const;

private:
    std::string dir_;
    std::vector<std::string> readAlso_;
};
} // namespace plugin::clap
