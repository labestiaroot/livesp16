// sixteen-dump: a native project bundle as canonical JSON (plan §11.1), for debugging and golden tests.
//
//   sixteen-dump <name.sixteen> [--full]      JSON on stdout; decode warnings and read-only reasons on stderr
//
// Exit 0 when the bundle opened (even with warnings), 1 when it is not a project.
#include "services/store/Bundle.h"
#include "services/store/JsonDump.h"

#include <cstdio>
#include <cstring>

int main(int argc, char** argv)
{
    const char* bundle = nullptr;
    services::store::DumpOptions options;
    for (int i = 1; i < argc; ++i)
    {
        if (argv[i] == nullptr || argv[i][0] == '\0')
        {
            std::fprintf(stderr, "sixteen-dump: empty bundle path\n");
            return 1;
        }
        if (std::strcmp(argv[i], "--full") == 0)
            options.full = true;
        else if (bundle == nullptr && argv[i][0] != '-')
            bundle = argv[i];
        else
        {
            std::fprintf(stderr, "usage: sixteen-dump <name.sixteen> [--full]\n");
            return 2;
        }
    }
    if (bundle == nullptr)
    {
        std::fprintf(stderr, "usage: sixteen-dump <name.sixteen> [--full]\n");
        return 2;
    }
    auto opened = services::store::openBundle(bundle);
    if (! opened)
    {
        std::fprintf(stderr, "sixteen-dump: %s (%s)\n", opened.error().message.c_str(), opened.error().detail.c_str());
        return 1;
    }
    const auto& o = opened.value();
    for (const auto& a : o.recovery)
        std::fprintf(stderr, "recovery: %s\n", a.c_str());
    for (const auto& w : o.report.warnings)
        std::fprintf(stderr, "warning: %s\n", w.c_str());
    if (o.report.unknownFields > 0)
        std::fprintf(stderr, "note: %d field(s) of a newer build (shown as \"#<tag>\")\n", o.report.unknownFields);
    if (o.readOnly)
        std::fprintf(stderr, "read-only: %s\n", o.readOnlyReason.c_str());
    const std::string json = services::store::dumpJson(*o.project, options);
    if (std::fputs(json.c_str(), stdout) == EOF || std::fflush(stdout) != 0 || std::ferror(stdout) != 0)
    {
        std::fprintf(stderr, "sixteen-dump: write error\n");
        return 1;
    }
    return 0;
}
