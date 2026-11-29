// Library file operations (LIB-015; ported from v1 services/library/FileOps onto std::filesystem + base/os/File):
// copy, move, rename, trash, new folder, each durable before it reports success.
//
//   copy   read → <dest>.tmp-<n> → sync the file → rename to <dest> → sync the folder
//   move   same volume: rename + sync both folders; across volumes: copy as above, and only once the copy is synced
//          and renamed into place is the source deleted (never copy-then-delete without a sync)
//   trash  move into <library>/System/trash/ (the unit has no OS trash; the desktop uses the same folder so a test
//          never touches the user's Trash), a unique name on collision
// Names are kept FAT-safe (safeFileName); a name that already exists gets " 2", " 3", …. Symbolic links are copied as
// what they point to, folders recursively (links to folders are not followed).
// Worker threads only (blocking I/O).
#pragma once

#include "base/Result.h"

#include <filesystem>
#include <functional>
#include <string_view>

namespace services::library
{
class FileOps
{
public:
    // Observes the durable steps ("write", "fsync", "rename", "fsync-dir", "delete-source"), in order (tests).
    using Observer = std::function<void(std::string_view step, const std::filesystem::path&)>;

    explicit FileOps(std::filesystem::path trashFolder) : trash_(std::move(trashFolder)) {}

    base::Result<std::filesystem::path> copy(const std::filesystem::path& source,
                                             const std::filesystem::path& destFolder) const;
    base::Result<std::filesystem::path> move(const std::filesystem::path& source,
                                             const std::filesystem::path& destFolder) const;
    base::Result<std::filesystem::path> rename(const std::filesystem::path& source, std::string_view newName) const;
    base::Result<std::filesystem::path> trash(const std::filesystem::path& source) const;
    base::Result<std::filesystem::path> newFolder(const std::filesystem::path& parent, std::string_view name) const;

    void setObserver(Observer o) { observer_ = std::move(o); }
    void setForceCrossVolume(bool on) noexcept { forceCrossVolume_ = on; } // tests: two folders act as volumes

    // A non-existing name in `folder`: "name.ext", then "name 2.ext", …
    static std::filesystem::path uniqueChild(const std::filesystem::path& folder, const std::string& fileName);

private:
    base::Result<std::filesystem::path> copyTo(const std::filesystem::path& source,
                                               const std::filesystem::path& target) const;
    base::Result<std::filesystem::path> moveTo(const std::filesystem::path& source,
                                               const std::filesystem::path& target) const;
    void step(std::string_view s, const std::filesystem::path& f) const
    {
        if (observer_)
            observer_(s, f);
    }

    std::filesystem::path trash_;
    Observer observer_;
    bool forceCrossVolume_ = false;
};
} // namespace services::library
