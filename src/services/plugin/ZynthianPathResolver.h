// Deterministic path resolution and CWE-22 jail for Zynthian Oram data, LV2 bundles, and LV2_STATE__mapPath
// when Linux kernel lacks CONFIG_NAMESPACES (unshare -m unavailable on stock 3.0.101).
#pragma once

#include "core/util/Result.h"

#include <string>
#include <string_view>
#include <vector>

namespace services::plugin
{
class ZynthianPathResolver
{
public:
    struct Config
    {
        std::string zynDataDir{};
        std::string stateDir{};
        std::vector<std::string> lv2Paths{};
    };

    ZynthianPathResolver();
    explicit ZynthianPathResolver(Config config);

    static ZynthianPathResolver fromEnvironment();

    const std::string& zynDataDir() const noexcept { return config_.zynDataDir; }
    const std::string& stateDir() const noexcept { return config_.stateDir; }
    const std::vector<std::string>& lv2Paths() const noexcept { return config_.lv2Paths; }

    // Rewrites /zynthian/zynthian-data/... and /zynthian/... (including file:// URIs) to zynDataDir/...
    // and enforces realpath() + lexically_normal() jail containment (rejects ../ and outgoing symlinks).
    core::Result<std::string> resolve(std::string_view inputPath) const;

    // LV2_STATE__mapPath equivalent without namespaces:
    // - mapStatePath: maps an abstract/Zynthian/relative state path to a jailed host path.
    // - makeStatePath: resolves a relative state file path strictly inside stateDir (or zynDataDir/state).
    // - makeAbstractPath: converts a jailed host path back to a portable Zynthian/relative abstract path.
    core::Result<std::string> mapStatePath(std::string_view abstractPath) const;
    core::Result<std::string> makeStatePath(std::string_view relativePath) const;
    core::Result<std::string> makeAbstractPath(std::string_view hostPath) const;

    // Strict CWE-22 path jail validator: rejects NUL bytes, "..", traversal, and outgoing symlinks.
    static core::Result<std::string> jailCheck(std::string_view jailRoot, std::string_view candidatePath,
                                               bool allowMissingLeaf = true);

private:
    Config config_;
};
} // namespace services::plugin
