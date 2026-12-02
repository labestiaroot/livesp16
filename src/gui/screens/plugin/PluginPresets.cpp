#include "gui/screens/plugin/PluginPresets.h"

#include "gui/core/ScreenHost.h"
#include "gui/widgets/PresetBrowser.h"

namespace gui::screens
{
namespace
{
std::unique_ptr<PopupWidget> makePluginPresets(const PopupSpec&, ScreenHost& h)
{
    const auto* v = h.viewAs<PluginPresetsView>("plugin.presets"); // null: no plug-in host
    return std::make_unique<PresetBrowser>(v != nullptr ? v->source : nullptr);
}
} // namespace

void registerPluginPresets(PopupRegistry& r)
{
    r.add({.kind = PopupSpec::Kind::Grid, .id = "plugin.presets", .title = "PRESETS", .create = &makePluginPresets});
}
} // namespace gui::screens
