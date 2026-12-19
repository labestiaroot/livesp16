#include "viewmodel/FeedsView.h"
#include "viewmodel/UiStateView.h"
#include "viewmodel/XyFxView.h"

#include <type_traits>

namespace viewmodel
{
static_assert(std::is_default_constructible_v<MeterSnapshot>);
static_assert(std::is_default_constructible_v<PlayheadSnapshot>);
static_assert(std::is_default_constructible_v<TrackSummary>);
static_assert(std::is_default_constructible_v<RackSummary>);
static_assert(std::is_default_constructible_v<SceneBpmPrompt>);
static_assert(std::is_default_constructible_v<XyFxView>);
static_assert(std::is_trivially_copyable_v<SceneBpmPrompt>);

bool sameSceneBpmPrompt(const SceneBpmPrompt& a, const SceneBpmPrompt& b) noexcept
{
    return a.pending == b.pending && a.scene == b.scene && a.pattern == b.pattern && a.bpm == b.bpm;
}
} // namespace viewmodel
