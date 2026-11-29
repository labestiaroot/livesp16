#include "plugin/scan/ScanTool.h"

#include "plugin/scan/Scanner.h"

#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace plugin::scan
{
int scanMain(std::span<const char* const> args)
{
    ScanOptions opt;
    opt.probeExe = base::os::executablePath();
    const std::string cacheDir = base::os::cacheDirectory() + "/livesp16";
    std::error_code ec;
    std::filesystem::create_directories(cacheDir, ec);
    opt.cacheFile = cacheDir + "/clap-cache.txt";
    std::vector<std::string> dirs(args.begin(), args.end());
    if (dirs.empty())
        dirs = Scanner::defaultSearchPaths();
    Scanner s(opt);
    (void) s.loadCache();
    s.scanAll(dirs);
    if (auto r = s.saveCache(); ! r)
        std::fprintf(stderr, "cache not saved: %s %s\n", r.error().message.c_str(), r.error().detail.c_str());
    int usable = 0;
    for (const auto& f : s.files())
    {
        std::printf("%s%s\n", f.path.c_str(), f.fromCache ? " (cached)" : "");
        if (! f.blocked.empty())
        {
            std::printf("  BLOCKED: %s (%s)\n", f.blocked.c_str(), f.detail.c_str());
            continue;
        }
        for (const auto& p : f.plugins)
        {
            const char* role = p.info.instrument && p.info.effect ? "instrument+effect"
                               : p.info.instrument                ? "instrument"
                               : p.info.effect                    ? "effect"
                                                                  : "-";
            std::printf("  %-48s %-36s %-17s in %u out %u%s%s\n", p.info.id.c_str(), p.info.name.c_str(), role,
                        p.inChannels, p.outChannels, p.usable() ? "" : "  unusable: ", p.problem.c_str());
            usable += p.usable() ? 1 : 0;
        }
    }
    std::printf("%zu binaries, %d usable plug-ins, %zu probed now\n", s.files().size(), usable, s.probesRun());
    return 0;
}
} // namespace plugin::scan
