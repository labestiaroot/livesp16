// PLUGIN tracks (freesp16 PR #16's SELECT PLUGIN; plan §10.2): view "plugin.select" (the usable CLAP instruments the
// scan found and the selected track's plug-in; asking for it starts the first scan) and command "plugin.select" (a =
// scene, b = track, c = index into the list, −1 = NONE) over domain/PluginState setTrackPlugin (one undo step; the
// plug-in it replaces has its live state recorded first, so undo brings back its turns).
#include "app/PluginHost.h"
#include "app/views/track/TrackShared.h"

#include "domain/PluginState.h"
#include "gui/popups/PluginSelectView.h"
#include "model/Project.h"

#include <algorithm>
#include <cctype>
#include <memory>
#include <string>
#include <vector>

namespace app::track
{
namespace
{
using gui::popups::PluginChoice;

bool lessNoCase(const std::string& a, const std::string& b)
{
    return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), [](unsigned char x, unsigned char y) {
        return std::tolower(x) < std::tolower(y);
    });
}

struct Part
{
    explicit Part(Shared& s) : sh(s) {}
    Shared& sh;

    struct Owned
    {
        std::string id, name, vendor;
    };
    std::uint64_t generation = ~std::uint64_t {0};
    std::vector<Owned> owned;
    std::vector<PluginChoice> choices;
    gui::popups::PluginSelectView view;

    void rebuild(const PluginHost& host)
    {
        generation = host.scanGeneration();
        owned.clear();
        if (const auto* scanner = host.scanner())
            for (const auto& f : scanner->files())
            {
                if (! f.blocked.empty())
                    continue;
                for (const auto& p : f.plugins)
                {
                    if (! p.usable() || ! (p.info.instrument || p.notes))
                        continue;
                    if (std::any_of(owned.begin(), owned.end(), [&](const Owned& o) { return o.id == p.info.id; }))
                        continue; // the first binary that has it, as the scanner's plugin() lookup
                    owned.push_back({p.info.id, p.info.name.empty() ? p.info.id : p.info.name, p.info.vendor});
                }
            }
        std::stable_sort(owned.begin(), owned.end(), [](const Owned& a, const Owned& b) { return lessNoCase(a.name, b.name); });
        choices.clear();
        for (const auto& o : owned)
            choices.push_back({o.id, o.name, o.vendor});
    }

    const gui::popups::PluginSelectView* fill()
    {
        auto* host = sh.ctx.plugins;
        if (host == nullptr)
            return nullptr;
        host->requestScan();
        if (host->scanGeneration() != generation)
            rebuild(*host);
        view.plugins = choices;
        view.scanning = host->scanning();
        view.folder = host->installFolder();
        const auto& plugin = sh.project()
                                 .scenes[static_cast<std::size_t>(sh.scene())]
                                 .tracks[static_cast<std::size_t>(sh.track())]
                                 .plugin;
        view.current = -1;
        for (std::size_t i = 0; i < owned.size(); ++i)
            if (owned[i].id == plugin.id)
                view.current = static_cast<int>(i);
        view.currentName = plugin.id.empty()    ? std::string_view {}
                           : view.current >= 0  ? std::string_view(owned[static_cast<std::size_t>(view.current)].name)
                           : plugin.name.empty() ? std::string_view(plugin.id)
                                                 : std::string_view(plugin.name);
        return &view;
    }

    bool choose(const gui::UiCommand& c)
    {
        const int scene = c.a & (base::kScenes - 1), track = c.b & (base::kTracks - 1);
        if (c.c >= static_cast<int>(owned.size()))
            return false;
        const std::string id = c.c < 0 ? std::string {} : owned[static_cast<std::size_t>(c.c)].id;
        const auto& now = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        if (auto* host = sh.ctx.plugins; host != nullptr && now.plugin.id != id)
            host->keepTrackState(scene, track); // the one leaving: its turns go into the step undo brings back
        if (c.c < 0)
            return domain::plugins::setTrackPlugin(sh.bus(), scene, track, {}, {});
        const auto& o = owned[static_cast<std::size_t>(c.c)];
        return domain::plugins::setTrackPlugin(sh.bus(), scene, track, o.id, o.name);
    }
};
} // namespace

void registerPlugins(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<Part>(sh);
    r.addView(params::RouteId::PluginSelect, [part] { return static_cast<const void*>(part->fill()); });
    r.addCommand("plugin.select", [part](const gui::UiCommand& c) { return part->choose(c); });
    r.addCommand("plugin.rescan",
                 [part](const gui::UiCommand&)
                 {
                     if (auto* host = part->sh.ctx.plugins)
                     {
                         host->rescan();
                         return true;
                     }
                     return false;
                 });
}
} // namespace app::track
