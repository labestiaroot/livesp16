// The built-in time-stretch backends (TimeStretcher.h).
#include "dsp/stretch/TimeStretcher.h"

#include <array>

namespace dsp::stretch
{
namespace
{
constexpr std::array<BackendEntry, 3> kBackends {{
    {"wsola", &makeWsola},
    {"pvoc", &makePvoc},
    {"none", &makeNone},
}};
} // namespace

std::span<const BackendEntry> backends() noexcept { return kBackends; }

StretcherFactory findBackend(std::string_view name) noexcept
{
    for (const auto& e : kBackends)
        if (e.name == name)
            return e.create;
    return nullptr;
}
} // namespace dsp::stretch
