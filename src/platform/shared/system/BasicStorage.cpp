#include "platform/shared/system/BasicStorage.h"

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
            std::filesystem::create_directories(*d, ec);
}

std::vector<hal::Volume> BasicStorage::volumes()
{
    hal::Volume v;
    v.id = "data";
    v.label = "DATA";
    v.mountPoint = paths_.data;
    v.fileSystem = base::os::fileSystemType(paths_.data);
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
    return p;
}

hal::StoragePaths rootedPaths(const std::string& root)
{
    return {root + "/data", root + "/config", root + "/cache", root + "/logs", root + "/temp"};
}
} // namespace platform::shared
