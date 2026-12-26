#include "plugin/scan/ElfCheck.h"

#include "base/os/File.h"
#include "base/os/Process.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string_view>

namespace plugin::scan
{
namespace
{
// ELF constants (the System V gABI and the GNU symbol-versioning extension).
constexpr std::size_t kIdentClass = 4, kIdentData = 5, kIdentSize = 0x10;
constexpr std::uint16_t kEtDyn = 3;
constexpr std::uint16_t kEmX86 = 3, kEmArm = 0x28, kEmX86_64 = 0x3e, kEmAarch64 = 0xb7;
constexpr std::uint32_t kShtDynsym = 11, kShtDynamic = 0x6, kShtVerneed = 0x6ffffffe;
constexpr std::int64_t kDtNeeded = 1;
constexpr std::uint32_t kEfArmHardFloat = 0x400, kEfArmSoftFloat = 0x200;
constexpr std::uint8_t kStbGlobal = 1, kStbWeak = 2, kStbGnuUnique = 10;
constexpr std::uint8_t kSttSection = 3, kSttFile = 4;
constexpr std::uint8_t kStvDefault = 0, kStvProtected = 3;

class Reader
{
public:
    Reader(std::span<const std::byte> b, bool le) : b_(b), le_(le) {}
    bool has(std::uint64_t off, std::uint64_t n) const noexcept { return off <= b_.size() && n <= b_.size() - off; }
    std::uint64_t u(std::uint64_t off, int bytes) const noexcept
    {
        if (! has(off, static_cast<std::uint64_t>(bytes)))
            return 0;
        std::uint64_t v = 0;
        for (int i = 0; i < bytes; ++i)
        {
            const auto byte = static_cast<std::uint64_t>(b_[static_cast<std::size_t>(off) + static_cast<std::size_t>(i)]);
            v |= le_ ? byte << (8 * i) : byte << (8 * (bytes - 1 - i));
        }
        return v;
    }
    std::string str(std::uint64_t tableOff, std::uint64_t tableSize, std::uint64_t idx) const
    {
        if (idx >= tableSize || ! has(tableOff, tableSize))
            return {};
        const auto* p = reinterpret_cast<const char*>(b_.data()) + tableOff + idx;
        const auto* end = reinterpret_cast<const char*>(b_.data()) + tableOff + tableSize;
        return std::string(p, static_cast<std::size_t>(std::find(p, end, '\0') - p));
    }

private:
    std::span<const std::byte> b_;
    bool le_;
};

struct Section
{
    std::uint32_t type = 0, link = 0;
    std::uint64_t offset = 0, size = 0, entsize = 0;
};

ElfInfo parse(std::span<const std::byte> bytes, std::string& error)
{
    ElfInfo info;
    if (bytes.size() < kIdentSize || std::memcmp(bytes.data(), "\x7f" "ELF", 4) != 0)
    {
        error = "not an ELF file";
        return info;
    }
    const auto cls = static_cast<std::uint8_t>(bytes[kIdentClass]);
    info.bits = cls == 1 ? 32 : cls == 2 ? 64 : 0;
    info.littleEndian = static_cast<std::uint8_t>(bytes[kIdentData]) == 1;
    if (info.bits == 0)
    {
        error = "unknown ELF class";
        return info;
    }
    const bool w = info.bits == 64;
    Reader r(bytes, info.littleEndian);
    info.sharedObject = r.u(0x10, 2) == kEtDyn;
    info.machine = static_cast<std::uint16_t>(r.u(0x12, 2));
    info.flags = static_cast<std::uint32_t>(r.u(w ? 0x30 : 0x24, 4));
    const std::uint64_t shoff = r.u(w ? 0x28 : 0x20, w ? 8 : 4);
    const auto shentsize = r.u(w ? 0x3a : 0x2e, 2);
    const auto shnum = r.u(w ? 0x3c : 0x30, 2);
    std::vector<Section> sections;
    for (std::uint64_t i = 0; i < shnum; ++i)
    {
        if (shentsize == 0 || i > (std::numeric_limits<std::uint64_t>::max() - shoff) / shentsize)
            break;
        const std::uint64_t s = shoff + i * shentsize;
        if (! r.has(s, shentsize))
            break;
        Section sec;
        sec.type = static_cast<std::uint32_t>(r.u(s + 4, 4));
        sec.offset = r.u(s + (w ? 0x18 : 0x10), w ? 8 : 4);
        sec.size = r.u(s + (w ? 0x20 : 0x14), w ? 8 : 4);
        sec.link = static_cast<std::uint32_t>(r.u(s + (w ? 0x28 : 0x18), 4));
        sec.entsize = r.u(s + (w ? 0x38 : 0x24), w ? 8 : 4);
        sections.push_back(sec);
    }
    const auto strtab = [&](const Section& s) -> const Section* {
        return s.link < sections.size() ? &sections[s.link] : nullptr;
    };
    for (const auto& sec : sections)
    {
        const Section* st = strtab(sec);
        if (st == nullptr)
            continue;
        if (sec.type == kShtDynsym)
        {
            if (! r.has(sec.offset, sec.size))
                continue;
            const std::uint64_t secEnd = sec.offset + sec.size;
            const std::uint64_t ent = sec.entsize != 0 ? sec.entsize : (w ? 24 : 16); // lint-ok: Elf_Sym size
            for (std::uint64_t o = sec.offset; ent > 0 && ent <= secEnd - o && r.has(o, ent); o += ent)
            {
                const auto name = r.u(o, 4);
                const auto infoByte = static_cast<std::uint8_t>(r.u(o + (w ? 4 : 12), 1));
                const auto other = static_cast<std::uint8_t>(r.u(o + (w ? 5 : 13), 1));
                const auto shndx = r.u(o + (w ? 6 : 14), 2);
                const std::uint8_t bind = infoByte >> 4, type = infoByte & 0x0fu;
                const std::uint8_t vis = other & 0x3u;
                if (shndx == 0 || type == kSttSection || type == kSttFile)
                    continue;
                if (bind != kStbGlobal && bind != kStbWeak && bind != kStbGnuUnique)
                    continue;
                if (vis != kStvDefault && vis != kStvProtected)
                    continue;
                if (auto n = r.str(st->offset, st->size, name); ! n.empty())
                    info.exports.push_back(std::move(n));
            }
        }
        else if (sec.type == kShtDynamic)
        {
            if (! r.has(sec.offset, sec.size))
                continue;
            const std::uint64_t secEnd = sec.offset + sec.size;
            const std::uint64_t ent = w ? 16 : 8; // lint-ok: Elf_Dyn size
            for (std::uint64_t o = sec.offset; ent <= secEnd - o && r.has(o, ent); o += ent)
            {
                const auto tag = static_cast<std::int64_t>(r.u(o, w ? 8 : 4));
                if (tag == 0)
                    break;
                if (tag == kDtNeeded)
                    info.needed.push_back(r.str(st->offset, st->size, r.u(o + (w ? 8 : 4), w ? 8 : 4)));
            }
        }
        else if (sec.type == kShtVerneed)
        {
            constexpr std::size_t kMaxVernauxTotal = 4096;
            std::size_t vernauxTotal = 0;
            std::uint64_t vn = sec.offset;
            for (int guard = 0; guard < 4096 && r.has(vn, 16); ++guard) // lint-ok: Elf_Verneed size
            {
                const auto cnt = r.u(vn + 2, 2);
                const auto auxOff = r.u(vn + 8, 4);
                if (auxOff > std::numeric_limits<std::uint64_t>::max() - vn)
                {
                    error = "malformed ELF verneed offset";
                    return info;
                }
                std::uint64_t aux = vn + auxOff;
                for (std::uint64_t k = 0; k < cnt && r.has(aux, 16); ++k) // lint-ok: Elf_Vernaux size
                {
                    if (++vernauxTotal > kMaxVernauxTotal)
                    {
                        error = "ELF verneed auxiliary entry budget exceeded";
                        return info;
                    }
                    const std::string v = r.str(st->offset, st->size, r.u(aux + 8, 4));
                    int major = 0, minor = 0;
                    if (std::sscanf(v.c_str(), "GLIBC_%d.%d", &major, &minor) >= 1 &&
                        (major > info.glibcMajor || (major == info.glibcMajor && minor > info.glibcMinor)))
                    {
                        info.glibcMajor = major;
                        info.glibcMinor = minor;
                    }
                    const auto next = r.u(aux + 12, 4);
                    if (next == 0 || next > std::numeric_limits<std::uint64_t>::max() - aux)
                        break;
                    aux += next;
                }
                const auto next = r.u(vn + 12, 4);
                if (next == 0 || next > std::numeric_limits<std::uint64_t>::max() - vn)
                    break;
                vn += next;
            }
        }
    }
    std::sort(info.exports.begin(), info.exports.end());
    info.exports.erase(std::unique(info.exports.begin(), info.exports.end()), info.exports.end());
    return info;
}

const char* machineName(std::uint16_t m)
{
    switch (m)
    {
        case kEmX86: return "x86";
        case kEmX86_64: return "x86-64";
        case kEmArm: return "ARM";
        case kEmAarch64: return "AArch64";
        default: return "unknown machine";
    }
}
bool isForbiddenHostExport(std::string_view sym) noexcept
{
    // Reject allocator, loader, and process-entry interposition symbols while permitting benign toolchain/ABI exports.
    constexpr std::string_view kExact[] = {
        "malloc", "free", "calloc", "realloc", "aligned_alloc", "posix_memalign", "memalign", "valloc", "pvalloc",
        "dlopen", "dlclose", "dlsym", "main", "exit", "_exit", "abort",
    };
    for (const auto f : kExact)
        if (sym == f)
            return true;
    constexpr std::string_view kPrefixes[] = {"_Znw", "_Zna", "_Zdl", "_Zda"}; // global operator new/delete
    for (const auto p : kPrefixes)
        if (sym.size() >= p.size() && sym.substr(0, p.size()) == p)
            return true;
    return false;
}
} // namespace

bool ElfInfo::exportsSymbol(const std::string& name) const
{
    return std::binary_search(exports.begin(), exports.end(), name);
}

bool ElfInfo::armHardFloat() const noexcept { return machine == kEmArm && (flags & kEfArmHardFloat) != 0; }

std::string ElfInfo::describe() const
{
    std::string s = std::to_string(bits) + "-bit " + machineName(machine);
    if (machine == kEmArm)
        s += (flags & kEfArmHardFloat) != 0 ? " (hard-float)" : (flags & kEfArmSoftFloat) != 0 ? " (soft-float)" : "";
    return s;
}

base::Result<ElfInfo> readElf(const std::string& path)
{
    auto map = base::os::MappedFile::open(path);
    if (! map)
        return base::Result<ElfInfo>::failure("Cannot read the plug-in file", map.error().message);
    std::string error;
    ElfInfo info = parse(map.value().bytes(), error);
    if (! error.empty())
        return base::Result<ElfInfo>::failure("Not a plug-in binary", error);
    return info;
}

const ElfInfo* hostElf()
{
    static const ElfInfo* const host = [] () -> const ElfInfo* {
        static ElfInfo info;
        auto r = readElf(base::os::executablePath());
        if (! r)
            return nullptr;
        info = std::move(r.value());
        return &info;
    }();
    return host;
}

base::Result<void> checkCompatible(const ElfInfo& p, const ElfInfo& host, const AbiPolicy& policy)
{
    using R = base::Result<void>;
    if (! p.sharedObject)
        return R::failure("Not a plug-in binary", "not a shared object");
    if (p.bits != host.bits || p.machine != host.machine || p.littleEndian != host.littleEndian)
        return R::failure("Built for another processor", p.describe() + ", this unit runs " + host.describe());
    if (p.machine == kEmArm && p.armHardFloat() != host.armHardFloat())
        return R::failure("Built for another float ABI", p.describe() + ", this unit runs " + host.describe());
    if (! p.exportsSymbol("clap_entry"))
        return R::failure("Not a CLAP plug-in", "clap_entry is not exported");
    if (! policy.unit)
        return {};
    if (p.glibcMajor > policy.maxGlibcMajor ||
        (p.glibcMajor == policy.maxGlibcMajor && p.glibcMinor > policy.maxGlibcMinor))
        return R::failure("Needs a newer system library",
                          "needs glibc " + std::to_string(p.glibcMajor) + "." + std::to_string(p.glibcMinor) +
                              ", the unit has " + std::to_string(policy.maxGlibcMajor) + "." +
                              std::to_string(policy.maxGlibcMinor));
    for (const auto& n : p.needed)
        if (n.rfind("libstdc++", 0) == 0 || n.rfind("libgcc_s", 0) == 0)
            return R::failure("Links the C++ runtime dynamically", n + " (link it statically)");
    for (const auto& sym : p.exports)
        if (isForbiddenHostExport(sym))
            return R::failure("Exports forbidden host symbol", sym);
    return {};
}
} // namespace plugin::scan
