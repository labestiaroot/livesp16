// File primitives that std::filesystem does not give: durability (sync a file or a directory entry), atomic
// replacement, free space, read-only mapping. services/store/AtomicWriter builds crash-safe saves on these.
#pragma once

#include "base/Result.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

namespace base::os
{
// Writes `bytes` to `path` (created or truncated) and syncs its data to the medium before returning.
Result<void> writeFileSynced(const std::string& path, std::span<const std::byte> bytes);
Result<std::vector<std::byte>> readFile(const std::string& path, std::size_t maxBytes = SIZE_MAX);
// Makes a file's data durable (fdatasync) / a directory's entries durable (fsync of the directory).
Result<void> syncFile(const std::string& path);
Result<void> syncDirectory(const std::string& path);
// Atomically replaces `to` with `from` (same file system). The caller syncs `from` first and the directory after.
Result<void> replaceFile(const std::string& from, const std::string& to);
// Bytes available to us on the file system holding `path`.
Result<std::uint64_t> freeBytes(const std::string& path);
// Flushes a stdio stream and makes its data durable (the log file).
bool syncStdioFile(std::FILE* f) noexcept;
// The file-system type holding `path` ("vfat", "ext4", "tmpfs", …), from the mount table.
std::string fileSystemType(const std::string& path);

// A read-only memory map of a whole file (sample loading, large stock projects).
class MappedFile
{
public:
    MappedFile() noexcept = default;
    ~MappedFile();
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator= (const MappedFile&) = delete;
    MappedFile(MappedFile&& o) noexcept;
    MappedFile& operator= (MappedFile&& o) noexcept;

    static Result<MappedFile> open(const std::string& path);
    std::span<const std::byte> bytes() const noexcept { return {static_cast<const std::byte*>(data_), size_}; }

private:
    void* data_ = nullptr;
    std::size_t size_ = 0;
};
} // namespace base::os
