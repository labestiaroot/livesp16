// The host's files for plug-in state (plan §10.2), written crash-safely (write + sync a temporary, atomic rename,
// sync the folder; base/os):
//   StateStore   project state blobs named by their content (sha256 hex + ".clapstate"): the project keeps only the
//                content id, identical states are stored once, and a blob is verified against its id on read.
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
base::Result<void> writeFileAtomically(const std::string& path, std::span<const std::byte> bytes);

class StateStore
{
public:
    explicit StateStore(std::string dir) : dir_(std::move(dir)) {}
    // Stores `state` (if not stored yet); its content id ("sha256:<hex>").
    base::Result<std::string> put(std::span<const std::byte> state) const;
    base::Result<std::vector<std::byte>> get(const std::string& contentId) const;
    std::string pathOf(const std::string& contentId) const; // empty for a malformed id
    std::vector<std::string> ids() const;                   // the content ids of every state stored (in no order)
    // Saves the instance's state / restores it from a content id.
    base::Result<std::string> save(Instance& instance) const;
    base::Result<void> restore(Instance& instance, const std::string& contentId) const;

private:
    std::string dir_;
};
} // namespace plugin::clap
