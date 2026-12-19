#include "app/UiRouter.h"

#include "gui/core/UiState.h"

#include <algorithm>

namespace app
{
const gui::UiState* AppContext::state() const
{
    return host != nullptr ? &host->state() : nullptr;
}

void UiRouter::addCommand(std::string_view idOrPrefix, Command c)
{
    if (! idOrPrefix.empty() && idOrPrefix.back() == '.')
    {
        prefixes_.emplace_back(std::string(idOrPrefix), std::move(c));
        std::stable_sort(prefixes_.begin(), prefixes_.end(),
                         [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
    }
    else
        exact_[std::string(idOrPrefix)] = std::move(c);
}

UiRouter::View* UiRouter::viewSlot(params::RouteId id) noexcept
{
    switch (id)
    {
    case params::RouteId::Arranger:
    case params::RouteId::SceneManager:
    case params::RouteId::Mixer:
    case params::RouteId::BpmQuantize:
    case params::RouteId::XyFx:
    case params::RouteId::Utility:
    case params::RouteId::UtilityTouchStrip:
    case params::RouteId::AudioInputs:
    case params::RouteId::Project:
    case params::RouteId::Render:
    case params::RouteId::UtilityControllers:
    case params::RouteId::UtilityKeyboardMap:
    case params::RouteId::Browse:
    case params::RouteId::FxSlots:
    case params::RouteId::FxSelect:
    case params::RouteId::FxPresets:
    case params::RouteId::FxLive:
    case params::RouteId::DeviceChain:
    case params::RouteId::DeviceMatrix:
    case params::RouteId::FxDeviceSlot:
    case params::RouteId::LfoTargets:
    case params::RouteId::Motion:
    case params::RouteId::FxPluginSelect:
    case params::RouteId::FxPlugin:
    case params::RouteId::PluginPresets:
    case params::RouteId::PluginPage:
    case params::RouteId::PluginSelect:
    case params::RouteId::Sampling:
    case params::RouteId::Sequence:
    case params::RouteId::Slices:
    case params::RouteId::Samples:
    case params::RouteId::MidiOutChannels:
        return &typedViews_[static_cast<std::size_t>(id)];
    case params::RouteId::Count_:
        return nullptr;
    }
    return nullptr;
}

const UiRouter::View* UiRouter::viewSlot(params::RouteId id) const noexcept
{
    switch (id)
    {
    case params::RouteId::Arranger:
    case params::RouteId::SceneManager:
    case params::RouteId::Mixer:
    case params::RouteId::BpmQuantize:
    case params::RouteId::XyFx:
    case params::RouteId::Utility:
    case params::RouteId::UtilityTouchStrip:
    case params::RouteId::AudioInputs:
    case params::RouteId::Project:
    case params::RouteId::Render:
    case params::RouteId::UtilityControllers:
    case params::RouteId::UtilityKeyboardMap:
    case params::RouteId::Browse:
    case params::RouteId::FxSlots:
    case params::RouteId::FxSelect:
    case params::RouteId::FxPresets:
    case params::RouteId::FxLive:
    case params::RouteId::DeviceChain:
    case params::RouteId::DeviceMatrix:
    case params::RouteId::FxDeviceSlot:
    case params::RouteId::LfoTargets:
    case params::RouteId::Motion:
    case params::RouteId::FxPluginSelect:
    case params::RouteId::FxPlugin:
    case params::RouteId::PluginPresets:
    case params::RouteId::PluginPage:
    case params::RouteId::PluginSelect:
    case params::RouteId::Sampling:
    case params::RouteId::Sequence:
    case params::RouteId::Slices:
    case params::RouteId::Samples:
    case params::RouteId::MidiOutChannels:
        return &typedViews_[static_cast<std::size_t>(id)];
    case params::RouteId::Count_:
        return nullptr;
    }
    return nullptr;
}

void UiRouter::addView(params::RouteId id, View v)
{
    if (auto* slot = viewSlot(id))
        *slot = std::move(v);
}

void UiRouter::addView(std::string_view name, View v)
{
    if (const auto id = params::routeIdFromString(name))
    {
        addView(*id, std::move(v));
        return;
    }
    extraViews_[std::string(name)] = std::move(v);
}

bool UiRouter::command(const gui::UiCommand& c) const
{
    if (const auto it = exact_.find(c.id); it != exact_.end())
        return it->second(c);
    for (const auto& [prefix, fn] : prefixes_)
        if (c.id.substr(0, prefix.size()) == prefix)
            return fn(c);
    return false;
}

bool UiRouter::hasCommand(std::string_view id) const
{
    if (exact_.contains(id))
        return true;
    return std::any_of(prefixes_.begin(), prefixes_.end(),
                       [&](const auto& p) { return id.substr(0, p.first.size()) == p.first; });
}

const void* UiRouter::view(params::RouteId id) const
{
    const auto* slot = viewSlot(id);
    return slot != nullptr && *slot ? (*slot)() : nullptr;
}

const void* UiRouter::view(std::string_view name) const
{
    if (const auto id = params::routeIdFromString(name))
        return view(*id);
    const auto it = extraViews_.find(name);
    return it != extraViews_.end() && it->second ? it->second() : nullptr;
}

std::size_t UiRouter::views() const noexcept
{
    std::size_t count = extraViews_.size();
    for (const auto& v : typedViews_)
        if (v)
            ++count;
    return count;
}

void UiRouter::addValues(std::string_view prefix, gui::ParamSource* source)
{
    values_.layers.emplace_back(std::string(prefix), source);
    std::stable_sort(values_.layers.begin(), values_.layers.end(),
                     [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
}

gui::ParamSource* UiRouter::Values::find(std::string_view key) const
{
    for (const auto& [prefix, source] : layers)
        if (key.substr(0, prefix.size()) == prefix)
            return source;
    for (auto* l : owned)
        if (l->spec(key) != nullptr)
            return l;
    return fallback;
}

const gui::ColumnSpec* UiRouter::Values::spec(std::string_view key) const
{
    const auto* s = find(key);
    return s != nullptr ? s->spec(key) : nullptr;
}

float UiRouter::Values::get(std::string_view key, std::uint16_t scope) const
{
    const auto* s = find(key);
    return s != nullptr ? s->get(key, scope) : 0.0f;
}

void UiRouter::Values::set(std::string_view key, std::uint16_t scope, float value)
{
    if (auto* s = find(key))
        s->set(key, scope, value);
}

bool UiRouter::Values::lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const
{
    const auto* s = find(key);
    return s != nullptr && s->lockOf(key, scope, step, value);
}

void UiRouter::Values::setLock(std::string_view key, std::uint16_t scope, int step, float value)
{
    if (auto* s = find(key))
        s->setLock(key, scope, step, value);
}

bool UiRouter::Values::columnDisabled(std::string_view key, std::uint16_t scope) const
{
    const auto* s = find(key);
    return s != nullptr && s->columnDisabled(key, scope);
}

void UiRouter::frame(double nowMs) const
{
    for (const auto& f : frames_)
        f(nowMs);
}
} // namespace app
