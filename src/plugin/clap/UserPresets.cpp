#include "plugin/clap/UserPresets.h"

#include "plugin/clap/ParamsState.h"

namespace plugin::clap
{
namespace
{
const presets::PresetFiles& format()
{
    static const presets::PresetFiles f({}, std::string(UserPresets::kIdMember));
    return f;
}
} // namespace

std::string UserPresets::payloadOf(std::span<const std::byte> state)
{
    if (isParamsState(state))
        return {reinterpret_cast<const char*>(state.data()), state.size()};
    return presets::toBase64(state);
}

base::Result<std::vector<std::byte>> UserPresets::stateOf(std::string_view s)
{
    using R = base::Result<std::vector<std::byte>>;
    if (s.compare(0, kParamsStatePrefix.size(), kParamsStatePrefix) == 0) // PR #16 tried this before base64
    {
        const auto* b = reinterpret_cast<const std::byte*>(s.data());
        return std::vector<std::byte>(b, b + s.size());
    }
    auto bytes = presets::fromBase64(s);
    if (! bytes)
        return R::failure("The preset is damaged");
    return std::move(*bytes);
}

base::Result<std::vector<std::byte>> UserPresets::read(const std::string& pluginId, const std::string& name) const
{
    using R = base::Result<std::vector<std::byte>>;
    auto payload = files_.read(pluginId, name);
    if (! payload)
        return payload.error();
    auto state = stateOf(payload.value());
    if (! state)
        return R::failure(state.error().message, files_.pathOf(pluginId, name));
    return state;
}

base::Result<bool> UserPresets::save(const std::string& pluginId, const std::string& name,
                                     std::span<const std::byte> state, bool replace) const
{
    using R = base::Result<bool>;
    if (state.empty())
        return R::failure("The plug-in did not give a state to save", pluginId);
    return files_.save(pluginId, name, payloadOf(state), replace);
}

std::string UserPresets::encode(const std::string& pluginId, std::span<const std::byte> state)
{
    return format().encode(pluginId, payloadOf(state));
}

base::Result<std::vector<std::byte>> UserPresets::decode(std::string_view text, const std::string& pluginId)
{
    auto payload = format().decode(text, pluginId);
    if (! payload)
        return payload.error();
    return stateOf(payload.value());
}
} // namespace plugin::clap
