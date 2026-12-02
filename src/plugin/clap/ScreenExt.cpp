#include "plugin/clap/ScreenExt.h"

#include "plugin/clap/Instance.h"

#include "base/Limits.h"

#include <cstddef>

namespace plugin::clap
{
// /1 is PR #16's ABI as released plug-ins were built with it: seven function pointers, a five-field surface.
static_assert(offsetof(sixteen_plugin_screen_v1_t, knobs) == sizeof(void (*)()) * 6 &&
              sizeof(sixteen_plugin_screen_v1_t) == sizeof(void (*)()) * 7);
static_assert(offsetof(sixteen_screen_surface_v1_t, width) == sizeof(std::uint32_t*) &&
              offsetof(sixteen_screen_surface_v1_t, now_ms) == sizeof(std::uint32_t*) + 8);
static_assert(SIXTEEN_SCREEN_V1_KNOB_COUNT == base::kKnobs && SIXTEEN_SCREEN_V1_INVALID_PARAM_ID == CLAP_INVALID_ID);
static_assert(SIXTEEN_SCREEN_V1_WIDTH == SIXTEEN_SCREEN_DEFAULT_WIDTH &&
              SIXTEEN_SCREEN_V1_HEIGHT == SIXTEEN_SCREEN_DEFAULT_HEIGHT);

const sixteen_plugin_screen_t* screenV2(const Instance& instance) noexcept
{
    const auto* e = static_cast<const sixteen_plugin_screen_t*>(instance.extension(SIXTEEN_EXT_SCREEN));
    // Every field up to render must be there; later ones (touch, selector) are checked by size when called.
    if (e != nullptr && e->version >= SIXTEEN_SCREEN_VERSION &&
        e->struct_size >= offsetof(sixteen_plugin_screen_t, render) + sizeof(e->render) && e->render != nullptr)
        return e;
    return nullptr;
}

const sixteen_plugin_screen_v1_t* screenV1(const Instance& instance) noexcept
{
    if (screenV2(instance) != nullptr)
        return nullptr;
    const auto* e = static_cast<const sixteen_plugin_screen_v1_t*>(instance.extension(SIXTEEN_EXT_SCREEN_V1));
    return e != nullptr && e->render != nullptr ? e : nullptr;
}
} // namespace plugin::clap
