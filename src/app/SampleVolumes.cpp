#include "app/SampleVolumes.h"

#include "services/library/Locations.h"

#include <string>
#include <system_error>

namespace app
{
namespace fs = std::filesystem;
namespace lib = services::library;

namespace
{
bool isDir(const fs::path& p)
{
    std::error_code ec;
    return fs::is_directory(p, ec);
}

// `inner` is `outer` or below it (lexically, after normalising).
bool within(const fs::path& outer, const fs::path& inner)
{
    if (outer.empty() || inner.empty())
        return false;
    const auto o = outer.lexically_normal(), i = inner.lexically_normal();
    auto oi = o.begin(), ii = i.begin();
    for (; oi != o.end(); ++oi, ++ii)
    {
        if (oi->empty()) // a trailing '/'
            continue;
        if (ii == i.end() || *oi != *ii)
            return false;
    }
    return true;
}

struct Found
{
    fs::path root;
    bool sampler = false; // a sampler's Samples folder (else the whole volume)
};

Found removableRoot(const fs::path& mount)
{
    const auto stock = mount / kStockFolder / "Samples";
    if (isDir(stock))
        return {stock, true};
    const auto old = mount / kStockFolderOld / "Samples";
    if (isDir(old) && ! isDir(mount / kStockFolder))
        return {old, true};
    return {mount, false};
}

fs::path internalRoot(const fs::path& mount)
{
    const auto stock = mount / kStockFolder;
    if (isDir(stock / "Samples"))
        return stock / "Samples";
    return isDir(stock) ? stock : mount;
}
} // namespace

std::vector<lib::Location> sampleLocations(std::span<const hal::Volume> volumes, const fs::path& dataDir)
{
    std::vector<lib::Location> out;
    std::vector<std::size_t> samplers; // indexes of removable volumes shown as "Samples"
    std::vector<std::string> labels;
    for (const auto& v : volumes)
    {
        if (v.mountPoint.empty() || v.id == "data")
            continue;
        lib::Location l;
        bool sampler = false;
        std::string label;
        l.readOnly = true;
        l.removable = true;
        if (v.id == "internal")
        {
            l.alias = kInternalAlias;
            l.root = internalRoot(v.mountPoint);
            l.name = "Samples";
        }
        else
        {
            if (! v.removable)
                continue;
            label = v.label.empty() ? fs::path(v.mountPoint).filename().string() : v.label;
            const auto found = removableRoot(v.mountPoint);
            l.alias = std::string(lib::kExtPrefix) + lib::safeFileName(label);
            l.root = found.root;
            l.name = found.sampler ? "Samples" : label;
            sampler = found.sampler;
        }
        if (within(l.root, dataDir))
            continue;
        bool taken = false; // two sticks with one label: the second gets its mount's name
        for (const auto& o : out)
            taken = taken || o.alias == l.alias;
        if (taken)
            l.alias = std::string(lib::kExtPrefix) + lib::safeFileName(fs::path(v.mountPoint).filename().string() +
                                                                       "-" + std::to_string(out.size()));
        if (sampler)
        {
            samplers.push_back(out.size());
            labels.push_back(label);
        }
        out.push_back(std::move(l));
    }
    if (samplers.size() > 1) // "Samples (sda1)", "Samples (sdb1)"
        for (std::size_t i = 0; i < samplers.size(); ++i)
            out[samplers[i]].name = "Samples (" + labels[i] + ")";
    return out;
}
} // namespace app
