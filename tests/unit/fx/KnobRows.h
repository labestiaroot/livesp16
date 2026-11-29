// Test view of the knob sets as v1's registry rows (`<slot>.<effect>.<key>`, `<…>.div` for the SYNC form): the slot's
// default, the type, the formatter, lockability. v2 keeps the generic slot parameters (params::Fx1P1 …) and the knob
// sets name them; this rebuilds the rows the v1 tests checked, from fx::effectParams.
#pragma once

#include "fx/Knobs.h"

#include <catch_amalgamated.hpp>

#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace fxtest
{
enum class RowType { Continuous, Bool, Enum };

struct Row
{
    RowType type = RowType::Continuous;
    float defaultValue = 0.0f;
    bool lockable = false; // insert slots (FX-078 / FX-094)
    fx::KnobFormatter format = nullptr; // the value text (v1's ParamSpec::format)
    std::span<const std::string_view> enumLabels{};
};

inline std::uint8_t slotOfPrefix(std::string_view prefix) noexcept
{
    if (prefix == "fx1" || prefix == "fx2")
        return fx::kSlotInsert;
    if (prefix == "send")
        return fx::kSlotSend;
    if (prefix == "master")
        return fx::kSlotMaster;
    return 0;
}

// The row of id ("fx1.lofi.bits", "send.chorus.rate.div"), or none.
inline std::optional<Row> row(std::string_view id)
{
    const auto a = id.find('.');
    if (a == std::string_view::npos)
        return std::nullopt;
    const auto b = id.find('.', a + 1);
    if (b == std::string_view::npos)
        return std::nullopt;
    const std::uint8_t slot = slotOfPrefix(id.substr(0, a));
    const std::string_view effect = id.substr(a + 1, b - a - 1);
    std::string_view key = id.substr(b + 1);
    const bool div = key.size() > 4 && key.substr(key.size() - 4) == ".div";
    if (div)
        key = key.substr(0, key.size() - 4);
    const fx::EffectParamSet* set = slot != 0 ? fx::effectParams(effect, slot) : nullptr;
    if (set == nullptr)
        return std::nullopt;
    for (const auto& d : set->params)
    {
        if (d.key != key)
            continue;
        if (div && ! fx::hasSync(d.family))
            return std::nullopt;
        Row r;
        r.lockable = slot == fx::kSlotInsert;
        r.defaultValue = fx::defaultFor(d, slot);
        if (div)
        {
            r.defaultValue = fx::convertSync(r.defaultValue, d.family, true, 120.0);
            r.format = fx::syncFormatter(d.family);
        }
        else
            r.format = d.format != nullptr ? d.format : fx::freeFormatter(d.family);
        return r;
    }
    if (div)
        return std::nullopt;
    for (const auto& o : set->options)
    {
        if (o.key != key)
            continue;
        Row r;
        r.type = o.enumLabels.empty() ? RowType::Bool : RowType::Enum;
        r.enumLabels = o.enumLabels;
        r.defaultValue = slot == fx::kSlotSend ? o.defSend : (slot == fx::kSlotMaster ? o.defMaster : o.defInsert);
        return r;
    }
    return std::nullopt;
}

inline std::optional<Row> row(const std::string& id) { return row(std::string_view(id)); }

// v1's registry lookups: reg.find(id) → a row, or null.
struct Rows
{
    const Row* find(std::string_view id) const
    {
        static std::deque<Row> kept; // tests only: rows live for the run
        const auto r = row(id);
        if (! r)
            return nullptr;
        kept.push_back(*r);
        return &kept.back();
    }
    const Row* find(const std::string& id) const { return find(std::string_view(id)); }
    const Row* find(const char* id) const { return find(std::string_view(id)); }
    // The row of an id the test expects to exist (a missing one fails the test and reads as a default row).
    const Row& at(std::string_view id) const
    {
        if (const Row* r = find(id))
            return *r;
        FAIL_CHECK("no knob row " << id);
        static const Row kMissing{};
        return kMissing;
    }
    const Row& at(const std::string& id) const { return at(std::string_view(id)); }
    const Row& at(const char* id) const { return at(std::string_view(id)); }
};

inline const Rows& rows() noexcept
{
    static const Rows r;
    return r;
}
} // namespace fxtest
