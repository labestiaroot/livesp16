// Screen descriptors (v1 ui/descriptors/ScreenSpec.h, 07-ui-design/05-extensibility.md §2): every screen is data — id,
// title, parent (BACK and the breadcrumb follow the parent chain), body template, context bar kind, rail items, the
// body component and the knob strip. v2: the registry is filled explicitly (gui/screens/Screens.h registerAll), not by
// static registrars; the strip names parameters by their catalogue key.
//
// Descriptors hold string_views and spans: register only data with static storage (literals, namespace-scope arrays).
#pragma once

#include "params/Ids.h"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace gui
{
enum class BodyTemplate : std::uint8_t
{
    Full,
    ContentMeter,
    RailContent,
    RailContentMeter,
    RailContentMeters2,
    RailMeterContent,
    Grid
}; // 03-layout-grid.md
enum class ContextBarKind : std::uint8_t
{
    Menu,
    TrackContext,
    TrackTypeBypass,
    None
};
struct RailItemSpec
{
    enum class Kind : std::uint8_t
    {
        Button,
        Toggle,
        Option
    } kind;
    std::string_view label;
    std::string_view opens {};
    std::string_view binds {};
};
struct StripSpec
{
    std::string_view tab;
    std::array<std::string_view, 6> columns; // lint-ok: the six knob columns (base::kKnobs)
    std::uint8_t groupMask = 0;
};
struct ScreenSpec
{
    std::string_view id, title, parent; // parent → BACK + breadcrumb (UID-206)
    BodyTemplate body;
    ContextBarKind contextBar;
    std::span<const RailItemSpec> rail; // ≤ 4 (5 compact, 6 dense)
    std::string_view bodyComponent;     // the screen body's factory key
    StripSpec strip;
    params::MeterBusId meter {params::MeterBusId::Count_};
    std::string_view featureFlag {};
    bool modal = false; // PR-D2 D-12/D-13: centered floating modal over dimmed live surface
};

class ScreenRegistry
{
public:
    void add(const ScreenSpec& spec) { screens_.push_back(spec); }
    // The reference descriptor of an id (the one without a feature flag), else the first variant.
    const ScreenSpec* find(std::string_view id) const noexcept
    {
        for (const auto& s : screens_)
            if (s.id == id && s.featureFlag.empty())
                return &s;
        for (const auto& s : screens_)
            if (s.id == id)
                return &s;
        return nullptr;
    }
    const std::vector<ScreenSpec>& all() const noexcept { return screens_; }

private:
    std::vector<ScreenSpec> screens_;
};
} // namespace gui
