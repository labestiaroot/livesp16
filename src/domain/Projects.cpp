#include "domain/Projects.h"

#include "domain/SceneOps.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/library/FileOps.h"
#include "services/store/Bundle.h"
#include "services/store/Cbor.h"
#include "services/store/ModelCodec.h"

#include "base/Sha256.h"
#include "base/os/File.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <set>
#include <system_error>

namespace domain::projects
{
namespace fs = std::filesystem;

namespace
{
// Decodes one code point; false on an invalid or overlong sequence.
bool nextCodePoint(std::string_view s, std::size_t& i, char32_t& out) noexcept
{
    const auto b = [&](std::size_t k) { return static_cast<unsigned char>(s[k]); };
    const unsigned char c = b(i);
    int extra = 0;
    char32_t cp = 0;
    if (c < 0x80)
        cp = c;
    else if ((c & 0xE0) == 0xC0)
        extra = 1, cp = c & 0x1F;
    else if ((c & 0xF0) == 0xE0)
        extra = 2, cp = c & 0x0F; // lint-ok: UTF-8 lead byte bits
    else if ((c & 0xF8) == 0xF0)
        extra = 3, cp = c & 0x07;
    else
        return false;
    if (extra > 0 && i + static_cast<std::size_t>(extra) >= s.size())
        return false; // cut short
    for (int k = 1; k <= extra; ++k)
    {
        const unsigned char cc = b(i + static_cast<std::size_t>(k));
        if ((cc & 0xC0) != 0x80)
            return false;
        cp = (cp << 6) | (cc & 0x3F);
    }
    static constexpr std::array<char32_t, 4> kMin {0, 0x80, 0x800, 0x10000};
    if (cp < kMin[static_cast<std::size_t>(extra)] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        return false;
    i += static_cast<std::size_t>(extra) + 1;
    out = cp;
    return true;
}

std::int64_t seconds(fs::file_time_type t)
{
    const auto sys = std::chrono::file_clock::to_sys(t);
    return std::chrono::duration_cast<std::chrono::seconds>(sys.time_since_epoch()).count();
}

// The encoded size of each scene at its defaults (what an untouched scene's chunk holds).
const std::array<std::size_t, base::kScenes>& defaultSceneBytes()
{
    static const auto sizes = [] {
        std::array<std::size_t, base::kScenes> out {};
        for (int s = 0; s < base::kScenes; ++s)
            out[static_cast<std::size_t>(s)] =
                services::store::cbor::encode(services::store::toCbor(scenes::defaultScene(s))).size();
        return out;
    }();
    return sizes;
}

char lower(char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
bool equalsIgnoreCase(std::string_view a, std::string_view b) noexcept
{
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return lower(x) == lower(y); });
}

// The JSON string literal at s[i] (i on its opening quote), unescaped; i moves past it. nullopt when malformed.
std::optional<std::string> jsonString(std::string_view s, std::size_t& i)
{
    if (i >= s.size() || s[i] != '"')
        return std::nullopt;
    std::string out;
    for (++i; i < s.size(); ++i)
    {
        const char c = s[i];
        if (c == '"')
        {
            ++i;
            return out;
        }
        if (c != '\\')
        {
            out += c;
            continue;
        }
        if (++i >= s.size())
            return std::nullopt;
        switch (s[i])
        {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'u':
        {
            if (i + 4 >= s.size())
                return std::nullopt;
            const auto cp = static_cast<char32_t>(std::strtoul(std::string(s.substr(i + 1, 4)).c_str(), nullptr, 16));
            i += 4;
            if (cp < 0x80)
                out += static_cast<char>(cp);
            else if (cp < 0x800)
            {
                out += static_cast<char>(0xC0 | (cp >> 6));
                out += static_cast<char>(0x80 | (cp & 0x3F));
            }
            else // lint-ok: a BMP code point (JUCE writes no surrogate pairs for file names)
            {
                out += static_cast<char>(0xE0 | (cp >> 12));
                out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                out += static_cast<char>(0x80 | (cp & 0x3F));
            }
            break;
        }
        default: out += s[i]; break; // \" \\ \/
        }
    }
    return std::nullopt;
}

// The string member `key` of the JSON object that starts at s[open] ('{'), nested objects and strings skipped.
std::string jsonMember(std::string_view s, std::size_t open, std::string_view key)
{
    int depth = 0;
    for (std::size_t i = open; i < s.size();)
    {
        const char c = s[i];
        if (c == '"')
        {
            auto name = jsonString(s, i);
            if (! name)
                return {};
            std::size_t j = i;
            while (j < s.size() && (s[j] == ' ' || s[j] == '\n' || s[j] == '\r' || s[j] == '\t'))
                ++j;
            if (depth == 1 && *name == key && j < s.size() && s[j] == ':')
            {
                for (++j; j < s.size() && (s[j] == ' ' || s[j] == '\n' || s[j] == '\r' || s[j] == '\t'); ++j)
                {
                }
                auto value = jsonString(s, j);
                return value ? *value : std::string();
            }
            continue;
        }
        if (c == '{' || c == '[')
            ++depth;
        else if ((c == '}' || c == ']') && --depth == 0)
            return {};
        ++i;
    }
    return {};
}

bool isBundle(const fs::directory_entry& e)
{
    std::error_code ec;
    return e.is_directory(ec) && e.path().extension() == kExtension && ! e.path().stem().empty() &&
           e.path().filename().string().front() != '.';
}
} // namespace

bool extensionIs(const fs::path& path, std::string_view ext)
{
    return equalsIgnoreCase(path.extension().string(), ext);
}

std::optional<V1Bundle> v1Bundle(const fs::path& bundle)
{
    std::error_code ec;
    if (fs::exists(bundle / "manifest.cbor", ec) ||
        ! (fs::is_regular_file(bundle / "project.json", ec) || fs::is_regular_file(bundle / "meta.json", ec)))
        return std::nullopt;
    V1Bundle out;
    // project.json holds everything but the steps (patterns/): a few hundred KB.
    const auto bytes = base::os::readFile((bundle / "project.json").string(), 64 << 20);
    if (! bytes)
        return out;
    const std::string_view text(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
    for (auto at = text.find("\"origin\""); at != std::string_view::npos; at = text.find("\"origin\"", at + 1))
    {
        auto i = at + 8;
        while (i < text.size() && std::string_view(" :\n\r\t").find(text[i]) != std::string_view::npos)
            ++i;
        if (i >= text.size() || text[i] != '{')
            continue;
        if (jsonMember(text, i, "format") != "sp16-prj")
            break;
        out.file = jsonMember(text, i, "file");
        out.contentId = jsonMember(text, i, "contentId");
        break;
    }
    return out;
}

std::optional<fs::path> stockSourceOf(const V1Bundle& v1, const std::vector<StockFile>& files)
{
    if (v1.file.empty())
        return std::nullopt;
    std::optional<fs::path> byName;
    for (const auto& f : files)
    {
        if (f.package || ! equalsIgnoreCase(f.path.filename().string(), v1.file))
            continue;
        if (v1.contentId.empty())
            return f.path;
        if (auto bytes = base::os::readFile(f.path.string(), 256 << 20);
            bytes && base::Sha256::contentId({bytes.value().data(), bytes.value().size()}) == v1.contentId)
            return f.path;
        if (! byName)
            byName = f.path; // re-saved on the stock firmware since the import: still that project
    }
    return byName;
}

std::optional<std::string_view> validateName(std::string_view name) noexcept
{
    if (name.empty())
        return "Enter a name";
    std::size_t i = 0, count = 0;
    char32_t last = 0;
    bool first = true;
    while (i < name.size())
    {
        char32_t c = 0;
        if (! nextCodePoint(name, i, c))
            return "A name must be valid text";
        if (first && c == U'.')
            return "A name cannot start with \".\"";
        first = false;
        if (c < 0x20 || c == 0x7F)
            return "A name cannot contain control characters";
        if (std::u32string_view(U"/\\:*?\"<>|").find(c) != std::u32string_view::npos)
            return "A name cannot contain / \\ : * ? \" < > |";
        if (++count > kMaxNameLength)
            return "A name can have at most 64 characters";
        last = c;
    }
    if (last == U' ' || last == U'.')
        return "A name cannot end with a space or \".\"";
    return std::nullopt;
}

fs::path bundleFor(const fs::path& folder, std::string_view name)
{
    return folder / (std::string(name) + std::string(kExtension));
}

int scenesWithContent(const fs::path& bundle)
{
    const auto& defaults = defaultSceneBytes();
    int n = 0;
    for (int s = 0; s < base::kScenes; ++s)
    {
        std::error_code ec;
        const auto size = fs::file_size(bundle / services::store::sceneChunkName(s), ec);
        if (! ec && size > defaults[static_cast<std::size_t>(s)])
            ++n;
    }
    return n;
}

std::vector<Info> list(const fs::path& folder)
{
    std::vector<Info> out;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
    {
        if (! isBundle(*it))
            continue;
        Info info;
        info.path = it->path();
        info.name = it->path().stem().string();
        std::error_code tec;
        auto when = fs::last_write_time(it->path() / "manifest.cbor", tec);
        if (tec)
            when = fs::last_write_time(it->path(), tec);
        info.modifiedSeconds = tec ? 0 : seconds(when);
        info.scenesWithContent = scenesWithContent(it->path());
        info.v1 = v1Bundle(it->path());
        out.push_back(std::move(info));
    }
    std::sort(out.begin(), out.end(), [](const Info& a, const Info& b) {
        return a.modifiedSeconds != b.modifiedSeconds ? a.modifiedSeconds > b.modifiedSeconds : a.name < b.name;
    });
    return out;
}

std::optional<Info> find(const fs::path& folder, std::string_view name)
{
    for (auto& i : list(folder))
        if (i.name == name)
            return i;
    return std::nullopt;
}

base::Result<fs::path> rename(const fs::path& bundle, std::string_view newName)
{
    if (const auto why = validateName(newName))
        return base::Result<fs::path>::failure(std::string(*why));
    const auto target = bundleFor(bundle.parent_path(), newName);
    std::error_code ec;
    if (target == bundle)
        return target;
    if (fs::exists(target, ec))
        return base::Result<fs::path>::failure("A project named " + std::string(newName) + " already exists");
    fs::rename(bundle, target, ec);
    if (ec)
        return base::Result<fs::path>::failure("Could not rename the project", ec.message());
    return target;
}

base::Result<fs::path> duplicate(const fs::path& bundle)
{
    std::error_code ec;
    if (! fs::is_directory(bundle, ec))
        return base::Result<fs::path>::failure("Project not found: " + bundle.stem().string());
    const auto folder = bundle.parent_path();
    const std::string stem = bundle.stem().string() + " COPY";
    auto target = bundleFor(folder, stem);
    for (int n = 2; fs::exists(target, ec); ++n)
        target = bundleFor(folder, stem + " " + std::to_string(n));
    if (validateName(target.stem().string()))
        return base::Result<fs::path>::failure("The copy's name would be too long");
    // Copied under a hidden name first, then renamed: a half-copied bundle is never listed.
    const auto staging = folder / ("." + target.filename().string() + ".copying");
    fs::remove_all(staging, ec);
    fs::copy(bundle, staging, fs::copy_options::recursive, ec);
    if (! ec)
        fs::rename(staging, target, ec);
    if (ec)
    {
        std::error_code ignore;
        fs::remove_all(staging, ignore);
        return base::Result<fs::path>::failure("Could not duplicate the project", ec.message());
    }
    return target;
}

base::Result<void> remove(const fs::path& bundle, const fs::path& trashFolder)
{
    std::error_code ec;
    if (! fs::is_directory(bundle, ec))
        return base::Result<void>::failure("Project not found: " + bundle.stem().string());
    services::library::FileOps ops(trashFolder);
    auto r = ops.trash(bundle);
    if (! r)
        return base::Result<void>::failure(r.error().message, r.error().detail);
    return {};
}

std::string modifiedText(std::int64_t when, std::int64_t now)
{
    const auto local = [](std::int64_t t) {
        const std::time_t tt = static_cast<std::time_t>(t);
        std::tm out {};
        if (const std::tm* p = std::localtime(&tt))
            out = *p;
        return out;
    };
    const std::tm w = local(when), n = local(now), y = local(now - 24 * 3600); // lint-ok: seconds per day
    const auto sameDay = [](const std::tm& a, const std::tm& b) { return a.tm_year == b.tm_year && a.tm_yday == b.tm_yday; };
    char buf[32];
    if (sameDay(w, n))
        std::strftime(buf, sizeof buf, "Today %H:%M", &w);
    else if (sameDay(w, y))
        std::strftime(buf, sizeof buf, "Yesterday %H:%M", &w);
    else
        std::strftime(buf, sizeof buf, "%d %b %Y", &w);
    return buf;
}
std::vector<StockFile> stockFiles(const fs::path& root)
{
    namespace sp = services::interop::sp16;
    std::vector<StockFile> out;
    std::set<fs::path> folders;
    std::error_code ec;
    const auto add = [&](const fs::path& p, bool package) {
        StockFile f;
        f.name = p.stem().string();
        f.path = p;
        const auto t = fs::last_write_time(p, ec);
        f.modifiedSeconds = ec ? 0 : seconds(t);
        f.package = package;
        out.push_back(std::move(f));
    };
    if (auto found = sp::findStockProjects(root))
        for (const auto& p : found.value().projects)
        {
            if (p.filename() == "data.rsm")
                continue; // the resume file: not a project of its own
            add(p, false);
            folders.insert(p.parent_path());
        }
    for (const char* disk : {"PIONEER DJ SAMPLER", ""})
        if (const auto dir = root / disk / "Projects"; fs::is_directory(dir, ec))
            folders.insert(dir);
    for (const auto& dir : folders)
        for (fs::directory_iterator it(dir, ec), end; ! ec && it != end; it.increment(ec))
        {
            const auto& p = it->path();
            const auto leaf = p.filename().string();
            if (extensionIs(p, sp::kPackageExtension) && ! leaf.starts_with(".") && it->is_regular_file(ec))
                add(p, true);
        }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.path < b.path; });
    out.erase(std::unique(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.path == b.path; }),
              out.end());
    return out;
}
} // namespace domain::projects
