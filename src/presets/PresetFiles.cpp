#include "presets/PresetFiles.h"

#include "base/Names.h"
#include "base/Sha256.h"
#include "base/os/File.h"
#include "base/os/Process.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <random>
#include <system_error>

namespace presets
{
namespace
{
namespace fs = std::filesystem;

constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr char kHex[] = "0123456789abcdef";
constexpr int kMaxDepth = 32; // nesting a preset file may have (it has none: anything deeper is refused)

int base64Digit(char c) noexcept
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

// A JSON string's content as juce's JSONFormatter::writeString writes it (UTF-8 kept, control characters escaped).
void appendEscaped(std::string& out, std::string_view s)
{
    for (const char ch : s)
    {
        const auto c = static_cast<unsigned char>(ch);
        switch (c)
        {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\n':
            out += "\\n";
            break;
        default:
            if (c < 0x20)
            {
                out += "\\u00";
                out += kHex[c >> 4];
                out += kHex[c % 16u];
            }
            else
                out += ch;
            break;
        }
    }
}

void appendUtf8(std::string& out, std::uint32_t cp)
{
    if (cp < 0x80)
        out += static_cast<char>(cp);
    else if (cp < 0x800)
    {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
    else if (cp < 0x10000)
    {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
    else
    {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// A small JSON reader for a preset file: the top-level object's "version", the id member and "state" (other members are
// skipped; a member given twice: the last one, as juce's parser keeps it). Strings take JSON's escapes and juce's
// \a and \' (PR #16's parser).
class Reader
{
public:
    Reader(std::string_view t, std::string_view idMember) : t_(t), idMember_(idMember) {}

    struct Member
    {
        enum class Kind : std::uint8_t
        {
            None,
            String,
            Integer,
            Other
        } kind = Kind::None;
        std::string text; // a string's value, an integer's digits
    };
    Member version, id, state;

    bool read()
    {
        ws();
        if (! take('{') || ! object(0, true))
            return false;
        ws();
        return i_ == t_.size(); // nothing after the object but white space
    }

private:
    void ws() noexcept
    {
        while (i_ < t_.size() && (t_[i_] == ' ' || t_[i_] == '\t' || t_[i_] == '\r' || t_[i_] == '\n'))
            ++i_;
    }
    bool take(char c) noexcept
    {
        if (i_ < t_.size() && t_[i_] == c)
        {
            ++i_;
            return true;
        }
        return false;
    }
    int hex() noexcept
    {
        if (i_ >= t_.size())
            return -1;
        const char c = t_[i_++];
        return c >= '0' && c <= '9'   ? c - '0'
               : c >= 'a' && c <= 'f' ? c - 'a' + 10
               : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                      : -1;
    }
    bool unit(std::uint32_t& u) noexcept
    {
        u = 0;
        for (int k = 0; k < 4; ++k)
        {
            const int d = hex();
            if (d < 0)
                return false;
            u = u * 16 + static_cast<std::uint32_t>(d);
        }
        return true;
    }
    // After the opening quote.
    bool string(std::string& out)
    {
        out.clear();
        while (i_ < t_.size())
        {
            const char c = t_[i_++];
            if (c == '"')
                return true;
            if (c == '\0')
                return false;
            if (c != '\\')
            {
                out += c;
                continue;
            }
            if (i_ >= t_.size())
                return false;
            const char e = t_[i_++];
            switch (e)
            {
            case 'a':
                out += '\a';
                break;
            case 'b':
                out += '\b';
                break;
            case 'f':
                out += '\f';
                break;
            case 'n':
                out += '\n';
                break;
            case 'r':
                out += '\r';
                break;
            case 't':
                out += '\t';
                break;
            case 'u':
            {
                std::uint32_t u = 0;
                if (! unit(u))
                    return false;
                if (u >= 0xDC00 && u <= 0xDFFF)
                    return false; // a low surrogate alone
                if (u >= 0xD800 && u <= 0xDBFF)
                {
                    std::uint32_t lo = 0;
                    if (! take('\\') || ! take('u') || ! unit(lo) || lo < 0xDC00 || lo > 0xDFFF)
                        return false;
                    u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                }
                if (u == 0)
                    return false;
                appendUtf8(out, u);
                break;
            }
            default:
                out += e;
                break; // " \ / ' (and juce keeps any other escaped character as is)
            }
        }
        return false;
    }
    bool number(std::string& digits, bool& integer)
    {
        const std::size_t from = i_;
        if (take('-'))
            integer = false; // a preset's version is never negative
        else
            integer = true;
        while (i_ < t_.size() && std::string_view("0123456789.eE+-").find(t_[i_]) != std::string_view::npos)
        {
            if (t_[i_] < '0' || t_[i_] > '9')
                integer = false;
            ++i_;
        }
        digits.assign(t_.substr(from, i_ - from));
        return i_ > from && digits != "-";
    }
    bool literal(std::string_view word) noexcept
    {
        if (t_.substr(i_, word.size()) != word)
            return false;
        i_ += word.size();
        return true;
    }
    bool value(int depth, Member* into)
    {
        ws();
        if (i_ >= t_.size())
            return false;
        Member m;
        m.kind = Member::Kind::Other;
        const char c = t_[i_];
        bool ok = false;
        if (c == '"')
        {
            ++i_;
            ok = string(m.text);
            m.kind = Member::Kind::String;
        }
        else if (c == '{')
        {
            ++i_;
            ok = object(depth + 1, false);
        }
        else if (c == '[')
        {
            ++i_;
            ok = array(depth + 1);
        }
        else if (c == '-' || (c >= '0' && c <= '9'))
        {
            bool integer = false;
            ok = number(m.text, integer);
            if (integer)
                m.kind = Member::Kind::Integer;
        }
        else
            ok = literal("true") || literal("false") || literal("null");
        if (ok && into != nullptr)
            *into = std::move(m);
        return ok;
    }
    bool array(int depth)
    {
        if (depth > kMaxDepth)
            return false;
        ws();
        if (take(']'))
            return true;
        for (;;)
        {
            if (! value(depth, nullptr))
                return false;
            ws();
            if (take(']'))
                return true;
            if (! take(','))
                return false;
        }
    }
    bool object(int depth, bool top)
    {
        if (depth > kMaxDepth)
            return false;
        ws();
        if (take('}'))
            return true;
        std::string key;
        for (;;)
        {
            ws();
            if (! take('"') || ! string(key))
                return false;
            ws();
            if (! take(':'))
                return false;
            Member* into = ! top              ? nullptr
                           : key == "version" ? &version
                           : key == idMember_ ? &id
                           : key == "state"   ? &state
                                              : nullptr;
            if (! value(depth, into))
                return false;
            ws();
            if (take('}'))
                return true;
            if (! take(','))
                return false;
        }
    }

    std::string_view t_, idMember_;
    std::size_t i_ = 0;
};

bool asciiEqualNoCase(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size())
        return false;
    for (std::size_t k = 0; k < a.size(); ++k)
    {
        auto x = static_cast<unsigned char>(a[k]), y = static_cast<unsigned char>(b[k]);
        if (x >= 'A' && x <= 'Z')
            x = static_cast<unsigned char>(x + ('a' - 'A'));
        if (y >= 'A' && y <= 'Z')
            y = static_cast<unsigned char>(y + ('a' - 'A'));
        if (x != y)
            return false;
    }
    return true;
}

// The preset name a file name holds ("" = not a preset file).
std::string_view nameOfFile(std::string_view file) noexcept
{
    if (file.size() <= PresetFiles::kPrefix.size() + PresetFiles::kExtension.size() ||
        file.substr(0, PresetFiles::kPrefix.size()) != PresetFiles::kPrefix ||
        file.substr(file.size() - PresetFiles::kExtension.size()) != PresetFiles::kExtension)
        return {};
    return file.substr(PresetFiles::kPrefix.size(),
                       file.size() - PresetFiles::kPrefix.size() - PresetFiles::kExtension.size());
}

std::string fileOf(std::string_view name)
{
    return std::string(PresetFiles::kPrefix) + std::string(name) + std::string(PresetFiles::kExtension);
}

// The existing file of `name` in `dir`: the same name, else one with the ASCII case ignored; "" = none.
std::string existingFile(const std::string& dir, std::string_view name)
{
    std::error_code ec;
    const std::string exact = fileOf(name);
    std::string fallback;
    for (fs::directory_iterator it(dir, ec), end; ! ec && it != end; it.increment(ec))
    {
        const std::string file = it->path().filename().string();
        std::error_code entryEc;
        if (file == exact && it->is_regular_file(entryEc))
            return it->path().string();
        if (fallback.empty() && asciiEqualNoCase(nameOfFile(file), name) && ! nameOfFile(file).empty() &&
            it->is_regular_file(entryEc))
            fallback = it->path().string();
    }
    return fallback;
}

// A plain family names its folder itself: nothing that could leave the root or trouble FAT.
bool plainFamily(std::string_view f) noexcept
{
    if (f.empty() || f.size() > 64 || f.front() == '.')
        return false;
    return std::all_of(f.begin(), f.end(),
                       [](char c)
                       {
                           return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                                  c == '-' || c == '_' || c == '.';
                       });
}
} // namespace

// juce::Base64::toBase64 (RFC 4648 with '=' padding), as PR #16 wrote the state.
std::string toBase64(std::span<const std::byte> bytes)
{
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3)
    {
        const std::size_t n = std::min<std::size_t>(3, bytes.size() - i);
        std::uint32_t v = 0;
        for (std::size_t k = 0; k < 3; ++k)
            v = (v << 8) | (k < n ? static_cast<std::uint32_t>(bytes[i + k]) : 0u);
        out += kBase64[(v >> 18) & 63u];
        out += kBase64[(v >> 12) & 63u];
        out += n > 1 ? kBase64[(v >> 6) & 63u] : '=';
        out += n > 2 ? kBase64[v & 63u] : '=';
    }
    return out;
}

// Whole groups of four, '=' only as the padding of the last one (what juce::Base64::convertFromBase64 takes of
// what toBase64 writes).
std::optional<std::vector<std::byte>> fromBase64(std::string_view s)
{
    if (s.empty() || s.size() % 4 != 0)
        return std::nullopt;
    std::vector<std::byte> out;
    out.reserve(s.size() / 4 * 3);
    for (std::size_t i = 0; i < s.size(); i += 4)
    {
        const bool last = i + 4 == s.size();
        const int pad = last ? (s[i + 3] == '=' ? (s[i + 2] == '=' ? 2 : 1) : 0) : 0;
        std::uint32_t v = 0;
        for (std::size_t k = 0; k < 4; ++k)
        {
            const int d = k >= 4 - static_cast<std::size_t>(pad) ? 0 : base64Digit(s[i + k]);
            if (d < 0)
                return std::nullopt;
            v = (v << 6) | static_cast<std::uint32_t>(d);
        }
        out.push_back(static_cast<std::byte>((v >> 16) & 0xffu));
        if (pad < 2)
            out.push_back(static_cast<std::byte>((v >> 8) & 0xffu));
        if (pad < 1)
            out.push_back(static_cast<std::byte>(v & 0xffu));
    }
    return out;
}

namespace
{
std::string uniqueTmpSuffix()
{
    std::random_device random;
    char hex[9];
    std::snprintf(hex, sizeof hex, "%08x", static_cast<unsigned>(random()));
    return std::string(".tmp-") + std::to_string(base::os::processId()) + "-" + hex;
}

std::string renameSourceTag(std::string_view from)
{
    std::string folded;
    folded.reserve(from.size());
    for (const char c : from)
        folded.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c);
    const auto* b = reinterpret_cast<const std::byte*>(folded.data());
    return base::Sha256::hex(base::Sha256::of({b, folded.size()})).substr(0, 16);
}
} // namespace

base::Result<void> writeAtomically(const std::string& path, std::span<const std::byte> bytes)
{
    // Unique tmp (never ends in .preset: a reader never lists it) + fsync + rename + dir sync.
    const std::string tmp = path + uniqueTmpSuffix();
    if (auto r = base::os::writeFileSynced(tmp, bytes); ! r)
    {
        std::error_code ec;
        fs::remove(tmp, ec);
        return r;
    }
    if (auto r = base::os::replaceFile(tmp, path); ! r)
    {
        std::error_code ec;
        fs::remove(tmp, ec);
        return r;
    }
    const auto dir = fs::path(path).parent_path().string();
    return base::os::syncDirectory(dir.empty() ? "." : dir);
}

std::string PresetFiles::nameError(std::string_view name)
{
    if (const auto why = base::validateName(name))
        return std::string(*why);
    if (name.size() > kMaxNameBytes) // only names of long multi-byte characters reach this
        return "The name is too long";
    return {};
}

bool PresetFiles::sameName(std::string_view a, std::string_view b) noexcept
{
    return asciiEqualNoCase(a, b);
}

std::string PresetFiles::folderOf(const std::string& family) const
{
    if (folder_ == Folder::Plain)
        return root_ + "/" + (plainFamily(family) ? family : std::string("_"));
    const auto* b = reinterpret_cast<const std::byte*>(family.data());
    return root_ + "/" + base::Sha256::hex(base::Sha256::of({b, family.size()}));
}

std::vector<std::string> PresetFiles::names(const std::string& family) const
{
    std::vector<std::string> out;
    if (root_.empty())
        return out;
    std::error_code ec;
    for (fs::directory_iterator it(folderOf(family), ec), end; ! ec && it != end; it.increment(ec))
    {
        const std::string file = it->path().filename().string();
        const auto name = nameOfFile(file);
        if (! name.empty() && nameError(name).empty() && it->is_regular_file(ec))
            out.emplace_back(name);
    }
    auto lower = [](std::string s)
    {
        for (auto& c : s)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c + ('a' - 'A'));
        return s;
    };
    std::sort(out.begin(), out.end(),
              [&](const std::string& a, const std::string& b)
              {
                  const auto la = lower(a), lb = lower(b);
                  return la != lb ? la < lb : a < b;
              });
    return out;
}

std::string PresetFiles::pathOf(const std::string& family, const std::string& name) const
{
    const std::string dir = folderOf(family);
    auto found = existingFile(dir, name);
    return found.empty() ? dir + "/" + fileOf(name) : found;
}

bool PresetFiles::exists(const std::string& family, const std::string& name) const
{
    return ! root_.empty() && nameError(name).empty() && ! existingFile(folderOf(family), name).empty();
}

base::Result<std::string> PresetFiles::read(const std::string& family, const std::string& name) const
{
    using R = base::Result<std::string>;
    if (auto why = nameError(name); ! why.empty())
        return R::failure(why, name);
    if (root_.empty())
        return R::failure("There is no preset folder");
    const std::string path = existingFile(folderOf(family), name);
    if (path.empty())
        return R::failure("The preset is missing", folderOf(family) + "/" + fileOf(name));
    auto bytes = base::os::readFile(path, kMaxFileBytes);
    if (! bytes)
        return R::failure("The preset could not be read", bytes.error().detail);
    const std::string_view text(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
    auto payload = decode(text, family);
    if (! payload)
        return R::failure(payload.error().message, path);
    return payload;
}

base::Result<bool> PresetFiles::save(const std::string& family, const std::string& name, std::string_view payload,
                                     bool replace) const
{
    using R = base::Result<bool>;
    if (auto why = nameError(name); ! why.empty())
        return R::failure(why, name);
    if (family.empty() || family.find('\0') != std::string::npos || payload.empty())
        return R::failure("There is no state to save", family);
    if (root_.empty())
        return R::failure("There is no preset folder");
    const std::string dir = folderOf(family);
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
        return R::failure("Cannot create the preset folder", dir + ": " + ec.message());
    // The case-blind look-up and the rename, one writer at a time (another app on the same stick takes it too).
    auto lock = base::os::FolderLock::acquire(dir);
    if (! lock)
        return R::failure("Cannot lock the preset folder", lock.error().detail);
    std::string path = existingFile(dir, name);
    if (! path.empty() && ! replace)
        return false;
    if (path.empty())
        path = dir + "/" + fileOf(name);
    const std::string text = encode(family, payload);
    const auto* b = reinterpret_cast<const std::byte*>(text.data());
    if (auto r = writeAtomically(path, {b, text.size()}); ! r)
        return r.error();
    return true;
}

base::Result<void> PresetFiles::remove(const std::string& family, const std::string& name) const
{
    using R = base::Result<void>;
    if (auto why = nameError(name); ! why.empty())
        return R::failure(why, name);
    if (root_.empty())
        return R::failure("There is no preset folder");
    const std::string dir = folderOf(family);
    auto lock = base::os::FolderLock::acquire(dir);
    if (! lock)
        return R::failure("Cannot lock the preset folder", lock.error().detail);
    const std::string path = existingFile(dir, name);
    if (path.empty())
        return R::failure("The preset is missing", dir + "/" + fileOf(name));
    std::error_code ec;
    if (! fs::remove(path, ec) || ec)
        return R::failure("The preset could not be deleted", path + (ec ? ": " + ec.message() : std::string()));
    return base::os::syncDirectory(dir);
}

base::Result<bool> PresetFiles::rename(const std::string& family, const std::string& from, const std::string& to) const
{
    using R = base::Result<bool>;
    if (auto why = nameError(from); ! why.empty())
        return R::failure(why, from);
    if (auto why = nameError(to); ! why.empty())
        return R::failure(why, to);
    if (root_.empty())
        return R::failure("There is no preset folder");
    const std::string dir = folderOf(family);
    auto lock = base::os::FolderLock::acquire(dir);
    if (! lock)
        return R::failure("Cannot lock the preset folder", lock.error().detail);
    const std::string wanted = fileOf(to);
    const std::string fromMarker = ".from-";
    const std::string expectedFromSuffix = fromMarker + renameSourceTag(from);
    // Recovery of stale "*.rename*" tmps from an interrupted rename: a tmp whose target name matches.
    // Tagged tmps (".from-<hash>") only recover for the matching source; existing targets are never overwritten.
    {
        std::error_code scanEc;
        std::vector<std::string> stale;
        for (fs::directory_iterator it(dir, scanEc), end; ! scanEc && it != end; it.increment(scanEc))
        {
            const std::string leaf = it->path().filename().string();
            if (leaf.size() > wanted.size() && leaf.compare(0, wanted.size(), wanted) == 0 &&
                leaf.compare(wanted.size(), 7, ".rename") == 0)
            {
                const auto tagPos = leaf.find(fromMarker, wanted.size() + 7);
                if (tagPos != std::string::npos && leaf.compare(tagPos, std::string::npos, expectedFromSuffix) != 0)
                    continue; // belongs to a different source's interrupted rename
                std::error_code e2;
                if (it->is_regular_file(e2))
                    stale.push_back(it->path().string());
            }
        }
        const std::string sourceNow = existingFile(dir, from);
        const std::string targetNow = existingFile(dir, to);
        if (! stale.empty())
        {
            if (sourceNow.empty() && targetNow.empty())
            {
                // Source gone and target absent: the first rename step ran; complete the newest leftover, drop the
                // rest.
                struct StaleEntry
                {
                    std::string path;
                    fs::file_time_type mtime;
                };
                std::vector<StaleEntry> ranked;
                ranked.reserve(stale.size());
                for (const auto& p : stale)
                {
                    std::error_code tEc;
                    auto t = fs::last_write_time(p, tEc);
                    if (tEc)
                        t = fs::file_time_type::min();
                    ranked.push_back({p, t});
                }
                std::sort(ranked.begin(), ranked.end(),
                          [](const StaleEntry& a, const StaleEntry& b)
                          {
                              if (a.mtime != b.mtime)
                                  return a.mtime > b.mtime;
                              return a.path > b.path;
                          });
                std::error_code promoteEc;
                fs::rename(ranked.front().path, dir + "/" + wanted, promoteEc);
                for (std::size_t i = 1; i < ranked.size(); ++i)
                {
                    std::error_code dropEc;
                    fs::remove(ranked[i].path, dropEc);
                }
                if (! promoteEc)
                {
                    static_cast<void>(base::os::syncDirectory(dir));
                    return true;
                }
            }
            for (const auto& s : stale)
            {
                std::error_code dropEc;
                fs::remove(s, dropEc);
            }
            static_cast<void>(base::os::syncDirectory(dir));
        }
    }
    const std::string source = existingFile(dir, from);
    if (source.empty())
        return R::failure("The preset is missing", dir + "/" + fileOf(from));
    const std::string target = existingFile(dir, to);
    if (! target.empty() && target != source)
        return false; // another preset has that name
    if (fs::path(source).filename() == fileOf(to))
        return true; // nothing to do
    // Through a unique temporary name: FAT treats a change of case alone as the same file.
    const std::string tmp = dir + "/" + fileOf(to) + ".rename-" + std::to_string(base::os::processId()) + "-" +
                            std::to_string(std::random_device{}()) + expectedFromSuffix;
    std::error_code ec;
    fs::rename(source, tmp, ec);
    if (! ec)
        fs::rename(tmp, dir + "/" + fileOf(to), ec);
    if (ec)
    {
        // Best effort: put the source back when the second rename failed after the first succeeded.
        std::error_code restoreEc;
        if (fs::exists(tmp, restoreEc) && ! fs::exists(source, restoreEc))
            fs::rename(tmp, source, restoreEc);
        else if (fs::exists(tmp, restoreEc))
            fs::remove(tmp, restoreEc);
        return R::failure("The preset could not be renamed", source + ": " + ec.message());
    }
    if (auto r = base::os::syncDirectory(dir); ! r)
        return r.error();
    return true;
}

std::string PresetFiles::encode(const std::string& family, std::string_view payload) const
{
    // PR #16: a DynamicObject {version, <id>, state} through juce::JSON::toString (multi-line).
    std::string out = "{\r\n  \"version\": 1,\r\n  \"";
    appendEscaped(out, idMember_);
    out += "\": \"";
    appendEscaped(out, family);
    out += "\",\r\n  \"state\": \"";
    appendEscaped(out, payload);
    out += "\"\r\n}";
    return out;
}

base::Result<std::string> PresetFiles::decode(std::string_view text, const std::string& family) const
{
    using R = base::Result<std::string>;
    using Kind = Reader::Member::Kind;
    Reader r(text, idMember_);
    if (! r.read())
        return R::failure("The preset is damaged");
    // version: the integer 1 (PR #16: isInt() and == 1).
    const auto& v = r.version.text;
    if (r.version.kind != Kind::Integer || v.empty() || v.find_first_not_of('0') == std::string::npos ||
        v.substr(v.find_first_not_of('0')) != "1")
        return R::failure("The preset is of an unknown kind");
    if (r.id.kind != Kind::String || r.id.text != family)
        return R::failure(idMember_ == "pluginId" ? "The preset is for another plug-in"
                                                  : "The preset is for another effect");
    if (r.state.kind != Kind::String || r.state.text.empty())
        return R::failure("The preset is damaged");
    return std::move(r.state.text);
}
} // namespace presets
