#include "gui/screens/render/RenderColumns.h"

#include <cmath>
#include <cstdio>
#include <span>

namespace gui::screens
{
namespace
{
using Kind = ColumnSpec::Kind;

constexpr std::string_view kOffOn[] = {"OFF", "ON"};
constexpr std::string_view kBitDepths[] = {"16", "24", "32F"};
constexpr std::string_view kRemainders[] = {"CUT", "WRAP", "LEAVE"};
struct Labels
{
    std::span<const std::string_view> offOn {kOffOn}, bitDepths {kBitDepths}, remainders {kRemainders};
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
int formatInt(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld", std::lround(v));
}
constexpr ColumnSpec enumColumn(std::string_view label, const std::span<const std::string_view>& labels,
                                Kind kind = Kind::Enum) noexcept
{
    ColumnSpec c;
    c.label = label;
    c.kind = kind;
    c.minValue = 0;
    c.maxValue = static_cast<float>(labels.size() - 1);
    c.format = &formatLabels;
    c.ctx = &labels;
    return c;
}
constexpr ColumnSpec repeatsColumn() noexcept
{
    ColumnSpec c;
    c.label = "REPEATS";
    c.kind = Kind::Integer;
    c.minValue = 1;
    c.maxValue = 64;
    c.format = &formatInt;
    return c;
}

struct RenderParam
{
    std::string_view key;
    ColumnSpec column;
    float defaultValue;
};
const RenderParam kParams[] = {
    {"render.repeats", repeatsColumn(), 1},
    {"render.bitDepth", enumColumn("BIT DEPTH", kLabels.bitDepths), 1},
    {"render.normalize", enumColumn("NORMALIZE", kLabels.offOn, Kind::Bool), 0},
    {"render.remainder", enumColumn("REMAINDER", kLabels.remainders), 0},
};
const RenderParam* find(std::string_view key) noexcept
{
    for (const auto& p : kParams)
        if (p.key == key)
            return &p;
    return nullptr;
}
} // namespace

const ColumnSpec* renderColumn(std::string_view key) noexcept
{
    const auto* p = find(key);
    return p != nullptr ? &p->column : nullptr;
}
float renderDefault(std::string_view key) noexcept
{
    const auto* p = find(key);
    return p != nullptr ? p->defaultValue : 0.0f;
}
} // namespace gui::screens
