// The plug-in states a model value names (PluginInstrument::state, PluginFx::state: content ids of clap::StateStore),
// found through the model's reflection (fields.def): a save writes exactly the states the project names into the
// bundle's plugins/ folder (app/PluginHost), whatever new place a plug-in gets in the model.
#pragma once

#include "model/Reflect.h"

#include <array>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace model
{
namespace statesdetail
{
template <typename T>
struct IsStateVector : std::false_type
{
};
template <typename T, typename A>
struct IsStateVector<std::vector<T, A>> : std::true_type
{
};
template <typename T>
struct IsStateArray : std::false_type
{
};
template <typename T, std::size_t N>
struct IsStateArray<std::array<T, N>> : std::true_type
{
};
template <typename T>
struct IsStateOptional : std::false_type
{
};
template <typename T>
struct IsStateOptional<std::optional<T>> : std::true_type
{
};
template <typename T>
struct IsStatePair : std::false_type
{
};
template <typename A, typename B>
struct IsStatePair<std::pair<A, B>> : std::true_type
{
};

// True when T can hold a plug-in state somewhere inside (else it is not walked).
template <typename T>
constexpr bool mayName()
{
    if constexpr (std::is_same_v<T, PluginInstrument> || std::is_same_v<T, PluginFx>)
        return true;
    else if constexpr (IsStateVector<T>::value || IsStateArray<T>::value || IsStateOptional<T>::value)
        return mayName<typename T::value_type>();
    else if constexpr (IsStatePair<T>::value)
        return mayName<typename T::first_type>() || mayName<typename T::second_type>();
    else if constexpr (Reflected<T>)
    {
        bool any = false;
        forEachField<T>([&](const auto& field)
                        { any = any || mayName<typename std::decay_t<decltype(field)>::Type>(); });
        return any;
    }
    else
        return false;
}
} // namespace statesdetail

// Calls f(id) for every non-empty plug-in state id inside `v`.
template <typename T, typename F>
void forEachPluginState(const T& v, F&& f)
{
    if constexpr (! statesdetail::mayName<T>())
        return;
    else if constexpr (std::is_same_v<T, PluginInstrument> || std::is_same_v<T, PluginFx>)
    {
        if (! v.state.empty())
            f(v.state);
    }
    else if constexpr (statesdetail::IsStateVector<T>::value || statesdetail::IsStateArray<T>::value)
    {
        for (const auto& e : v)
            forEachPluginState(e, f);
    }
    else if constexpr (statesdetail::IsStateOptional<T>::value)
    {
        if (v)
            forEachPluginState(*v, f);
    }
    else if constexpr (statesdetail::IsStatePair<T>::value)
    {
        forEachPluginState(v.first, f);
        forEachPluginState(v.second, f);
    }
    else
        forEachField<T>([&](const auto& field) { forEachPluginState(v.*field.member, f); });
}
} // namespace model
