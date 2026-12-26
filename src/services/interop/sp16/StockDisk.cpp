#include "services/interop/sp16/StockDisk.h"

#include "base/os/File.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <string_view>
#include <system_error>
#include <utility>

namespace services::interop::sp16
{
namespace
{
constexpr std::array<std::string_view, 2> kDiskRootNames {"PIONEER DJ SAMPLER", "TORAIZ"}; // manual p.41

// The folders a path alias stands for, tried in order. %Smp: observed (every sample of a real project). %Tmp: not
// documented; where the unit keeps unsaved recordings is a guess (plan §17).
struct Alias
{
    std::string_view alias;
    std::array<std::string_view, 4> dirs;
    int count;
    Evidence evidence;
};
constexpr Alias kAliases[] = {
    {"%Smp", {"Samples", "", "", ""}, 1, Evidence::Observed},
    {"%Tmp", {"Samples", "Samples/Tmp", "Tmp", ""}, 4, Evidence::Assumed},
};

std::string lower(std::string_view s)
{
    std::string out(s);
    for (auto& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool iequals(std::string_view a, std::string_view b) { return lower(a) == lower(b); }

// One path component the disk may hold: not empty, not "." or "..", no separator or NUL.
bool safeComponent(std::string_view c)
{
    return ! c.empty() && c != "." && c != ".." && c.find('\\') == std::string_view::npos &&
           c.find('\0') == std::string_view::npos;
}

std::vector<std::string> split(std::string_view s)
{
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i <= s.size())
    {
        const auto j = std::min(s.find('/', i), s.size());
        if (j > i)
            out.emplace_back(s.substr(i, j - i));
        i = j + 1;
    }
    return out;
}

// `file` (canonical) lies inside `root` (canonical): a symbolic link on the disk does not lead off it.
bool within(const fs::path& file, const fs::path& root)
{
    if (root.empty())
        return false;
    auto f = file.begin();
    for (auto r = root.begin(); r != root.end(); ++r, ++f)
    {
        if (r->empty() && std::next(r) == root.end())
            break; // a trailing separator
        if (f == file.end() || *f != *r)
            return false;
    }
    return true;
}

fs::path canonicalOr(const fs::path& p)
{
    std::error_code ec;
    auto c = fs::weakly_canonical(p, ec);
    return ec ? p.lexically_normal() : c;
}

bool isFile(const fs::path& p)
{
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

bool isAudio(const fs::path& p)
{
    const auto e = lower(p.extension().string());
    return e == ".wav" || e == ".aif" || e == ".aiff";
}
} // namespace

Result<WavDat> parseWavDat(std::span<const std::byte> bytes)
{
    if (bytes.size() > kMaxWavDatBytes)
        return Result<WavDat>::failure("sample sidecar larger than 64 KB");
    Limits limits;
    limits.maxDepth = 4;
    limits.maxChildren = 256;
    limits.maxString = 4096;
    limits.maxInflated = kMaxWavDatBytes;
    auto tree = decodeTree(bytes, limits);
    if (! tree)
        return tree.error();
    const auto& n = tree.value();
    if (splitSuffix(n.type).first != "SampleAdjunctData")
        return Result<WavDat>::failure("not a sample sidecar (root " + n.type + ")");
    WavDat w;
    if (const auto* v = n.prop("bar"); v != nullptr && v->isNumber())
        w.bar = v->number();
    if (const auto* v = n.prop("bpm"); v != nullptr && v->isNumber())
        w.bpm = v->number();
    if (const auto* v = n.prop("sampleNum"); v != nullptr && (v->t == Var::T::Int || v->t == Var::T::Int64))
        w.sampleNum = v->i;
    return w;
}

fs::path inferDiskRoot(const fs::path& file)
{
    for (auto d = file.parent_path(); ! d.empty() && d != d.parent_path(); d = d.parent_path())
        for (const auto name : kDiskRootNames)
            if (iequals(d.filename().string(), name))
                return d;
    const auto parent = file.parent_path();
    const auto folder = parent.filename().string();
    if (iequals(folder, "Projects") || iequals(folder, "System"))
        return parent.parent_path();
    return parent;
}

Result<StockProjects> findStockProjects(const fs::path& root)
{
    std::error_code ec;
    if (! fs::is_directory(root, ec))
        return Result<StockProjects>::failure("No folder at " + root.string());
    StockProjects out;
    std::size_t listed = 0;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         ! ec && it != end; it.increment(ec))
    {
        const auto name = it->path().filename().string();
        if (it->is_symlink(ec))
        {
            it.disable_recursion_pending(); // a link: not followed, not listed
            continue;
        }
        if (it->is_directory(ec))
        {
            if (name.starts_with('.') || it.depth() + 1 > kMaxProjectDepth) // its files would be deeper
                it.disable_recursion_pending();
            continue;
        }
        const bool prj = name.size() > 4 && iequals(std::string_view(name).substr(name.size() - 4), ".prj");
        const bool rsm = iequals(name, "data.rsm") && iequals(it->path().parent_path().filename().string(), "System");
        if (! (prj || rsm) || name.starts_with("._"))
            continue;
        if (listed++ >= kMaxListedProjects)
        {
            out.truncated = true;
            break;
        }
        (name.starts_with('.') ? out.hidden : out.projects).push_back(it->path());
    }
    std::sort(out.projects.begin(), out.projects.end());
    std::sort(out.hidden.begin(), out.hidden.end());
    return out;
}

StockDisk::StockDisk(StockDiskOptions options) : options_(std::move(options)) {}

std::optional<StockSample> StockDisk::locate(const std::string& url, MigrationReport& report)
{
    const std::string where = "Samples › " + url;
    const auto parts = split(url);
    if (parts.empty())
        return std::nullopt;
    std::size_t k = 0;

    // The volume: the caller's mounts for it first, then the project's disk.
    std::vector<fs::path> bases;
    if (parts[0].starts_with('$'))
    {
        bool mapped = false;
        for (const auto& v : options_.volumes)
            if (v.name == parts[0] && ! v.root.empty())
            {
                bases.push_back(v.root);
                mapped = true;
            }
        if (! mapped && parts[0] != "$Int0" && parts[0] != "$Ext0")
            report.add(Severity::Info, where, "volume " + parts[0], "", "read as the project's disk", Evidence::Assumed);
        ++k;
    }
    else
        report.add(Severity::Info, where, "no volume", "", "read as the project's disk", Evidence::Assumed);
    if (! options_.diskRoot.empty() && std::find(bases.begin(), bases.end(), options_.diskRoot) == bases.end())
        bases.push_back(options_.diskRoot);

    // The path alias.
    std::vector<std::string_view> dirs {""};
    if (k < parts.size() && parts[k].starts_with('%'))
    {
        const auto* a = std::find_if(std::begin(kAliases), std::end(kAliases),
                                     [&](const Alias& x) { return x.alias == parts[k]; });
        if (a != std::end(kAliases))
            dirs.assign(a->dirs.begin(), a->dirs.begin() + a->count);
        else
        {
            dirs = {"Samples", ""};
            report.add(Severity::Info, where, "path alias " + parts[k], "", "unknown: looked in Samples/ and the disk root",
                       Evidence::Assumed);
        }
        ++k;
    }

    fs::path rest;
    for (std::size_t j = k; j < parts.size(); ++j)
    {
        if (! safeComponent(parts[j]))
        {
            report.add(Severity::Lost, where, "string \"" + url + "\"", "", "sample path leaves the disk (refused)",
                       Evidence::Documented);
            return std::nullopt;
        }
        rest /= parts[j];
    }
    if (rest.empty() || bases.empty())
        return std::nullopt;

    std::optional<StockSample> hit;
    fs::path hitRoot;
    for (const auto& root : bases)
    {
        for (const auto d : dirs)
        {
            fs::path f = root;
            for (const auto& c : split(d))
                f /= c;
            f /= rest;
            if (! isFile(f))
                continue;
            if (! within(canonicalOr(f), canonicalOr(root)))
            {
                report.add(Severity::Lost, where, f.generic_string(), "", "a link that leaves the disk (refused)",
                           Evidence::Documented);
                return std::nullopt;
            }
            hit = StockSample {f, false, std::nullopt};
            hitRoot = root;
            break;
        }
        if (hit)
            break;
    }
    if (! hit && options_.searchByName)
    {
        buildIndex();
        if (const auto it = index_.find(lower(rest.filename().string())); it != index_.end())
        {
            hit = StockSample {it->second, true, std::nullopt};
            const auto cHit = canonicalOr(it->second);
            for (const auto& v : options_.volumes)
                if (! v.root.empty() && within(cHit, canonicalOr(v.root)))
                {
                    hitRoot = v.root;
                    break;
                }
            if (hitRoot.empty() && ! options_.diskRoot.empty() && within(cHit, canonicalOr(options_.diskRoot)))
                hitRoot = options_.diskRoot;
            report.add(Severity::Approx, where, "string \"" + url + "\"", it->second.generic_string(),
                       "found by file name only", Evidence::Assumed);
        }
    }
    if (! hit)
        return std::nullopt;

    const auto dat = fs::path(hit->file.string() + ".dat");
    std::error_code datEc;
    const auto datStatus = fs::symlink_status(dat, datEc);
    if (! datEc && fs::is_symlink(datStatus))
    {
        report.add(Severity::Lost, where + ".dat", dat.generic_string(), "", "a sidecar link (refused)",
                   Evidence::Documented);
    }
    else if (! datEc && fs::is_regular_file(datStatus))
    {
        if (hitRoot.empty() || ! within(canonicalOr(dat), canonicalOr(hitRoot)))
        {
            report.add(Severity::Lost, where + ".dat", dat.generic_string(), "",
                       "a sidecar that leaves the disk (refused)", Evidence::Documented);
        }
        else
        {
            auto bytes = base::os::readFile(dat.string(), kMaxWavDatBytes + 1);
            auto parsed = bytes ? parseWavDat(bytes.value()) : Result<WavDat>(bytes.error());
            if (parsed)
                hit->sidecar = parsed.value();
            else
                report.add(Severity::Info, where + ".dat", parsed.error().message, "", "unreadable sidecar (ignored)",
                           Evidence::Documented);
        }
    }
    return hit;
}

SampleResolver StockDisk::resolver()
{
    return [this](const std::string& url, MigrationReport& report) -> std::optional<model::SampleRef>
    {
        auto s = locate(url, report);
        if (! s)
            return std::nullopt;
        const auto file = canonicalOr(s->file);
        const auto key = file.generic_string();
        if (const auto it = idOfFile_.find(key); it != idOfFile_.end())
        {
            const auto& prev = found_.at(it->second);
            return model::SampleRef {it->second, canonicalOr(prev.file).generic_string(),
                                     prev.file.filename().string(), {}};
        }
        const std::string id = "sp16:" + url;
        idOfFile_.emplace(key, id);
        found_.emplace(id, *s);
        return model::SampleRef {id, key, s->file.filename().string(), {}};
    };
}

void StockDisk::buildIndex()
{
    if (indexed_)
        return;
    indexed_ = true;
    std::vector<fs::path> roots;
    for (const auto& v : options_.volumes)
        if (! v.root.empty())
            roots.push_back(v.root);
    if (! options_.diskRoot.empty())
        roots.push_back(options_.diskRoot);
    int files = 0;
    for (const auto& root : roots)
    {
        const auto croot = canonicalOr(root);
        if (std::any_of(roots.begin(), roots.end(), [&](const fs::path& o)
                        { const auto co = canonicalOr(o); return co != croot && within(croot, co); }))
            continue; // walked with the root that holds it
        std::vector<fs::path> list;
        std::error_code ec;
        fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
        for (; ! ec && it != end; it.increment(ec))
        {
            const auto& p = it->path();
            if (p.filename().string().starts_with('.'))
            {
                if (it->is_directory(ec))
                    it.disable_recursion_pending();
                continue;
            }
            if (it->is_symlink(ec))
            {
                it.disable_recursion_pending(); // not followed: a link may lead off the disk
                continue;
            }
            if (it->is_directory(ec))
            {
                if (it.depth() >= options_.indexMaxDepth)
                    it.disable_recursion_pending();
                continue;
            }
            if (++files > options_.indexMaxFiles)
                break;
            if (isAudio(p))
                list.push_back(p);
        }
        std::sort(list.begin(), list.end());
        for (const auto& f : list)
            index_.emplace(lower(f.filename().string()), f); // keeps the first of a name
        if (files > options_.indexMaxFiles)
            break;
    }
}
} // namespace services::interop::sp16
