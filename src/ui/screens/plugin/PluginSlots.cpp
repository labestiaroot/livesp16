#include "ui/screens/plugin/PluginSlots.h"

#include <algorithm>
#include <cstdio>

namespace ui::plugin
{
void knobColumn(const PluginKnobBank& bank, int col, core::ParamSpec& sp, ParamColumnModel& c)
{
    static constexpr std::array<std::string_view, 6> kColumnIds = {
        "plugin.k1", "plugin.k2", "plugin.k3", "plugin.k4", "plugin.k5", "plugin.k6",
    };
    const auto& k = bank.columns[static_cast<std::size_t>(col)];
    if (! k.active)
    {
        c.spec = nullptr;
        return;
    }
    sp = {};
    sp.id = kColumnIds[static_cast<std::size_t>(col)];
    sp.label = k.label.view();
    sp.shortLabel = k.label.view();
    sp.type = core::ParamType::Continuous;
    sp.minValue = 0.0f;
    sp.maxValue = 1.0f;
    sp.defaultValue = 0.5f;
    sp.bipolar = k.bipolar;
    c.spec = &sp;
    c.value = std::clamp(k.norm, 0.0f, 1.0f);
    c.valueText = k.valueText.view();
    c.stepped = k.stepped;
    c.disabled = false;
    c.readOnly = false;
}

LocalPluginAccess::LocalPluginAccess() = default;

bool LocalPluginAccess::hasLoaded(int scene, int track) const noexcept
{
    return slots_[idx(scene, track)].loaded;
}

std::string LocalPluginAccess::loadedName(int scene, int track) const noexcept
{
    const auto& s = slots_[idx(scene, track)];
    return s.loaded ? std::string(s.name.view()) : std::string{};
}

std::string LocalPluginAccess::loadedVendor(int scene, int track) const noexcept
{
    const auto& s = slots_[idx(scene, track)];
    return s.loaded ? std::string(s.vendor.view()) : std::string{};
}

std::string LocalPluginAccess::loadedId(int scene, int track) const noexcept
{
    const auto& s = slots_[idx(scene, track)];
    return s.loaded ? std::string(s.id.view()) : std::string{};
}

std::string LocalPluginAccess::loadedPath(int scene, int track) const noexcept
{
    const auto& s = slots_[idx(scene, track)];
    return s.loaded ? std::string(s.path.view()) : std::string{};
}

std::string LocalPluginAccess::loadedBackend(int scene, int track) const noexcept
{
    const auto& s = slots_[idx(scene, track)];
    return s.loaded ? std::string(s.backend.view()) : std::string{};
}

std::string LocalPluginAccess::loadedCpuTier(int scene, int track) const noexcept
{
    const auto& s = slots_[idx(scene, track)];
    return s.loaded ? std::string(s.cpuTier.view()) : std::string("S");
}

bool LocalPluginAccess::selectPlugin(int scene, int track, std::string_view path, std::string_view pluginId)
{
    auto& s = slots_[idx(scene, track)];
    if (path.empty() && pluginId.empty())
    {
        clearPlugin(scene, track);
        lastBudgetError_ = engine::DspBudgetError::Ok;
        return true;
    }
    const PluginEntry* match = nullptr;
    for (const auto& e : catalogue_)
        if ((! pluginId.empty() && e.id == pluginId) || (! path.empty() && e.path == path))
        {
            match = &e;
            break;
        }
    if (match != nullptr)
    {
        if (match->cpuTier == "C" || (! match->allowInRack64 && match->cpuTier == "B" && ! match->trackCompatible))
        {
            lastBudgetError_ = ! match->allowInRack64 ? engine::DspBudgetError::CellMachineExceedsDspBudget
                                                      : engine::DspBudgetError::DspBudgetExceeded;
            return false;
        }
    }
    lastBudgetError_ = engine::DspBudgetError::Ok;
    s = {};
    s.loaded = true;
    s.bypassed = false;
    s.id.set(match != nullptr ? std::string_view(match->id) : pluginId);
    s.path.set(match != nullptr ? std::string_view(match->path) : path);
    s.name.set(match != nullptr ? std::string_view(match->name) : (! pluginId.empty() ? pluginId : path));
    s.vendor.set(match != nullptr ? std::string_view(match->vendor) : std::string_view{});
    s.backend.set(match != nullptr && ! match->backend.empty() ? std::string_view(match->backend)
                                                               : std::string_view("clap"));
    s.cpuTier.set(match != nullptr && ! match->cpuTier.empty() ? std::string_view(match->cpuTier)
                                                               : std::string_view("S"));
    s.preset.set("INIT");
    s.page = 0;
    ++changes_;
    return true;
}

bool LocalPluginAccess::selectMidiFx(int scene, int track, int unit, std::string_view uri)
{
    if (unit < 0 || unit >= engine::kMidiFxSlots)
        return false;
    auto& s = slots_[idx(scene, track)];
    s.midiFx[static_cast<std::size_t>(unit)].set(uri);
    ++changes_;
    return true;
}

std::string LocalPluginAccess::midiFxId(int scene, int track, int unit) const noexcept
{
    if (unit < 0 || unit >= engine::kMidiFxSlots)
        return {};
    return std::string(slots_[idx(scene, track)].midiFx[static_cast<std::size_t>(unit)].view());
}

void LocalPluginAccess::setSidechainSource(int scene, int track, int sourceTrack)
{
    auto& s = slots_[idx(scene, track)];
    const int normalized = (sourceTrack >= 0 && sourceTrack < engine::kTracks) ? sourceTrack : -1;
    if (s.sidechainSourceTrack == normalized)
        return;
    s.sidechainSourceTrack = normalized;
    ++changes_;
}

int LocalPluginAccess::sidechainSource(int scene, int track) const noexcept
{
    return slots_[idx(scene, track)].sidechainSourceTrack;
}

void LocalPluginAccess::clearPlugin(int scene, int track)
{
    auto& s = slots_[idx(scene, track)];
    if (! s.loaded)
        return;
    s = {};
    ++changes_;
}

bool LocalPluginAccess::bypass(int scene, int track) const noexcept
{
    return slots_[idx(scene, track)].bypassed;
}

void LocalPluginAccess::setBypass(int scene, int track, bool on)
{
    auto& s = slots_[idx(scene, track)];
    if (s.bypassed == on)
        return;
    s.bypassed = on;
    ++changes_;
}

std::vector<PluginPresetEntry> LocalPluginAccess::presets(int scene, int track, std::optional<fx::Slot>) const
{
    if (! slots_[idx(scene, track)].loaded)
        return {};
    return {{"init", "INIT", false}};
}

std::string_view LocalPluginAccess::currentPreset(int scene, int track, std::optional<fx::Slot>) const noexcept
{
    const auto& s = slots_[idx(scene, track)];
    return s.loaded ? s.preset.view() : std::string_view{};
}

bool LocalPluginAccess::loadPreset(int scene, int track, const PluginPresetEntry& preset, std::optional<fx::Slot>)
{
    auto& s = slots_[idx(scene, track)];
    if (! s.loaded)
        return false;
    s.preset.set(preset.key);
    ++changes_;
    return true;
}

bool LocalPluginAccess::readKnobs(int scene, int track, PluginKnobBank& out, std::optional<ui::fx::Slot>) const noexcept
{
    const auto& s = slots_[idx(scene, track)];
    out = {};
    if (! s.loaded)
    {
        out.tab.set("PLUGIN");
        return false;
    }
    const int page = std::clamp(s.page, 0, kDefaultPages - 1);
    out.tab.format("%.*s B%d", 16, s.name.text, page + 1);
    for (int i = 0; i < 6; ++i)
    {
        auto& k = out.columns[static_cast<std::size_t>(i)];
        k.active = true;
        k.paramId = static_cast<std::uint32_t>(page * 6 + i);
        k.norm = s.params[static_cast<std::size_t>(page)][static_cast<std::size_t>(i)];
        k.label.format("P%d K%d", page + 1, i + 1);
        k.valueText.format("%d%%", static_cast<int>(k.norm * 100.0f + 0.5f));
    }
    return true;
}

bool LocalPluginAccess::turnKnob(int scene, int track, int column0, int detents, bool fine,
                                 std::optional<ui::fx::Slot>) noexcept
{
    auto& s = slots_[idx(scene, track)];
    if (! s.loaded || column0 < 0 || column0 >= 6 || detents == 0)
        return false;
    const int page = std::clamp(s.page, 0, kDefaultPages - 1);
    const float step = fine ? 0.005f : 0.025f;
    auto& v = s.params[static_cast<std::size_t>(page)][static_cast<std::size_t>(column0)];
    v = std::clamp(v + static_cast<float>(detents) * step, 0.0f, 1.0f);
    ++changes_;
    return true;
}

bool LocalPluginAccess::pushKnob(int scene, int track, int column0, std::optional<ui::fx::Slot>) noexcept
{
    auto& s = slots_[idx(scene, track)];
    if (! s.loaded || column0 < 0 || column0 >= 6)
        return false;
    const int page = std::clamp(s.page, 0, kDefaultPages - 1);
    s.params[static_cast<std::size_t>(page)][static_cast<std::size_t>(column0)] = 0.5f;
    ++changes_;
    return true;
}

int LocalPluginAccess::pageCount(int scene, int track, std::optional<ui::fx::Slot>) const noexcept
{
    return slots_[idx(scene, track)].loaded ? kDefaultPages : 0;
}

int LocalPluginAccess::currentPage(int scene, int track, std::optional<ui::fx::Slot>) const noexcept
{
    return slots_[idx(scene, track)].page;
}

void LocalPluginAccess::setPage(int scene, int track, int page, std::optional<ui::fx::Slot>) noexcept
{
    auto& s = slots_[idx(scene, track)];
    s.page = std::clamp(page, 0, kDefaultPages - 1);
    ++changes_;
}

PluginAccess& PluginEnvironment::pluginAccess() const noexcept
{
    static LocalPluginAccess fallback;
    return access != nullptr ? *access : fallback;
}

PluginEnvironment& environment() noexcept
{
    static PluginEnvironment env;
    return env;
}
} // namespace ui::plugin
