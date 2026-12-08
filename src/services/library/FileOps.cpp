// Durable library file operations (FileOps.h).
#include "services/library/FileOps.h"

#include "base/os/File.h"
#include "services/library/Locations.h"

#include <atomic>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace services::library
{
namespace fs = std::filesystem;
using Result = base::Result<fs::path>;

namespace
{
Result fail(const char* what, const fs::path& f, const std::error_code& ec)
{
    return base::Error {std::string("Cannot ") + what + " " + f.filename().string(),
                        f.string() + (ec ? ": " + ec.message() : std::string())};
}
Result fail(const char* what, const fs::path& f, std::errc e) { return fail(what, f, std::make_error_code(e)); }

bool present(const fs::path& p)
{
    std::error_code ec;
    return fs::exists(fs::symlink_status(p, ec));
}
bool isDir(const fs::path& p)
{
    std::error_code ec;
    return fs::is_directory(p, ec);
}
// `inner` is `outer` or below it.
bool within(const fs::path& inner, const fs::path& outer)
{
    std::error_code ec;
    const auto a = fs::weakly_canonical(inner, ec), b = fs::weakly_canonical(outer, ec);
    const auto rel = a.lexically_relative(b);
    return ! rel.empty() && *rel.begin() != "..";
}

std::atomic<unsigned> tmpSerial {0};
} // namespace

fs::path FileOps::uniqueChild(const fs::path& folder, const std::string& fileName)
{
    fs::path f = folder / fileName;
    if (! present(f))
        return f;
    const std::string stem = f.stem().string(), ext = f.extension().string();
    for (int n = 2;; ++n)
    {
        f = folder / (stem + " " + std::to_string(n) + ext);
        if (! present(f))
            return f;
    }
}

Result FileOps::copyTo(const fs::path& source, const fs::path& target) const
{
    std::error_code ec;
    if (isDir(source))
    {
        if (! fs::create_directory(target, ec))
            return fail("create", target, ec);
        for (fs::directory_iterator it(source, ec), end; ! ec && it != end; it.increment(ec))
        {
            std::error_code e2;
            if (it->is_symlink(e2) && it->is_directory(e2))
                continue; // a link to a folder is not followed
            if (auto r = copyTo(it->path(), target / it->path().filename()); ! r)
                return r;
        }
        if (ec)
            return fail("read", source, ec);
        // A move deletes the source after this: the copy must be on the medium, not only in the cache.
        if (auto synced = base::os::syncDirectory(target.string()); ! synced)
            return base::Error {"Cannot copy " + source.filename().string(), synced.error().detail};
        return target;
    }
    std::ifstream in(source, std::ios::binary);
    if (! in)
        return fail("read", source, std::errc::no_such_file_or_directory);
    fs::path tmp;
    do
        tmp = target.parent_path() / (target.filename().string() + ".tmp-" + std::to_string(tmpSerial.fetch_add(1)));
    while (present(tmp));
    bool ok = true;
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (! out)
            return fail("write", target, std::errc::permission_denied);
        step("write", tmp);
        std::vector<char> buffer(1 << 20);
        while (ok && in)
        {
            in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            const auto got = in.gcount();
            if (got > 0 && ! out.write(buffer.data(), got))
                ok = false;
        }
        ok = ok && ! in.bad() && static_cast<bool>(out.flush());
    }
    std::string why;
    if (ok)
    {
        if (auto synced = base::os::syncFile(tmp.string()))
            step("fsync", tmp);
        else
            ok = false, why = synced.error().detail;
    }
    if (ok)
    {
        fs::rename(tmp, target, ec);
        ok = ! ec;
    }
    if (! ok)
    {
        std::error_code ignore;
        fs::remove(tmp, ignore);
        return ec ? fail("copy", source, ec) : Result(base::Error {"Cannot copy " + source.filename().string(), why});
    }
    step("rename", target);
    if (auto synced = base::os::syncDirectory(target.parent_path().string()); ! synced)
        return base::Error {"Cannot copy " + source.filename().string(), synced.error().detail};
    step("fsync-dir", target.parent_path());
    return target;
}

Result FileOps::moveTo(const fs::path& source, const fs::path& target) const
{
    std::error_code ec;
    if (! forceCrossVolume_)
    {
        fs::rename(source, target, ec);
        if (! ec)
        {
            step("rename", target);
            (void) base::os::syncDirectory(target.parent_path().string());
            (void) base::os::syncDirectory(source.parent_path().string());
            step("fsync-dir", target.parent_path());
            return target;
        }
        if (ec != std::errc::cross_device_link)
            return fail("move", source, ec);
    }
    auto copied = copyTo(source, target); // durable before the source goes
    if (! copied)
        return copied;
    step("delete-source", source);
    fs::remove_all(source, ec);
    if (ec)
        return fail("delete", source, ec);
    (void) base::os::syncDirectory(source.parent_path().string());
    return target;
}

Result FileOps::copy(const fs::path& source, const fs::path& destFolder) const
{
    if (! present(source))
        return fail("find", source, std::errc::no_such_file_or_directory);
    if (! isDir(destFolder))
        return fail("find", destFolder, std::errc::no_such_file_or_directory);
    if (isDir(source) && within(destFolder, source))
        return fail("copy into itself", source, std::errc::invalid_argument);
    return copyTo(source, uniqueChild(destFolder, source.filename().string()));
}

Result FileOps::move(const fs::path& source, const fs::path& destFolder) const
{
    if (! present(source))
        return fail("find", source, std::errc::no_such_file_or_directory);
    if (! isDir(destFolder))
        return fail("find", destFolder, std::errc::no_such_file_or_directory);
    std::error_code ec;
    if (fs::equivalent(source.parent_path(), destFolder, ec))
        return source;
    if (isDir(source) && within(destFolder, source))
        return fail("move into itself", source, std::errc::invalid_argument);
    return moveTo(source, uniqueChild(destFolder, source.filename().string()));
}

Result FileOps::rename(const fs::path& source, std::string_view newName) const
{
    if (! present(source))
        return fail("find", source, std::errc::no_such_file_or_directory);
    const std::string name = safeFileName(newName);
    if (name == source.filename().string())
        return source;
    const fs::path target = source.parent_path() / name;
    if (present(target))
        return base::Error {"A file with this name already exists", target.string()};
    std::error_code ec;
    fs::rename(source, target, ec);
    if (ec)
        return fail("rename", source, ec);
    (void) base::os::syncDirectory(target.parent_path().string());
    return target;
}

Result FileOps::trash(const fs::path& source) const
{
    if (! present(source))
        return fail("find", source, std::errc::no_such_file_or_directory);
    std::error_code ec;
    fs::create_directories(trash_, ec);
    if (! isDir(trash_))
        return fail("create", trash_, ec);
    return moveTo(source, uniqueChild(trash_, source.filename().string()));
}

Result FileOps::newFolder(const fs::path& parent, std::string_view name) const
{
    if (! isDir(parent))
        return fail("find", parent, std::errc::no_such_file_or_directory);
    const fs::path f = uniqueChild(parent, safeFileName(name));
    std::error_code ec;
    if (! fs::create_directory(f, ec))
        return fail("create", f, ec);
    (void) base::os::syncDirectory(parent.string());
    return f;
}
} // namespace services::library
