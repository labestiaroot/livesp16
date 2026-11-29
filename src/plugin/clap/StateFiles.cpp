#include "plugin/clap/StateFiles.h"

#include "base/Sha256.h"
#include "base/os/File.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <system_error>

namespace plugin::clap
{
namespace
{
namespace fs = std::filesystem;
constexpr const char* kStateExt = ".clapstate";
constexpr char kPresetMagic[8] = {'S', 'P', '1', '6', 'P', 'R', 'S', 'T'};
constexpr std::uint32_t kPresetVersion = 1;
constexpr std::size_t kMaxState = std::size_t {64} << 20; // a plug-in state larger than this is refused

void putU32(std::vector<std::byte>& b, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i)
        b.push_back(static_cast<std::byte>((v >> (8 * i)) & 0xffu));
}
bool getU32(std::span<const std::byte> b, std::size_t& at, std::uint32_t& v)
{
    if (b.size() < at + 4)
        return false;
    v = 0;
    for (int i = 0; i < 4; ++i)
        v |= static_cast<std::uint32_t>(b[at + static_cast<std::size_t>(i)]) << (8 * i);
    at += 4;
    return true;
}

base::Result<void> ensureDir(const std::string& dir)
{
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
        return base::Result<void>::failure("Cannot create the folder", dir + ": " + ec.message());
    return {};
}

// A file-name form of a preset name: letters, digits, space, - and _ kept, everything else as _XX.
std::string fileName(const std::string& name)
{
    std::string out;
    for (unsigned char c : name)
    {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '-')
            out += static_cast<char>(c);
        else
        {
            out += '_';
            out += "0123456789abcdef"[c >> 4];
            out += "0123456789abcdef"[c % 0x10];
        }
    }
    return out;
}
int hexDigit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}
std::string nameOf(const std::string& file)
{
    std::string out;
    for (std::size_t i = 0; i < file.size(); ++i)
    {
        const int hi = file[i] == '_' && i + 2 < file.size() ? hexDigit(file[i + 1]) : -1;
        const int lo = hi >= 0 ? hexDigit(file[i + 2]) : -1;
        if (lo >= 0)
        {
            out += static_cast<char>(hi * 0x10 + lo);
            i += 2;
        }
        else
            out += file[i];
    }
    return out;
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
std::string StateStore::pathOf(const std::string& id) const
{
    constexpr std::string_view kPrefix = "sha256:";
    constexpr std::size_t kHexDigits = 64;
    if (id.size() != kPrefix.size() + kHexDigits || id.compare(0, kPrefix.size(), kPrefix) != 0)
        return {};
    const std::string hex = id.substr(kPrefix.size());
    if (! std::all_of(hex.begin(), hex.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
        return {};
    return dir_ + "/" + hex + kStateExt;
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
    const std::string path = pathOf(id);
    if (path.empty())
        return R::failure("The plug-in state is missing", "malformed id " + id);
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

// ---- UserPresets ----
std::string UserPresets::pathOf(const std::string& name) const { return dir_ + "/" + fileName(name) + kExtension; }

base::Result<std::string> UserPresets::save(Instance& inst, const std::string& name) const
{
    if (name.empty() || name.size() > kMaxName)
        return base::Result<std::string>::failure("Choose a preset name", name);
    auto state = inst.saveState();
    if (! state)
        return state.error();
    std::vector<std::byte> b;
    for (char c : kPresetMagic)
        b.push_back(static_cast<std::byte>(c));
    putU32(b, kPresetVersion);
    putU32(b, static_cast<std::uint32_t>(pluginId_.size()));
    for (char c : pluginId_)
        b.push_back(static_cast<std::byte>(c));
    putU32(b, static_cast<std::uint32_t>(state.value().size()));
    b.insert(b.end(), state.value().begin(), state.value().end());
    if (auto r = ensureDir(dir_); ! r)
        return r.error();
    const std::string path = pathOf(name);
    if (auto r = writeFileAtomically(path, b); ! r)
        return r.error();
    return path;
}

base::Result<void> UserPresets::load(Instance& inst, const std::string& name) const
{
    using R = base::Result<void>;
    auto bytes = base::os::readFile(pathOf(name), kMaxState);
    if (! bytes)
        return R::failure("The preset is missing", pathOf(name));
    const auto& b = bytes.value();
    std::size_t at = sizeof kPresetMagic;
    std::uint32_t version = 0, idLen = 0, stateLen = 0;
    if (b.size() < at || std::memcmp(b.data(), kPresetMagic, sizeof kPresetMagic) != 0 || ! getU32(b, at, version) ||
        version != kPresetVersion || ! getU32(b, at, idLen) || b.size() < at + idLen)
        return R::failure("The preset is damaged", pathOf(name));
    const std::string id(reinterpret_cast<const char*>(b.data()) + at, idLen);
    at += idLen;
    if (id != pluginId_)
        return R::failure("The preset is for another plug-in", id);
    if (! getU32(b, at, stateLen) || b.size() != at + stateLen)
        return R::failure("The preset is damaged", pathOf(name));
    return inst.loadState(std::span<const std::byte>(b).subspan(at));
}

base::Result<void> UserPresets::remove(const std::string& name) const
{
    std::error_code ec;
    if (! fs::remove(pathOf(name), ec))
        return base::Result<void>::failure("The preset is missing", pathOf(name));
    return {};
}

std::vector<std::string> UserPresets::list() const
{
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir_, ec), end; ! ec && it != end; it.increment(ec))
        if (it->path().extension() == kExtension)
            out.push_back(nameOf(it->path().stem().string()));
    std::sort(out.begin(), out.end());
    return out;
}
} // namespace plugin::clap
