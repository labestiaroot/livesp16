#include "platform/shared/system/BasicStorage.h"

#include "base/Log.h"
#include "base/os/File.h"
#include "base/os/Paths.h"

#include <filesystem>
#include <system_error>

namespace platform::shared
{
BasicStorage::BasicStorage(hal::StoragePaths paths) : paths_(std::move(paths))
{
    std::error_code ec;
    for (const auto* d : {&paths_.data, &paths_.config, &paths_.cache, &paths_.logs, &paths_.temp})
        if (! d->empty())
        {
            ec.clear();
            std::filesystem::create_directories(*d, ec);
            if (ec)
                APP_LOG_WARN("storage", "cannot prepare %s: %s", d->c_str(), ec.message().c_str());
        }
}

std::vector<hal::Volume> BasicStorage::volumes()
{
    hal::Volume v;
    v.id = "data";
    v.label = "DATA";
    v.mountPoint = paths_.data;
    v.fileSystem = base::os::fileSystemType(paths_.data);
    if (! paths_.data.empty())
    {
        std::error_code ec;
        const auto st = std::filesystem::status(paths_.data, ec);
        if (ec == std::errc::read_only_file_system || ec == std::errc::io_error ||
            (! ec && (st.permissions() & std::filesystem::perms::owner_write) == std::filesystem::perms::none))
            v.readOnly = true;
        else if (const auto free = base::os::freeBytes(paths_.data); ! free)
        {
            const auto& d = free.error().detail;
            if (d.find("Read-only") != std::string::npos || d.find("Input/output error") != std::string::npos)
                v.readOnly = true;
        }
    }
    return {v};
}

hal::StoragePaths xdgPaths(const std::string& dataOverride)
{
    hal::StoragePaths p;
    p.data = dataOverride.empty() ? base::os::dataDirectory() + "/livesp16" : dataOverride;
    p.config = base::os::configDirectory() + "/livesp16";
    p.cache = base::os::cacheDirectory() + "/livesp16";
    p.logs = base::os::cacheDirectory() + "/livesp16/logs";
    p.temp = base::os::tempDirectory() + "/livesp16";
    p.shared = p.data; // the desktop has no other app to share plug-ins with
    return p;
}

hal::StoragePaths rootedPaths(const std::string& root)
{
    return {root + "/data", root + "/config", root + "/cache", root + "/logs", root + "/temp", root + "/data"};
}
} // namespace platform::shared
