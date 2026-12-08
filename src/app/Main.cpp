// livesp16 entry point: settings from the command line, then app::run (plan §14); or the CLAP probe process.
#include "app/Bootstrap.h"
#include "app/Settings.h"
#include "base/Log.h"
#include "base/os/Signals.h"
#include "plugin/scan/Probe.h"
#include "plugin/scan/ScanTool.h"

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <span>
#include <string_view>

int main(int argc, char** argv)
{
    // The CLAP scanner's probe process (plugin/scan): load one plug-in binary in isolation, report, exit.
    if (argc > 1 && std::string_view(argv[1]) == plugin::scan::kProbeFlag)
        return plugin::scan::probeMain(std::span<const char* const>(argv + 2, static_cast<std::size_t>(argc - 2)));
    if (argc > 1 && std::string_view(argv[1]) == plugin::scan::kScanFlag)
        return plugin::scan::scanMain(std::span<const char* const>(argv + 2, static_cast<std::size_t>(argc - 2)));

    std::set_terminate(
        []
        {
            const char* reason = "std::terminate called without active exception";
            if (const auto ep = std::current_exception())
            {
                try
                {
                    std::rethrow_exception(ep);
                }
                catch (const std::exception& e)
                {
                    reason = e.what();
                }
                catch (...)
                {
                    reason = "unknown C++ exception";
                }
            }
            APP_LOG_ERROR("crash", "std::terminate: %s", reason);
            base::os::writeTerminateReport(reason);
            base::Log::instance().sync();
            base::Log::instance().closeFiles();
            std::abort();
        });

    auto settings = app::parseCommandLine(std::span<const char* const>(argv + 1, static_cast<std::size_t>(argc - 1)));
    if (! settings)
    {
        std::fprintf(stderr, "livesp16: %s: %s\n%s", settings.error().message.c_str(), settings.error().detail.c_str(),
                     app::usage());
        return 2;
    }
    return app::run(std::move(settings.value()));
}
