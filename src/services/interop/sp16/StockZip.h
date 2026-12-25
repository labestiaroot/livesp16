// The zip container of the stock packages (.tpkg SAVE AS PACKAGE, .scn EXPORT SCENE; research notes "packages"): a
// plain PKWARE zip with every entry at the root, each either stored (the project trees, already zlib-compressed inside
// their "vltrgzip" container) or raw-deflated (the samples at level 1, their .dat sidecars at level 5).
//
// The reader takes what any zip tool makes (stored or deflate, data descriptors, the central directory as the truth;
// no zip64, no encryption, no multi-disk) within bounds: kMaxZipEntries entries, each at most `maxEntryBytes` once
// inflated and at most `maxTotalBytes` across the archive, names without "..", absolute paths or backslash tricks (a package never needs folders: a name with a '/' is
// refused too). The writer writes the subset the unit writes: local headers with sizes and CRC up front, a central
// directory, no extra fields, UTF-8 names flagged (bit 11), a fixed DOS timestamp (deterministic files).
// Pure (no file access); the package code reads and writes the files.
#pragma once

#include "base/Result.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace services::interop::sp16
{
inline constexpr std::size_t kMaxZipEntries = 4096;
// Anti-OOM per-entry cap (P0-2E): 64 MiB inflated per entry, safe for 512 MB RAM and armel 32-bit.
inline constexpr std::size_t kMaxEntryBytes = 64u * 1024u * 1024u;
// Anti-OOM cumulative inflated cap across all entries in one archive (P0-04): 128 MiB.
inline constexpr std::size_t kMaxTotalInflatedBytes = 128u * 1024u * 1024u;
// Streaming inflate buffer: 64 KiB chunks, never a single up-front allocation of the inflated size.
inline constexpr std::size_t kInflateChunkBytes = 64u * 1024u;

struct ZipEntry
{
    std::string name;
    std::vector<std::byte> data; // inflated
    int level = 0;               // writer: 0 = stored, 1–9 = raw deflate at that level; reader: 0 stored, 8 = deflated
};

std::uint32_t crc32(std::span<const std::byte>) noexcept;

// A safe entry name: not empty, no '/', '\\', ':', NUL, no "." / "..", at most 255 bytes.
bool isPlainEntryName(std::string_view name) noexcept;

base::Result<std::vector<ZipEntry>> readZip(std::span<const std::byte> bytes, std::size_t maxEntryBytes,
                                             std::size_t maxTotalBytes = kMaxTotalInflatedBytes);
base::Result<std::vector<std::byte>> writeZip(std::span<const ZipEntry> entries);
} // namespace services::interop::sp16
