#include "services/plugin/ZynthianPathResolver.h"

#include "ProjectIdentity.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <system_error>

#ifndef _WIN32
#include <climits>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace services::plugin
{
namespace
{
namespace fs = std::filesystem;

constexpr std::string_view kZynDataPrefix = "/zynthian/zynthian-data";
constexpr std::string_view kZynMyDataPrefix = "/zynthian/zynthian-my-data";
constexpr std::string_view kZynRootPrefix = "/zynthian";
constexpr std::string_view kFileScheme = "file://";

bool hasNul(std::string_view s) noexcept
{
    return s.find('\0') != std::string_view::npos;
}

std::string normalizeSlashes(std::string_view s)
{
    std::string out(s);
    std::replace(out.begin(), out.end(), '\\', '/');
    return out;
}

bool hasTraversalComponent(std::string_view s)
{
    const std::string norm = normalizeSlashes(s);
    std::size_t i = 0;
    while (i <= norm.size())
    {
        const std::size_t next = norm.find('/', i);
        const std::size_t len = (next == std::string::npos ? norm.size() : next) - i;
        const std::string_view seg(norm.data() + i, len);
        if (seg == "..")
            return true;
        if (next == std::string::npos)
            break;
        i = next + 1;
    }
    return false;
}

bool hasEncodedTraversal(std::string_view s)
{
    for (std::size_t i = 0; i + 2 < s.size(); ++i)
    {
        if (s[i] != '%')
            continue;
        const auto a = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i + 1])));
        const auto b = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i + 2])));
        if ((a == '0' && b == '0') || (a == '2' && (b == 'e' || b == 'f')) || (a == '5' && b == 'c'))
            return true;
    }
    return false;
}

core::Result<std::string> stripFileScheme(std::string_view raw)
{
    if (raw.substr(0, kFileScheme.size()) != kFileScheme)
        return std::string(raw);
    if (hasEncodedTraversal(raw))
        return core::Result<std::string>::failure("Rejected encoded traversal in file URI", std::string(raw));
    std::string_view rest = raw.substr(kFileScheme.size());
    if (rest.substr(0, 10) == "localhost/")
        rest.remove_prefix(9);
    else if (! rest.empty() && rest.front() != '/')
        return core::Result<std::string>::failure("Rejected non-local file URI host", std::string(raw));
    return std::string(rest);
}

bool startsWithPathPrefix(std::string_view path, std::string_view prefix) noexcept
{
    if (path == prefix)
        return true;
    return path.size() > prefix.size() && path.substr(0, prefix.size()) == prefix && path[prefix.size()] == '/';
}

std::string joinSubpath(std::string_view root, std::string_view sub)
{
    while (! sub.empty() && sub.front() == '/')
        sub.remove_prefix(1);
    if (sub.empty())
        return std::string(root);
    fs::path p(root);
    p /= fs::path(sub);
    return p.lexically_normal().generic_string();
}

bool isComponentPrefix(const fs::path& prefix, const fs::path& full)
{
    auto pit = prefix.begin();
    auto fit = full.begin();
    for (; pit != prefix.end(); ++pit, ++fit)
    {
        if (fit == full.end() || *pit != *fit)
            return false;
    }
    return true;
}

core::Result<fs::path> resolveCanonical(const fs::path& target, bool allowMissingLeaf)
{
    std::error_code ec;
    const fs::path norm = target.lexically_normal();
    if (norm.empty())
        return core::Result<fs::path>::failure("Empty path after normalization");

    // Detect any symlink along the path up to target (including dangling symlinks).
    fs::path probe;
    for (const auto& part : norm)
    {
        probe /= part;
        const fs::file_status st = fs::symlink_status(probe, ec);
        if (! ec && st.type() == fs::file_type::symlink)
        {
#ifndef _WIN32
            char buf[PATH_MAX];
            if (::realpath(probe.c_str(), buf) == nullptr)
                return core::Result<fs::path>::failure("Unresolvable or dangling symlink rejected",
                                                       probe.generic_string());
#else
            const fs::path resolvedLink = fs::canonical(probe, ec);
            if (ec)
                return core::Result<fs::path>::failure("Unresolvable or dangling symlink rejected",
                                                       probe.generic_string());
#endif
        }
    }

#ifndef _WIN32
    if (fs::exists(norm, ec))
    {
        char buf[PATH_MAX];
        if (::realpath(norm.c_str(), buf) == nullptr)
            return core::Result<fs::path>::failure("realpath() failed on path", norm.generic_string());
        return fs::path(buf).lexically_normal();
    }
#else
    if (fs::exists(norm, ec))
    {
        const fs::path canon = fs::canonical(norm, ec);
        if (ec)
            return core::Result<fs::path>::failure("canonical() failed on path", norm.generic_string());
        return canon.lexically_normal();
    }
#endif
    if (! allowMissingLeaf)
        return core::Result<fs::path>::failure("Target path does not exist", norm.generic_string());

    // Walk up to deepest existing ancestor and resolve it canonically, then re-append tail segments.
    fs::path cur = norm;
    std::vector<fs::path> tail;
    while (! cur.empty() && ! fs::exists(cur, ec))
    {
        if (! cur.filename().empty())
            tail.push_back(cur.filename());
        const fs::path parent = cur.parent_path();
        if (parent == cur)
            break;
        cur = parent;
    }

    fs::path base = cur;
    if (! cur.empty() && fs::exists(cur, ec))
    {
#ifndef _WIN32
        char buf[PATH_MAX];
        if (::realpath(cur.c_str(), buf) == nullptr)
            return core::Result<fs::path>::failure("realpath() failed on ancestor", cur.generic_string());
        base = fs::path(buf);
#else
        base = fs::canonical(cur, ec);
        if (ec)
            return core::Result<fs::path>::failure("canonical() failed on ancestor", cur.generic_string());
#endif
    }
    else
    {
        base = fs::weakly_canonical(norm, ec);
        if (ec)
            base = norm;
        tail.clear();
    }

    for (auto it = tail.rbegin(); it != tail.rend(); ++it)
        base /= *it;
    return base.lexically_normal();
}

std::string readEnvVar(const char* name)
{
    if (name == nullptr || *name == '\0')
        return {};
    const char* v = std::getenv(name);
    return (v != nullptr && *v != '\0') ? std::string(v) : std::string{};
}

std::vector<std::string> splitLv2Path(std::string_view raw)
{
    std::vector<std::string> out;
    if (raw.empty() || hasNul(raw))
        return out;
    std::size_t start = 0;
    while (start <= raw.size())
    {
        std::size_t end = raw.find(':', start);
        if (end == std::string_view::npos)
            end = raw.size();
        const std::string_view item = raw.substr(start, end - start);
        if (! item.empty() && ! hasTraversalComponent(item))
            out.emplace_back(fs::path(item).lexically_normal().generic_string());
        if (end == raw.size())
            break;
        start = end + 1;
    }
    return out;
}

bool isAbsoluteNormalized(const std::string& p)
{
    return fs::path(p).is_absolute();
}
} // namespace

ZynthianPathResolver::ZynthianPathResolver() : ZynthianPathResolver(fromEnvironment().config_) {}

ZynthianPathResolver::ZynthianPathResolver(Config config) : config_(std::move(config))
{
    if (! config_.zynDataDir.empty() && ! hasNul(config_.zynDataDir))
        config_.zynDataDir = fs::path(config_.zynDataDir).lexically_normal().generic_string();
    if (config_.stateDir.empty() && ! config_.zynDataDir.empty())
        config_.stateDir = joinSubpath(config_.zynDataDir, "state");
    else if (! config_.stateDir.empty() && ! hasNul(config_.stateDir))
        config_.stateDir = fs::path(config_.stateDir).lexically_normal().generic_string();
}

ZynthianPathResolver ZynthianPathResolver::fromEnvironment()
{
    Config cfg;
    const std::string prefixedVar = std::string(identity::envPrefix) + "_ZYN_DATA_DIR";
    cfg.zynDataDir = readEnvVar(prefixedVar.c_str());
    const std::string prefixedStateVar = std::string(identity::envPrefix) + "_ZYN_STATE_DIR";
    cfg.stateDir = readEnvVar(prefixedStateVar.c_str());
    cfg.lv2Paths = splitLv2Path(readEnvVar("LV2_PATH"));
    return ZynthianPathResolver(std::move(cfg));
}

core::Result<std::string> ZynthianPathResolver::jailCheck(std::string_view jailRoot, std::string_view candidatePath,
                                                          bool allowMissingLeaf)
{
    if (jailRoot.empty() || candidatePath.empty())
        return core::Result<std::string>::failure("Empty jail root or candidate path");
    if (hasNul(jailRoot) || hasNul(candidatePath))
        return core::Result<std::string>::failure("NUL byte rejected in path");
    if (hasTraversalComponent(jailRoot) || hasTraversalComponent(candidatePath))
        return core::Result<std::string>::failure("Path traversal '..' rejected", std::string(candidatePath));

    const auto rootCanon = resolveCanonical(fs::path(jailRoot), true);
    if (! rootCanon)
        return core::Result<std::string>::failure(rootCanon.error().message, rootCanon.error().detail);

    const fs::path rawCand(candidatePath);
    const fs::path joined = rawCand.is_absolute() ? rawCand : (rootCanon.value() / rawCand);
    const auto candCanon = resolveCanonical(joined, allowMissingLeaf);
    if (! candCanon)
        return core::Result<std::string>::failure(candCanon.error().message, candCanon.error().detail);

    if (! isComponentPrefix(rootCanon.value(), candCanon.value()))
        return core::Result<std::string>::failure("Path escapes authorized jail root",
                                                  candCanon.value().generic_string());

    return candCanon.value().generic_string();
}

core::Result<std::string> ZynthianPathResolver::resolve(std::string_view inputPath) const
{
    if (config_.zynDataDir.empty())
        return core::Result<std::string>::failure("Zynthian data directory is not configured");
    if (inputPath.empty())
        return core::Result<std::string>::failure("Empty path rejected");
    if (hasNul(inputPath))
        return core::Result<std::string>::failure("NUL byte rejected in path");

    auto stripped = stripFileScheme(inputPath);
    if (! stripped)
        return stripped;
    const std::string normalized = normalizeSlashes(stripped.value());
    if (hasTraversalComponent(normalized))
        return core::Result<std::string>::failure("Path traversal '..' rejected", normalized);

    std::string candidate;
    if (startsWithPathPrefix(normalized, kZynDataPrefix))
        candidate = joinSubpath(config_.zynDataDir, std::string_view(normalized).substr(kZynDataPrefix.size()));
    else if (startsWithPathPrefix(normalized, kZynMyDataPrefix))
        candidate = joinSubpath(config_.zynDataDir, std::string_view(normalized).substr(kZynMyDataPrefix.size()));
    else if (startsWithPathPrefix(normalized, kZynRootPrefix))
        candidate = joinSubpath(config_.zynDataDir, std::string_view(normalized).substr(kZynRootPrefix.size()));
    else if (! isAbsoluteNormalized(normalized))
        candidate = joinSubpath(config_.zynDataDir, normalized);
    else
        candidate = normalized;

    return jailCheck(config_.zynDataDir, candidate, true);
}

core::Result<std::string> ZynthianPathResolver::mapStatePath(std::string_view abstractPath) const
{
    if (abstractPath.empty())
        return core::Result<std::string>::failure("Empty state path rejected");
    if (hasNul(abstractPath))
        return core::Result<std::string>::failure("NUL byte rejected in state path");

    auto stripped = stripFileScheme(abstractPath);
    if (! stripped)
        return stripped;
    const std::string normalized = normalizeSlashes(stripped.value());
    if (hasTraversalComponent(normalized))
        return core::Result<std::string>::failure("State path traversal '..' rejected", normalized);

    // Zynthian data paths route through zynDataDir jail.
    if (startsWithPathPrefix(normalized, kZynDataPrefix) || startsWithPathPrefix(normalized, kZynMyDataPrefix) ||
        startsWithPathPrefix(normalized, kZynRootPrefix))
        return resolve(normalized);

    if (! config_.stateDir.empty())
    {
        if (! isAbsoluteNormalized(normalized))
            return jailCheck(config_.stateDir, joinSubpath(config_.stateDir, normalized), true);
        if (auto inState = jailCheck(config_.stateDir, normalized, true))
            return inState;
    }
    if (! config_.zynDataDir.empty() && isAbsoluteNormalized(normalized))
        return jailCheck(config_.zynDataDir, normalized, true);

    return core::Result<std::string>::failure("State path outside authorized roots", normalized);
}

core::Result<std::string> ZynthianPathResolver::makeStatePath(std::string_view relativePath) const
{
    if (config_.stateDir.empty())
        return core::Result<std::string>::failure("Zynthian state directory is not configured");
    if (relativePath.empty())
        return core::Result<std::string>::failure("Empty relative state path rejected");
    if (hasNul(relativePath))
        return core::Result<std::string>::failure("NUL byte rejected in state path");

    const std::string normalized = normalizeSlashes(relativePath);
    if (hasTraversalComponent(normalized))
        return core::Result<std::string>::failure("State path traversal '..' rejected", normalized);

    std::string candidate = normalized;
    if (isAbsoluteNormalized(normalized))
        return jailCheck(config_.stateDir, normalized, true);

    candidate = joinSubpath(config_.stateDir, normalized);
    return jailCheck(config_.stateDir, candidate, true);
}

core::Result<std::string> ZynthianPathResolver::makeAbstractPath(std::string_view hostPath) const
{
    if (hostPath.empty() || hasNul(hostPath) || hasTraversalComponent(hostPath))
        return core::Result<std::string>::failure("Invalid host path for abstract mapping");

    if (! config_.stateDir.empty())
    {
        if (auto jailedState = jailCheck(config_.stateDir, hostPath, true))
        {
            const auto rootCanon = resolveCanonical(fs::path(config_.stateDir), true);
            if (rootCanon)
            {
                const fs::path rel = fs::path(jailedState.value()).lexically_relative(rootCanon.value());
                const std::string relStr = rel.generic_string();
                if (! relStr.empty() && relStr != "." && ! hasTraversalComponent(relStr))
                    return relStr;
            }
        }
    }

    if (! config_.zynDataDir.empty())
    {
        if (auto jailedData = jailCheck(config_.zynDataDir, hostPath, true))
        {
            const auto rootCanon = resolveCanonical(fs::path(config_.zynDataDir), true);
            if (rootCanon)
            {
                const fs::path rel = fs::path(jailedData.value()).lexically_relative(rootCanon.value());
                const std::string relStr = rel.generic_string();
                if (relStr == ".")
                    return std::string(kZynDataPrefix);
                if (! relStr.empty() && ! hasTraversalComponent(relStr))
                    return std::string(kZynDataPrefix) + "/" + relStr;
            }
        }
    }

    return core::Result<std::string>::failure("Host path is outside Zynthian jail", std::string(hostPath));
}
} // namespace services::plugin
