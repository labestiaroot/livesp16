// The probe process for the scanner tests: what `freesp16 --clap-probe <binary> <result>` does, without the app.
#include "plugin/scan/Probe.h"

#include <span>
#include <string_view>

int main(int argc, char** argv)
{
    std::span<const char* const> args(argv + 1, static_cast<std::size_t>(argc - 1));
    if (args.empty() || std::string_view(args[0]) != plugin::scan::kProbeFlag)
        return 2;
    return plugin::scan::probeMain(args.subspan(1));
}
