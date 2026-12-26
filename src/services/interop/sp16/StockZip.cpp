#include "services/interop/sp16/StockZip.h"

#include <zlib.h>

#include <array>
#include <cstring>
#include <limits>

namespace services::interop::sp16
{
namespace
{
using Bytes = std::vector<std::byte>;
template <typename T>
using R = base::Result<T>;

// PKWARE APPNOTE 4.3.7 / 4.3.12 / 4.3.16 record signatures and fields.
constexpr std::uint32_t kLocalSig = 0x04034b50u, kCentralSig = 0x02014b50u, kEndSig = 0x06054b50u;
constexpr std::size_t kLocalSize = 30, kCentralSize = 46, kEndSize = 22; // lint-ok: fixed record sizes
constexpr std::size_t kMaxComment = 0xffff;
constexpr std::uint16_t kVersion = 20;          // lint-ok: "2.0" (deflate)
constexpr std::uint16_t kFlagUtf8 = 1u << 11;   // lint-ok: general purpose bit 11
constexpr std::uint16_t kFlagEncrypted = 1u;
constexpr std::uint16_t kStored = 0, kDeflated = 8; // lint-ok: zip method ids
constexpr std::uint16_t kDosTime = 0, kDosDate = (1u << 5) | 1u; // 1980-01-01 00:00 (deterministic)

std::uint16_t get16(std::span<const std::byte> b, std::size_t at) noexcept
{
    return static_cast<std::uint16_t>(static_cast<unsigned>(b[at]) | (static_cast<unsigned>(b[at + 1]) << 8));
}
std::uint32_t get32(std::span<const std::byte> b, std::size_t at) noexcept
{
    return static_cast<std::uint32_t>(get16(b, at)) | (static_cast<std::uint32_t>(get16(b, at + 2)) << 16);
}
void put16(Bytes& out, std::uint32_t v)
{
    out.push_back(static_cast<std::byte>(v & 0xffu));
    out.push_back(static_cast<std::byte>((v >> 8) & 0xffu));
}
void put32(Bytes& out, std::uint32_t v)
{
    put16(out, v & 0xffffu);
    put16(out, v >> 16);
}
void putBytes(Bytes& out, std::span<const std::byte> b) { out.insert(out.end(), b.begin(), b.end()); }

R<Bytes> rawDeflate(std::span<const std::byte> in, int level)
{
    z_stream z {};
    if (deflateInit2(&z, level, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) // lint-ok: zlib memLevel default
        return R<Bytes>::failure("The package cannot be written (zlib)");
    Bytes out(deflateBound(&z, static_cast<uLong>(in.size())) + 1); // never empty (zlib refuses a null buffer)
    z.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(in.data()));
    z.avail_in = static_cast<uInt>(in.size());
    z.next_out = reinterpret_cast<Bytef*>(out.data());
    z.avail_out = static_cast<uInt>(out.size());
    const int rc = deflate(&z, Z_FINISH);
    const auto n = z.total_out;
    deflateEnd(&z);
    if (rc != Z_STREAM_END)
        return R<Bytes>::failure("The package cannot be written (zlib)");
    out.resize(static_cast<std::size_t>(n));
    return out;
}

R<Bytes> rawInflate(std::span<const std::byte> in, std::size_t expected)
{
    if (expected > kMaxEntryBytes)
        return R<Bytes>::failure("A file in the package is too large", std::to_string(expected) + " bytes");
    if (in.size() > static_cast<std::size_t>(std::numeric_limits<uInt>::max()))
        return R<Bytes>::failure("The package is damaged", "an entry is too large");
    z_stream z {};
    if (inflateInit2(&z, -MAX_WBITS) != Z_OK)
        return R<Bytes>::failure("The package cannot be read (zlib)");
    // Streaming inflate in 64 KiB chunks: never pre-allocates expected + 1 up front (zip bomb guard).
    Bytes out;
    if (expected <= 1u << 20)
        out.reserve(expected);
    std::array<unsigned char, kInflateChunkBytes> chunk {};
    z.next_in = in.empty() ? Z_NULL : reinterpret_cast<Bytef*>(const_cast<std::byte*>(in.data()));
    z.avail_in = static_cast<uInt>(in.size());
    int rc = Z_OK;
    std::size_t total = 0;
    for (;;)
    {
        z.next_out = chunk.data();
        z.avail_out = static_cast<uInt>(chunk.size());
        // Z_NO_FLUSH (not Z_FINISH): with Z_FINISH zlib returns Z_BUF_ERROR when the 64 KiB chunk is too
        // small to finish (e.g. the 70'000-byte noise entry fills the first chunk and needs a second call).
        rc = inflate(&z, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR)
        {
            inflateEnd(&z);
            return R<Bytes>::failure("The package cannot be read (zlib)");
        }
        const std::size_t produced = chunk.size() - static_cast<std::size_t>(z.avail_out);
        if (produced > 0)
        {
            if (total > kMaxEntryBytes || produced > kMaxEntryBytes - total)
            {
                inflateEnd(&z);
                return R<Bytes>::failure("A file in the package is too large");
            }
            total += produced;
            if (total > expected)
            {
                inflateEnd(&z);
                return R<Bytes>::failure("The package is damaged", "an entry does not inflate to its size");
            }
            const std::size_t oldSize = out.size();
            out.resize(oldSize + produced);
            std::memcpy(out.data() + oldSize, chunk.data(), produced);
        }
        if (rc == Z_STREAM_END)
            break;
        // Z_BUF_ERROR with no progress (or truncated input with room left) cannot advance: leave the
        // loop so the size check below reports it as damage rather than looping forever.
        if (rc == Z_BUF_ERROR && produced == 0)
            break;
        if (z.avail_in == 0 && z.avail_out != 0)
            break;
    }
    const auto n = z.total_out;
    inflateEnd(&z);
    if (rc != Z_STREAM_END || n != expected)
        return R<Bytes>::failure("The package is damaged", "an entry does not inflate to its size");
    out.resize(expected);
    return out;
}
} // namespace

std::uint32_t crc32(std::span<const std::byte> b) noexcept
{
    uLong c = ::crc32(0L, Z_NULL, 0);
    std::size_t k = 0;
    while (k < b.size())
    {
        const auto n = static_cast<uInt>(std::min<std::size_t>(b.size() - k, 1u << 30)); // lint-ok: uInt chunks
        c = ::crc32(c, reinterpret_cast<const Bytef*>(b.data() + k), n);
        k += n;
    }
    return static_cast<std::uint32_t>(c);
}

bool isPlainEntryName(std::string_view name) noexcept
{
    if (name.empty() || name.size() > 255 || name == "." || name == "..") // lint-ok: FAT name limit
        return false;
    for (const char c : name)
        if (c == '/' || c == '\\' || c == ':' || c == '\0')
            return false;
    return true;
}

R<std::vector<ZipEntry>> readZip(std::span<const std::byte> b, std::size_t maxEntryBytes, std::size_t maxTotalBytes)
{
    using Out = R<std::vector<ZipEntry>>;
    const auto damaged = [](std::string detail) { return Out::failure("The package is damaged", std::move(detail)); };
    // Per-entry and cumulative inflated caps never exceed kMaxEntryBytes / kMaxTotalInflatedBytes even if caller passes
    // more.
    const std::size_t cap = std::min(maxEntryBytes, kMaxEntryBytes);
    const std::size_t totalCap = std::min(maxTotalBytes, kMaxTotalInflatedBytes);
    if (b.size() < kEndSize)
        return damaged("shorter than an end record");
    // The end of central directory record: the last one within the comment's reach.
    std::size_t end = std::string::npos;
    const std::size_t lowest = b.size() > kEndSize + kMaxComment ? b.size() - kEndSize - kMaxComment : 0;
    for (std::size_t at = b.size() - kEndSize + 1; at-- > lowest;)
        if (get32(b, at) == kEndSig && at + kEndSize + get16(b, at + 20) == b.size()) // lint-ok: comment length field
        {
            end = at;
            break;
        }
    if (end == std::string::npos)
        return damaged("no end of central directory");
    const std::uint16_t count = get16(b, end + 10);                                     // lint-ok: field offset
    const std::uint32_t dirSize = get32(b, end + 12), dirAt = get32(b, end + 16);       // lint-ok: field offsets
    if (get16(b, end + 4) != 0 || get16(b, end + 6) != 0 || get16(b, end + 8) != count) // lint-ok: disk fields
        return Out::failure("The package spans several disks");
    if (count == 0xffff || dirAt == 0xffffffffu)
        return Out::failure("The package is too large (zip64)");
    if (count > kMaxZipEntries)
        return Out::failure("The package has too many files");
    if (static_cast<std::uint64_t>(dirAt) + dirSize > end)
        return damaged("central directory out of range");
    std::vector<ZipEntry> entries;
    entries.reserve(count);
    std::size_t at = dirAt;
    std::size_t totalInflated = 0;
    for (int k = 0; k < count; ++k)
    {
        if (static_cast<std::uint64_t>(at) + kCentralSize > end || get32(b, at) != kCentralSig)
            return damaged("central directory record");
        const std::uint16_t flags = get16(b, at + 8), method = get16(b, at + 10);       // lint-ok: field offsets
        const std::uint32_t crc = get32(b, at + 16), csize = get32(b, at + 20), usize = get32(b, at + 24); // lint-ok
        const std::uint16_t nameLen = get16(b, at + 28), extraLen = get16(b, at + 30), commentLen = get16(b, at + 32); // lint-ok
        const std::uint32_t local = get32(b, at + 42);                                  // lint-ok: field offset
        if (static_cast<std::uint64_t>(at) + kCentralSize + nameLen + extraLen + commentLen > end)
            return damaged("central directory name");
        ZipEntry e;
        e.name.assign(reinterpret_cast<const char*>(b.data() + at + kCentralSize), nameLen);
        at += kCentralSize + nameLen + extraLen + commentLen;
        if ((flags & kFlagEncrypted) != 0)
            return Out::failure("The package is encrypted");
        if (method != kStored && method != kDeflated)
            return Out::failure("The package uses an unknown compression", e.name);
        if (! isPlainEntryName(e.name))
        {
            if (! e.name.empty() && e.name.back() == '/' && usize == 0)
                continue; // a folder entry (some zip tools add them): nothing to extract
            return Out::failure("The package holds a file in a folder or with an unsafe name", e.name);
        }
        if (usize > cap || (method == kStored && csize != usize))
            return Out::failure("A file in the package is too large", e.name);
        if (totalInflated > totalCap || usize > totalCap - totalInflated)
            return Out::failure("The package is too large once unpacked", e.name);
        if (static_cast<std::uint64_t>(local) + kLocalSize > end || get32(b, local) != kLocalSig)
            return damaged("local header of " + e.name);
        const std::uint64_t data64 = static_cast<std::uint64_t>(local) + kLocalSize + get16(b, local + 26) +
                                     get16(b, local + 28); // lint-ok: name/extra
        if (data64 > end || data64 + csize > end)
            return damaged("data of " + e.name);
        const auto raw = b.subspan(static_cast<std::size_t>(data64), csize);
        if (method == kStored)
            e.data.assign(raw.begin(), raw.end());
        else
        {
            auto in = rawInflate(raw, usize);
            if (! in)
                return in.error();
            e.data = std::move(in.value());
        }
        if (totalInflated > totalCap || e.data.size() > totalCap - totalInflated)
            return Out::failure("The package is too large once unpacked", e.name);
        totalInflated += e.data.size();
        e.level = method;
        if (crc32(e.data) != crc)
            return damaged("checksum of " + e.name);
        for (const auto& seen : entries)
            if (seen.name == e.name)
                return damaged("two files named " + e.name);
        entries.push_back(std::move(e));
    }
    return entries;
}

R<Bytes> writeZip(std::span<const ZipEntry> entries)
{
    using Out = R<Bytes>;
    if (entries.size() > kMaxZipEntries)
        return Out::failure("Too many files for one package");
    Bytes out, dir;
    for (const auto& e : entries)
    {
        if (! isPlainEntryName(e.name))
            return Out::failure("A file name cannot go into a package", e.name);
        if (e.data.size() >= std::numeric_limits<std::uint32_t>::max())
            return Out::failure("A file is too large for a package (zip64)", e.name);
        Bytes packed;
        const bool deflated = e.level > 0;
        if (deflated)
        {
            auto d = rawDeflate(e.data, std::min(e.level, 9)); // lint-ok: zlib's best level
            if (! d)
                return d.error();
            packed = std::move(d.value());
        }
        const auto& payload = deflated ? packed : e.data;
        const std::uint32_t crc = crc32(e.data);
        const auto offset = out.size();
        if (payload.size() >= std::numeric_limits<std::uint32_t>::max() ||
            offset >= std::numeric_limits<std::uint32_t>::max() - payload.size())
            return Out::failure("The package is too large (zip64)");
        const auto method = deflated ? kDeflated : kStored;
        const auto name = std::as_bytes(std::span(e.name.data(), e.name.size()));
        put32(out, kLocalSig);
        put16(out, kVersion);
        put16(out, kFlagUtf8);
        put16(out, method);
        put16(out, kDosTime);
        put16(out, kDosDate);
        put32(out, crc);
        put32(out, static_cast<std::uint32_t>(payload.size()));
        put32(out, static_cast<std::uint32_t>(e.data.size()));
        put16(out, static_cast<std::uint32_t>(name.size()));
        put16(out, 0);
        putBytes(out, name);
        putBytes(out, payload);

        put32(dir, kCentralSig);
        put16(dir, kVersion);
        put16(dir, kVersion);
        put16(dir, kFlagUtf8);
        put16(dir, method);
        put16(dir, kDosTime);
        put16(dir, kDosDate);
        put32(dir, crc);
        put32(dir, static_cast<std::uint32_t>(payload.size()));
        put32(dir, static_cast<std::uint32_t>(e.data.size()));
        put16(dir, static_cast<std::uint32_t>(name.size()));
        put16(dir, 0); // extra
        put16(dir, 0); // comment
        put16(dir, 0); // disk
        put16(dir, 0); // internal attributes
        put32(dir, 0); // external attributes
        put32(dir, static_cast<std::uint32_t>(offset));
        putBytes(dir, name);
    }
    const auto dirAt = out.size();
    if (dirAt >= std::numeric_limits<std::uint32_t>::max() || dir.size() >= std::numeric_limits<std::uint32_t>::max() ||
        dirAt > std::numeric_limits<std::uint32_t>::max() - dir.size())
        return Out::failure("The package is too large (zip64)");
    putBytes(out, dir);
    put32(out, kEndSig);
    put16(out, 0);
    put16(out, 0);
    put16(out, static_cast<std::uint32_t>(entries.size()));
    put16(out, static_cast<std::uint32_t>(entries.size()));
    put32(out, static_cast<std::uint32_t>(dir.size()));
    put32(out, static_cast<std::uint32_t>(dirAt));
    put16(out, 0);
    return out;
}
} // namespace services::interop::sp16
