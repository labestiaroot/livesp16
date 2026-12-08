#include "plugin/clap/StateFiles.h"

#include "base/Sha256.h"
#include "base/os/File.h"

#include <algorithm>
#include <filesystem>
#include <system_error>

namespace plugin::clap
{
namespace
{
namespace fs = std::filesystem;
constexpr const char* kStateExt = ".clapstate";
constexpr std::size_t kMaxState = std::size_t {64} << 20; // a plug-in state larger than this is refused

base::Result<void> ensureDir(const std::string& dir)
{
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
        return base::Result<void>::failure("Cannot create the folder", dir + ": " + ec.message());
    return {};
}
} // namespace

base::Result<void> writeFileAtomically(const std::string& path, std::span<const std::byte> bytes)
{
    const std::string tmp = path + ".tmp";
    if (auto r = base::os::writeFileSynced(tmp, bytes); ! r)
        return r;
    if (auto r = base::os::replaceFile(tmp, path); ! r)
    {
        std::error_code ec;
        fs::remove(tmp, ec);
        return r;
    }
    const auto dir = fs::path(path).parent_path().string();
    return base::os::syncDirectory(dir.empty() ? "." : dir);
}

// ---- StateStore ----
std::string StateStore::fileNameOf(const std::string& id)
{
    constexpr std::string_view kPrefix = "sha256:";
    constexpr std::size_t kHexDigits = 64;
    if (id.size() != kPrefix.size() + kHexDigits || id.compare(0, kPrefix.size(), kPrefix) != 0)
        return {};
    const std::string hex = id.substr(kPrefix.size());
    if (! std::all_of(hex.begin(), hex.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
        return {};
    return hex + kStateExt;
}

std::string StateStore::pathOf(const std::string& id) const
{
    const auto name = fileNameOf(id);
    return name.empty() ? std::string() : dir_ + "/" + name;
}

std::string StateStore::locate(const std::string& id) const
{
    const auto name = fileNameOf(id);
    if (name.empty())
        return {};
    std::error_code ec;
    if (const auto path = dir_ + "/" + name; fs::exists(path, ec))
        return path;
    for (const auto& d : readAlso_)
        if (const auto path = d + "/" + name; fs::exists(path, ec))
            return path;
    return {};
}

std::vector<std::string> StateStore::ids() const
{
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir_, ec), end; ! ec && it != end; it.increment(ec))
    {
        const auto& f = it->path();
        if (f.extension() != kStateExt)
            continue;
        const std::string id = "sha256:" + f.stem().string();
        if (! pathOf(id).empty()) // a well-formed name (a stray file is not a state)
            out.push_back(id);
    }
    return out;
}

base::Result<std::string> StateStore::put(std::span<const std::byte> state) const
{
    const std::string id = base::Sha256::contentId(state);
    const std::string path = pathOf(id);
    std::error_code ec;
    if (fs::exists(path, ec))
        return id; // stored before: same bytes by construction (get() verifies)
    if (auto r = ensureDir(dir_); ! r)
        return r.error();
    if (auto r = writeFileAtomically(path, state); ! r)
        return r.error();
    return id;
}

base::Result<std::vector<std::byte>> StateStore::get(const std::string& id) const
{
    using R = base::Result<std::vector<std::byte>>;
    if (pathOf(id).empty())
        return R::failure("The plug-in state is missing", "malformed id " + id);
    std::string path = locate(id);
    if (path.empty())
        path = pathOf(id); // for the message
    auto bytes = base::os::readFile(path, kMaxState);
    if (! bytes)
        return R::failure("The plug-in state is missing", path);
    if (base::Sha256::contentId(bytes.value()) != id)
        return R::failure("The plug-in state is damaged", path);
    return bytes;
}

base::Result<std::string> StateStore::save(Instance& inst) const
{
    auto state = inst.saveState();
    if (! state)
        return state.error();
    return put(state.value());
}

base::Result<void> StateStore::restore(Instance& inst, const std::string& id) const
{
    auto bytes = get(id);
    if (! bytes)
        return bytes.error();
    return inst.loadState(bytes.value());
}

} // namespace plugin::clap
