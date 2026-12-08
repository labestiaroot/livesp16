// File primitives that std::filesystem does not give: durability (sync a file or a directory entry), atomic
// replacement, free space, read-only mapping, a folder lock. services/store/AtomicWriter builds crash-safe saves on
// these.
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
// The volume holding `path` (same value for two paths on the same device: stat::st_dev).
Result<std::uint64_t> volumeId(const std::string& path);
// Flushes a stdio stream and makes its data durable (the log file).
bool syncStdioFile(std::FILE* f) noexcept;
// The file-system type holding `path` ("vfat", "ext4", "tmpfs", …), from the mount table.
std::string fileSystemType(const std::string& path);

// An exclusive advisory lock on a folder (flock of the folder itself: no lock file is left on the medium), held until
// the object goes. Advisory: it orders the programs that take it (another app writing the same shared folder), not
// others. acquire() fails at once while another holder has it ("The folder is in use"). On a file system without
// locks (some network and FUSE mounts) it succeeds without one: held() is false and nothing is ordered.
class FolderLock
{
public:
    FolderLock() noexcept = default;
    ~FolderLock();
    FolderLock(const FolderLock&) = delete;
    FolderLock& operator= (const FolderLock&) = delete;
    FolderLock(FolderLock&& o) noexcept;
    FolderLock& operator= (FolderLock&& o) noexcept;

    static Result<FolderLock> acquire(const std::string& folder);
    bool held() const noexcept { return fd_ >= 0 && locked_; }

private:
    int fd_ = -1;
    bool locked_ = false;
};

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

// A read-only file for positional reads (samples, probes): opened with O_NOATIME when permitted (no access-time
// writes to a FAT stick), optional POSIX_FADV_SEQUENTIAL hint, thread-safe positional pread, and POSIX_FADV_DONTNEED
// on releaseCache() and close so large audio files do not pollute the page cache on 1 GiB hardware.
class InputFile
{
public:
    InputFile() noexcept = default;
    ~InputFile();
    InputFile(const InputFile&) = delete;
    InputFile& operator= (const InputFile&) = delete;
    InputFile(InputFile&& o) noexcept;
    InputFile& operator= (InputFile&& o) noexcept;

    static Result<InputFile> open(const std::string& path, bool sequential = true);
    std::int64_t size() const noexcept { return size_; }
    std::size_t read(std::int64_t offset, void* dst, std::size_t n) const noexcept;
    void releaseCache() const noexcept;
    bool valid() const noexcept { return fd_ >= 0; }

private:
    void close() noexcept;

    int fd_ = -1;
    std::int64_t size_ = 0;
};
} // namespace base::os
