#include "plugin/host/PluginRef.h"

#include "plugin/scan/Scanner.h"

#include <filesystem>
#include <system_error>

namespace plugin::host
{
base::Result<std::string> resolveBinary(const PluginRef& ref, const scan::Scanner& scanner)
{
    using R = base::Result<std::string>;
    if (ref.pluginId.empty())
        return R::failure("No plug-in chosen");
    std::string blocked;
    if (! ref.pathHint.empty())
    {
        std::error_code ec;
        const std::string canon = std::filesystem::weakly_canonical(ref.pathHint, ec).string();
        const scan::ScannedFile* f = scanner.find(ref.pathHint);
        if (f == nullptr && ! ec)
            f = scanner.find(canon);
        if (f != nullptr && ! f->blocked.empty())
            blocked = f->blocked;
        else if (f != nullptr)
            for (const auto& p : f->plugins)
                if (p.info.id == ref.pluginId && p.usable())
                    return f->path;
    }
    std::string where;
    if (scanner.plugin(ref.pluginId, &where) != nullptr)
        return where;
    if (! blocked.empty())
        return R::failure(blocked, ref.pathHint);
    return R::failure("The plug-in is not installed", ref.pluginId);
}
} // namespace plugin::host
