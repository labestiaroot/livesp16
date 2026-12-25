// The BROWSE folder tree, listings and search (SampleLibrary.h).
#include "services/library/SampleLibrary.h"

#include "base/os/File.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/library/AudioFile.h"

#include <algorithm>
#include <cctype>
#include <memory>
#include <set>
#include <system_error>

namespace services::library
{
namespace fs = std::filesystem;

namespace
{
const Location* findIn(const std::vector<Location>& locations, std::string_view alias) noexcept
{
    for (const auto& l : locations)
        if (l.alias == alias)
            return &l;
    return nullptr;
}

std::string displayName(const Location& l)
{
    if (! l.name.empty())
        return l.name;
    if (l.alias == kLibPrefix)
        return "Library";
    const std::string_view a = l.alias;
    return std::string(a.substr(0, kExtPrefix.size()) == kExtPrefix ? a.substr(kExtPrefix.size()) : a);
}

// "$Lib/Samples/x" → ("$Lib", "Samples/x"); a rest with "..", "." or an empty component is refused.
std::optional<std::pair<std::string, std::string>> splitAlias(std::string_view aliasPath)
{
    const auto slash = aliasPath.find('/');
    const std::string_view alias = aliasPath.substr(0, slash);
    const std::string_view rest = slash == std::string_view::npos ? std::string_view() : aliasPath.substr(slash + 1);
    if (alias.empty() || alias.front() != '$' || (slash != std::string_view::npos && ! safeRelativePath(rest)))
        return std::nullopt;
    return std::make_pair(std::string(alias), std::string(rest));
}

fs::path below(const fs::path& root, const std::string& rest)
{
    return rest.empty() ? root : root / fs::path(rest).lexically_normal();
}

bool endsWithNoCase(std::string_view s, std::string_view suffix) noexcept
{
    if (s.size() < suffix.size())
        return false;
    for (std::size_t i = 0; i < suffix.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(s[s.size() - suffix.size() + i])) !=
            std::tolower(static_cast<unsigned char>(suffix[i])))
            return false;
    return true;
}

bool containsNoCase(std::string_view hay, std::string_view needle) noexcept
{
    return std::search(hay.begin(), hay.end(), needle.begin(), needle.end(), [](char a, char b) {
               return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
           }) != hay.end();
}

std::string_view trim(std::string_view s) noexcept
{
    while (! s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
        s.remove_prefix(1);
    while (! s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.remove_suffix(1);
    return s;
}

struct DirItem
{
    std::string name;
    bool folder;
};

// The visible files and folders of a folder; a linked folder is not followed, a linked file is.
std::vector<DirItem> readFolder(const fs::path& folder)
{
    std::vector<DirItem> out;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
    {
        std::string name = it->path().filename().string();
        if (name.empty() || name.front() == '.') // LIB-003 (also macOS metadata)
            continue;
        std::error_code e2;
        const bool link = it->is_symlink(e2);
        const bool dir = ! link && it->is_directory(e2);
        const bool file = ! dir && it->is_regular_file(e2);
        if (dir || file)
            out.push_back({std::move(name), dir});
    }
    return out;
}

fs::path canonicalOr(const fs::path& p)
{
    std::error_code ec;
    auto c = fs::weakly_canonical(p, ec);
    return ec ? p.lexically_normal() : c;
}

bool within(const fs::path& file, const fs::path& root)
{
    if (root.empty())
        return false;
    auto f = file.begin();
    for (auto r = root.begin(); r != root.end(); ++r, ++f)
    {
        if (r->empty() && std::next(r) == root.end())
            break;
        if (f == file.end() || *f != *r)
            return false;
    }
    return true;
}

Entry fileEntry(const fs::path& f, const fs::path& root, std::string aliasPath, bool removable, bool maySidecar)
{
    Entry e;
    e.name = f.filename().string();
    e.file = f;
    e.aliasPath = std::move(aliasPath);
    e.removable = removable;
    if (auto info = probeAudioFile(f))
    {
        e.frames = info.value().frames;
        e.channels = info.value().channels;
        e.rate = info.value().sampleRate;
    }
    else
        e.readable = false;
    if (maySidecar)
    {
        const fs::path dat(f.string() + ".dat");
        std::error_code datEc;
        const auto datStatus = fs::symlink_status(dat, datEc);
        if (! datEc && ! fs::is_symlink(datStatus) && fs::is_regular_file(datStatus) &&
            within(canonicalOr(dat), canonicalOr(root)))
            if (auto bytes = base::os::readFile(dat.string(), interop::sp16::kMaxWavDatBytes + 1))
                if (auto parsed = interop::sp16::parseWavDat(bytes.value()))
                {
                    e.bpm = std::max(0.0, parsed.value().bpm);
                    e.bars = std::max(0.0, parsed.value().bar);
                }
    }
    return e;
}

Entry folderEntry(std::string name, fs::path file, std::string aliasPath, bool removable)
{
    Entry e;
    e.name = std::move(name);
    e.folder = true;
    e.file = std::move(file);
    e.aliasPath = std::move(aliasPath);
    e.removable = removable;
    return e;
}

std::vector<Entry> listFolder(const fs::path& folder, const fs::path& root, const std::string& aliasPath,
                              bool removable, SortOrder sort)
{
    std::vector<Entry> out;
    std::vector<std::string> audio;
    std::set<std::string> sidecars; // "<sample>" of each "<sample>.dat": no lookup for the common no-sidecar case
    for (auto& item : readFolder(folder))
    {
        if (item.folder)
            out.push_back(folderEntry(item.name, folder / item.name, aliasPath + "/" + item.name, removable));
        else if (isAudioFileName(item.name)) // LIB-010: non-audio files are not listed
            audio.push_back(std::move(item.name));
        else if (endsWithNoCase(item.name, ".dat"))
            sidecars.insert(item.name.substr(0, item.name.size() - 4));
    }
    out.reserve(out.size() + audio.size());
    for (const auto& name : audio)
        out.push_back(fileEntry(folder / name, root, aliasPath + "/" + name, removable, sidecars.count(name) != 0));
    sortEntries(out, sort);
    return out;
}

void searchFolder(const fs::path& folder, const fs::path& root, const std::string& aliasPath, bool removable,
                  std::string_view text, std::vector<Entry>& out, std::size_t maxResults, int depth)
{
    if (depth > SampleLibrary::kMaxSearchDepth)
        return;
    for (const auto& item : readFolder(folder))
    {
        if (out.size() >= maxResults)
            return;
        if (item.folder)
            searchFolder(folder / item.name, root, aliasPath + "/" + item.name, removable, text, out, maxResults,
                         depth + 1);
        else if (isAudioFileName(item.name) && containsNoCase(item.name, text))
            out.push_back(fileEntry(folder / item.name, root, aliasPath + "/" + item.name, removable, true));
    }
}

bool isDir(const fs::path& p)
{
    std::error_code ec;
    return fs::is_directory(p, ec);
}
} // namespace

int compareNatural(std::string_view a, std::string_view b) noexcept
{
    std::size_t i = 0, j = 0;
    while (i < a.size() && j < b.size())
    {
        const auto ca = static_cast<unsigned char>(a[i]), cb = static_cast<unsigned char>(b[j]);
        if (std::isdigit(ca) && std::isdigit(cb))
        {
            std::size_t ie = i, je = j;
            while (ie < a.size() && a[ie] == '0')
                ++ie;
            while (je < b.size() && b[je] == '0')
                ++je;
            std::size_t ia = ie, jb = je;
            while (ia < a.size() && std::isdigit(static_cast<unsigned char>(a[ia])))
                ++ia;
            while (jb < b.size() && std::isdigit(static_cast<unsigned char>(b[jb])))
                ++jb;
            if (ia - ie != jb - je) // more significant digits = larger
                return ia - ie < jb - je ? -1 : 1;
            if (const int c = a.substr(ie, ia - ie).compare(b.substr(je, jb - je)); c != 0)
                return c;
            i = ia, j = jb;
            continue;
        }
        const int la = std::tolower(ca), lb = std::tolower(cb);
        if (la != lb)
            return la < lb ? -1 : 1;
        ++i, ++j;
    }
    if (i < a.size() || j < b.size())
        return i < a.size() ? 1 : -1;
    return a.compare(b); // equal without case / leading zeros: a stable, total order
}

void sortEntries(std::vector<Entry>& entries, SortOrder sort)
{
    std::stable_sort(entries.begin(), entries.end(), [sort](const Entry& a, const Entry& b) {
        if (a.folder != b.folder)
            return a.folder;
        const int c = compareNatural(a.name, b.name);
        return sort == SortOrder::AToZ ? c < 0 : c > 0;
    });
}

base::Result<void> SampleLibrary::setRoot(const fs::path& root)
{
    for (const char* sub : kLayout)
    {
        std::error_code ec;
        fs::create_directories(root / sub, ec);
        if (! isDir(root / sub))
            return base::Error {"Cannot create the library folder", (root / sub).string()};
    }
    root_ = root;
    addLocation({std::string(kLibPrefix), root, {}, false, false});
    return {};
}

void SampleLibrary::addLocation(Location l)
{
    for (auto& existing : locations_)
        if (existing.alias == l.alias)
        {
            existing = std::move(l);
            return;
        }
    locations_.push_back(std::move(l));
}

void SampleLibrary::removeLocation(std::string_view alias)
{
    std::erase_if(locations_, [alias](const Location& l) { return l.alias == alias; });
}

bool SampleLibrary::setRemovable(std::vector<Location> volumes)
{
    std::vector<Location> next;
    for (const auto& l : locations_)
        if (! l.removable)
            next.push_back(l);
    for (auto& v : volumes)
        if (findIn(next, v.alias) == nullptr)
        {
            v.removable = true;
            next.push_back(std::move(v));
        }
    const bool same = next.size() == locations_.size() &&
                      std::equal(next.begin(), next.end(), locations_.begin(), [](const Location& a, const Location& b) {
                          return a.alias == b.alias && a.root == b.root && a.removable == b.removable &&
                                 a.readOnly == b.readOnly;
                      });
    locations_ = std::move(next);
    return ! same;
}

const Location* SampleLibrary::findLocation(std::string_view alias) const noexcept
{
    return findIn(locations_, alias);
}

std::optional<fs::path> SampleLibrary::resolve(std::string_view aliasPath) const
{
    const auto split = splitAlias(aliasPath);
    if (! split)
        return std::nullopt;
    const Location* l = findLocation(split->first);
    if (l == nullptr)
        return std::nullopt;
    return below(l->root, split->second);
}

std::optional<std::string> SampleLibrary::aliasPathOf(const fs::path& f) const
{
    SampleRoots r;
    for (const auto& l : locations_)
        if (l.alias == kLibPrefix)
            r.library = l.root;
        else if (std::string_view(l.alias).substr(0, kExtPrefix.size()) == kExtPrefix)
            r.externals[l.alias.substr(kExtPrefix.size())] = l.root;
    const std::string p = modelPathOf(f, r);
    if (p.empty() || p.front() != '$')
        return std::nullopt;
    return p;
}

SampleRoots SampleLibrary::roots() const
{
    SampleRoots r;
    r.library = root_;
    for (const auto& l : locations_)
        if (std::string_view(l.alias).substr(0, kExtPrefix.size()) == kExtPrefix)
            r.externals[l.alias.substr(kExtPrefix.size())] = l.root;
    return r;
}

bool SampleLibrary::isReadOnly(const fs::path& f) const
{
    for (const auto& l : locations_)
        if (l.readOnly && ! l.root.empty())
        {
            const auto rel = f.lexically_normal().lexically_relative(l.root.lexically_normal());
            if (! rel.empty() && *rel.begin() != "..")
                return true;
        }
    return false;
}

std::vector<Entry> SampleLibrary::listIn(const std::vector<Location>& locations, std::string_view aliasPath,
                                         SortOrder sort)
{
    std::vector<Entry> out;
    if (aliasPath.empty())
    {
        for (const auto& l : locations) // locations keep their order: library first
            out.push_back(folderEntry(displayName(l), l.root, l.alias, l.removable));
        return out;
    }
    const auto split = splitAlias(aliasPath);
    if (! split)
        return out;
    const Location* l = findIn(locations, split->first);
    if (l == nullptr)
        return out;
    if (l->alias == kLibPrefix && split->second.empty()) // only the audio folders of the library root
    {
        for (const char* sub : kAudioFolders)
            if (isDir(l->root / sub))
                out.push_back(folderEntry(sub, l->root / sub, std::string(aliasPath) + "/" + sub, false));
        return out;
    }
    const fs::path folder = below(l->root, split->second);
    if (! isDir(folder))
        return out;
    return listFolder(folder, l->root, std::string(aliasPath), l->removable, sort);
}

std::vector<Entry> SampleLibrary::searchIn(const std::vector<Location>& locations, std::string_view text,
                                           std::size_t maxResults)
{
    std::vector<Entry> out;
    text = trim(text);
    if (text.empty())
        return out;
    for (const auto& l : locations)
    {
        if (l.alias == kLibPrefix)
        {
            for (const char* sub : kAudioFolders)
                if (isDir(l.root / sub))
                    searchFolder(l.root / sub, l.root, l.alias + "/" + sub, l.removable, text, out, maxResults, 0);
        }
        else if (isDir(l.root))
            searchFolder(l.root, l.root, l.alias, l.removable, text, out, maxResults, 0);
    }
    sortEntries(out, SortOrder::AToZ);
    return out;
}

void SampleLibrary::list(std::string aliasPath, SortOrder sort, std::function<void(std::vector<Entry>)> done)
{
    if (! done)
        return; // cancelled: no completion to deliver, skip the worker job entirely
    auto result = std::make_shared<std::vector<Entry>>();
    workers_.run([locations = locations_, aliasPath = std::move(aliasPath), sort,
                  result] { *result = listIn(locations, aliasPath, sort); },
                 [done = std::move(done), result] {
                     if (done)
                         done(std::move(*result));
                 });
}

void SampleLibrary::search(std::string text, std::function<void(std::vector<Entry>)> done)
{
    if (! done)
        return; // cancelled: no completion to deliver, skip the worker job entirely
    auto result = std::make_shared<std::vector<Entry>>();
    workers_.run([locations = locations_, text = std::move(text),
                  result] { *result = searchIn(locations, text, kMaxSearchResults); },
                 [done = std::move(done), result] {
                     if (done)
                         done(std::move(*result));
                 });
}
} // namespace services::library
