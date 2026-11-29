#include "base/os/Paths.h"

#include "base/os/Process.h"

#include <pwd.h>
#include <unistd.h>

namespace base::os
{
namespace
{
std::string xdg(const char* variable, const char* fallbackUnderHome)
{
    if (auto v = environment(variable); v && ! v->empty() && v->front() == '/')
        return *v;
    return homeDirectory() + "/" + fallbackUnderHome;
}
} // namespace

std::string homeDirectory()
{
    if (auto h = environment("HOME"); h && ! h->empty())
        return *h;
    if (const passwd* pw = ::getpwuid(::getuid()); pw != nullptr && pw->pw_dir != nullptr)
        return pw->pw_dir;
    return "/tmp";
}

std::string configDirectory() { return xdg("XDG_CONFIG_HOME", ".config"); }
std::string dataDirectory() { return xdg("XDG_DATA_HOME", ".local/share"); }
std::string cacheDirectory() { return xdg("XDG_CACHE_HOME", ".cache"); }

std::string runtimeDirectory()
{
    if (auto v = environment("XDG_RUNTIME_DIR"); v && ! v->empty())
        return *v;
    return tempDirectory();
}

std::string tempDirectory()
{
    if (auto v = environment("TMPDIR"); v && ! v->empty())
        return *v;
    return "/tmp";
}
} // namespace base::os
