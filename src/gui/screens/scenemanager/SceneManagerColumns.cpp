#include "gui/screens/scenemanager/SceneManagerColumns.h"

#include <cmath>
#include <cstdio>
#include <span>

namespace gui::screens
{
namespace
{
using Kind = ColumnSpec::Kind;

constexpr std::string_view kNumbers[] = {"1", "2",  "3",  "4",  "5",  "6",  "7",  "8",
                                         "9", "10", "11", "12", "13", "14", "15", "16"};
constexpr std::string_view kTrackMode[] = {"CURRENT", "ALL"};
constexpr std::string_view kBarLength[] = {"1 Bar", "2 Bars", "3 Bars", "4 Bars"};
struct Labels
{
    std::span<const std::string_view> numbers {kNumbers}, trackMode {kTrackMode}, barLength {kBarLength};
};
constexpr Labels kLabels {};

int formatLabels(const void* ctx, float v, char* buf, int n) noexcept
{
    const auto& labels = *static_cast<const std::span<const std::string_view>*>(ctx);
    const long k = std::lround(v);
    const auto l = k >= 0 && k < static_cast<long>(labels.size()) ? labels[static_cast<std::size_t>(k)]
                                                                    : std::string_view {};
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.*s", static_cast<int>(l.size()), l.data());
}
int formatNone(const void*, float, char* buf, int n) noexcept // the screen supplies the name text
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "---");
}
constexpr ColumnSpec enumColumn(std::string_view label, const std::span<const std::string_view>& labels) noexcept
{
    ColumnSpec c;
    c.label = label;
    c.kind = Kind::Enum;
    c.minValue = 0;
    c.maxValue = static_cast<float>(labels.size() - 1);
    c.format = &formatLabels;
    c.ctx = &labels;
    return c;
}
constexpr ColumnSpec nameColumn() noexcept // v1: a change counter whose column shows the focused scene's name
{
    ColumnSpec c;
    c.label = "NAME";
    c.kind = Kind::Integer;
    c.minValue = -1e6f;
    c.maxValue = 1e6f;
    c.format = &formatNone;
    return c;
}

struct Entry
{
    std::string_view key;
    ColumnSpec column;
};
const Entry kColumns[] = {
    {"scene.name", nameColumn()},
    {"sceneManager.seq.scene", enumColumn("SCENE No.", kLabels.numbers)},
    {"sceneManager.seq.pattern", enumColumn("PATTERN No.", kLabels.numbers)},
    {"sceneManager.seq.trackMode", enumColumn("TRACK", kLabels.trackMode)},
    {"sceneManager.seq.track", enumColumn("TRACK No.", kLabels.numbers)},
    {"sceneManager.seq.barLength", enumColumn("BAR LENGTH", kLabels.barLength)},
    {"sceneManager.track.mode", enumColumn("TRACK", kLabels.trackMode)},
};
} // namespace

const ColumnSpec* sceneManagerColumn(std::string_view key) noexcept
{
    for (const auto& c : kColumns)
        if (c.key == key)
            return &c.column;
    return nullptr;
}
} // namespace gui::screens
